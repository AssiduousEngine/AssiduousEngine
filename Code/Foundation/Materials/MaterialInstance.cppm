// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Materials - the `:instance` partition.
///
/// MaterialInstance: a per-use copy of a Material's properties (and its effect groups'
/// values) with overridable values and dirty tracking. Setters write into an override uniform
/// buffer or texture maps and set dirty flags; when a flag first goes dirty the instance notifies
/// its sink (the MaterialSystem), so re-preparing costs O(dirty), not O(all instances). The sink
/// is an interface declared here so :system can depend on :instance and not the reverse, which
/// breaks the partition cycle.

module;
#include "Core/Prelude.h"

export module foundation.materials:instance;

import foundation.core;
import foundation.rhi;
import :types;
import :material;

using namespace foundation::core;
namespace rhi = foundation::rhi;

export namespace foundation::materials
{

    class MaterialInstance;

    // What a MaterialInstance calls back into (implemented by MaterialSystem). The instance
    // reaches the system only through this interface, so the partitions don't import each other.
    class IMaterialInstanceSink
    {
    public:
        virtual ~IMaterialInstanceSink() = default;
        virtual void ReleaseInstance(MaterialInstance* instance) = 0;
    };

    // Up-to-128-property override bitset.
    struct PropertyOverrideMask
    {
        u64 lo = 0, hi = 0;
        void Set(usize i) noexcept
        {
            if (i < 64)
                lo |= (1ull << i);
            else if (i < 128)
                hi |= (1ull << (i - 64));
        }
        void Clear(usize i) noexcept
        {
            if (i < 64)
                lo &= ~(1ull << i);
            else if (i < 128)
                hi &= ~(1ull << (i - 64));
        }
        [[nodiscard]] bool IsSet(usize i) const noexcept
        {
            if (i < 64)
                return (lo & (1ull << i)) != 0;
            if (i < 128)
                return (hi & (1ull << (i - 64))) != 0;
            return false;
        }
        void Reset() noexcept
        {
            lo = 0;
            hi = 0;
        }
        [[nodiscard]] bool HasAny() const noexcept { return lo != 0 || hi != 0; }
    };

    // Per-use material with overridable properties and dirty tracking.
    class MaterialInstance
    {
    public:
        explicit MaterialInstance(Material* material) : m_material(RefPtr<Material>(material))
        {
            if (material != nullptr && material->UniformDataSize() > 0)
            {
                m_uniformData.Resize(material->UniformDataSize());
                const Span<const u8> defaults = material->DefaultUniformData();
                for (usize i = 0; i < defaults.Size() && i < m_uniformData.Size(); ++i)
                {
                    m_uniformData[i] = defaults[i];
                }
            }
            if (material != nullptr)
            {
                // Each effect group's values, which this instance may override apart from the
                // shader's buffer (`Wind.Strength`).
                for (const MaterialEffectGroup& group : material->EffectGroups())
                {
                    m_effectData.PushBack(group.defaults);
                }
            }
        }

        ~MaterialInstance()
        {
            if (m_sink != nullptr)
            {
                m_sink->ReleaseInstance(this);
            }
        }

        MaterialInstance(const MaterialInstance&) = delete;
        MaterialInstance& operator=(const MaterialInstance&) = delete;

        [[nodiscard]] Material* GetMaterial() const noexcept { return m_material.Get(); }

        // --- property setters (write override + mark dirty) ---
        void SetFloat(StringView n, f32 v) { WriteUniform(n, &v, sizeof(v)); }
        void SetFloat2(StringView n, Float2 v) { WriteUniform(n, &v, sizeof(v)); }
        void SetFloat3(StringView n, Float3 v) { WriteUniform(n, &v, sizeof(v)); }
        void SetFloat4(StringView n, Float4 v) { WriteUniform(n, &v, sizeof(v)); }
        void SetColor(StringView n, Float4 c) { SetFloat4(n, c); }

        void SetTexture(StringView n, rhi::TextureViewHandle tex)
        {
            const isize i = m_material->GetPropertyIndex(n);
            if (i < 0 || !m_material->GetProperty(static_cast<usize>(i)).IsTexture())
            {
                return;
            }
            m_textures.InsertOrAssign(static_cast<usize>(i), tex);
            m_overrides.Set(static_cast<usize>(i));
            SetBindGroupDirty();
        }
        void SetSampler(StringView n, rhi::SamplerHandle s)
        {
            const isize i = m_material->GetPropertyIndex(n);
            if (i < 0 || !m_material->GetProperty(static_cast<usize>(i)).IsSampler())
            {
                return;
            }
            m_samplers.InsertOrAssign(static_cast<usize>(i), s);
            m_overrides.Set(static_cast<usize>(i));
            SetBindGroupDirty();
        }

        // --- effective values (override else material default) ---
        [[nodiscard]] rhi::TextureViewHandle GetTexture(usize propIndex) const
        {
            if (m_overrides.IsSet(propIndex))
            {
                rhi::TextureViewHandle const* p = m_textures.Find(propIndex);
                if (p != nullptr)
                {
                    return *p;
                }
            }
            return m_material->GetDefaultTexture(propIndex);
        }
        [[nodiscard]] rhi::SamplerHandle GetSampler(usize propIndex) const
        {
            if (m_overrides.IsSet(propIndex))
            {
                rhi::SamplerHandle const* p = m_samplers.Find(propIndex);
                if (p != nullptr)
                {
                    return *p;
                }
            }
            return m_material->GetDefaultSampler(propIndex);
        }
        [[nodiscard]] Span<const u8> UniformData() const noexcept
        {
            return m_uniformData.Size() > 0
                       ? Span<const u8>{m_uniformData.Data(), m_uniformData.Size()}
                       : m_material->DefaultUniformData();
        }

        // The values of the material's effect group `groupIndex` this instance draws with (its
        // overrides over the material's).
        [[nodiscard]] Span<const u8> EffectData(usize groupIndex) const noexcept
        {
            if (groupIndex < m_effectData.Size())
            {
                return Span<const u8>{m_effectData[groupIndex].Data(), m_effectData[groupIndex].Size()};
            }
            if (groupIndex < m_material->EffectGroupCount())
            {
                const Array<u8>& defaults = m_material->GetEffectGroup(groupIndex).defaults;
                return Span<const u8>{defaults.Data(), defaults.Size()};
            }
            return {};
        }

        // Every effect group back to the material's values.
        void ResetEffects()
        {
            bool changed = false;
            for (usize g = 0; g < m_effectData.Size() && g < m_material->EffectGroupCount(); ++g)
            {
                const Array<u8>& defaults = m_material->GetEffectGroup(g).defaults;
                if (m_effectData[g].Size() == defaults.Size() && defaults.Size() > 0)
                {
                    MemCopy(m_effectData[g].Data(), defaults.Data(), defaults.Size());
                    changed = true;
                }
            }
            if (changed)
            {
                SetUniformDirty();
            }
        }

        void ResetProperty(StringView n)
        {
            usize group = 0;
            if (const MaterialPropertyDef* e = m_material->FindEffectProperty(n, &group))
            {
                const Array<u8>& defaults = m_material->GetEffectGroup(group).defaults;
                if (group < m_effectData.Size() &&
                    static_cast<usize>(e->offset) + e->size <= m_effectData[group].Size() &&
                    static_cast<usize>(e->offset) + e->size <= defaults.Size())
                {
                    MemCopy(m_effectData[group].Data() + e->offset, defaults.Data() + e->offset, e->size);
                    SetUniformDirty();
                }
                return;
            }
            const isize idx = m_material->GetPropertyIndex(n);
            if (idx < 0)
            {
                return;
            }
            const usize i = static_cast<usize>(idx);
            const MaterialPropertyDef& d = m_material->GetProperty(i);
            if (d.IsUniform() && m_uniformData.Size() >= d.offset + d.size)
            {
                const Span<const u8> defaults = m_material->DefaultUniformData();
                if (defaults.Size() >= d.offset + d.size)
                {
                    MemCopy(m_uniformData.Data() + d.offset, defaults.Data() + d.offset, d.size);
                }
                SetUniformDirty();
            }
            else if (d.IsTexture())
            {
                m_textures.Remove(i);
                SetBindGroupDirty();
            }
            else if (d.IsSampler())
            {
                m_samplers.Remove(i);
                SetBindGroupDirty();
            }
            m_overrides.Clear(i);
        }

        // --- dirty-state (driven by MaterialSystem) ---
        [[nodiscard]] bool IsUniformDirty() const noexcept { return m_uniformDirty; }
        [[nodiscard]] bool IsBindGroupDirty() const noexcept { return m_bindGroupDirty; }
        void ClearUniformDirty() noexcept { m_uniformDirty = false; }
        void ClearBindGroupDirty() noexcept { m_bindGroupDirty = false; }
        void MarkUniformDirty() { SetUniformDirty(); }
        void MarkBindGroupDirty() { SetBindGroupDirty(); }

        // Moves with every change of a value, texture or sampler: what was made from the instance
        // is out of date when its revision is not this one.
        [[nodiscard]] u32 Revision() const noexcept { return m_revision; }

        // --- wiring used only by the renderer that draws with the instance ---
        // Its values' rows in the renderer's material table, its effects' before its own constants, and
        // its textures' shared group.
        struct TableSlot
        {
            u32 row = 0xFFFFFFFFu;
            u32 rowCount = 0;
            u32 constantsRow = 0;     // where its own constants begin: the row its draws carry
            u32 revision = 0;         // the Revision() the rows and the group were made from
            u64 shaderChanges = 0;    // and the shader system's Changes()
            bool ready = false;       // both were made, and the shader reads them
            bool depth = false;       // and so does the program its depth and shadow draws run
            f32 cutoff = 0.5f;        // the threshold the built-in one cuts out at
            u32 kind = 0xFFFFFFFFu;   // the renderer's last answer to how it draws, its values apart
            rhi::BindGroupHandle textures{};
        };
        [[nodiscard]] TableSlot& Table() noexcept { return m_table; }

        // --- wiring used only by MaterialSystem ---
        void SetSink(IMaterialInstanceSink* sink) noexcept { m_sink = sink; }
        [[nodiscard]] rhi::BindGroupLayoutHandle BindGroupLayout() const noexcept
        {
            return m_bindGroupLayout;
        }
        void SetBindGroupLayout(rhi::BindGroupLayoutHandle l) noexcept { m_bindGroupLayout = l; }

    private:
        void WriteUniform(StringView n, const void* src, usize bytes)
        {
            // `Effect.Property`: a value of an effect group, in its own buffer.
            usize group = 0;
            if (const MaterialPropertyDef* e = m_material->FindEffectProperty(n, &group))
            {
                if (group < m_effectData.Size() && bytes <= e->size &&
                    static_cast<usize>(e->offset) + bytes <= m_effectData[group].Size())
                {
                    MemCopy(m_effectData[group].Data() + e->offset, src, bytes);
                    SetUniformDirty();
                }
                return;
            }
            const isize idx = m_material->GetPropertyIndex(n);
            if (idx < 0)
            {
                return;
            }
            const usize i = static_cast<usize>(idx);
            const MaterialPropertyDef& d = m_material->GetProperty(i);
            // Never wider than the property: a Float4 written to a float would spill into the next.
            if (!d.IsUniform() || bytes > d.size || m_uniformData.Size() < d.offset + bytes)
            {
                return;
            }
            MemCopy(m_uniformData.Data() + d.offset, src, bytes);
            m_overrides.Set(i);
            SetUniformDirty();
        }
        void SetUniformDirty()
        {
            ++m_revision;
            if (m_uniformDirty)
            {
                return;
            }
            m_uniformDirty = true;
        }
        void SetBindGroupDirty()
        {
            ++m_revision;
            if (m_bindGroupDirty)
            {
                return;
            }
            m_bindGroupDirty = true;
        }

        RefPtr<Material> m_material; // owned (keeps a reloaded-away material alive while cached)
        IMaterialInstanceSink* m_sink = nullptr;      // borrowed (the MaterialSystem)
        Array<u8> m_uniformData;                      // override uniform buffer
        Array<Array<u8>> m_effectData;                // override values per effect group
        HashMap<usize, rhi::TextureViewHandle> m_textures; // override textures by property index
        HashMap<usize, rhi::SamplerHandle> m_samplers;     // override samplers by property index
        PropertyOverrideMask m_overrides;
        rhi::BindGroupLayoutHandle m_bindGroupLayout{}; // set by MaterialSystem for PSO creation
        TableSlot m_table;
        u32 m_revision = 1;
        bool m_uniformDirty = true;
        bool m_bindGroupDirty = true;
    };

} // namespace foundation::materials
