// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Materials - the `:system` partition.
///
/// MaterialSystem: owns material instances' GPU resources and infers the bind-group layout
/// from a material's declared property list. The uniforms share one uniform buffer at binding
/// 0, each effect group gets its own uniform buffer from binding 1, and each texture or sampler
/// gets its own entry. A new material or custom shader therefore needs no renderer changes.
/// Layouts are cached by content hash; instance uniform buffers and bind groups are (re)built
/// lazily, when a draw prepares a dirty instance (PrepareInstance).

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"

export module foundation.materials:system;

import foundation.core;
import foundation.rhi;
import :types;
import :material;
import :instance;

using namespace foundation::core;
namespace rhi = foundation::rhi;

export namespace foundation::materials
{
    class MaterialSystem final : public IMaterialInstanceSink
    {
    public:
        MaterialSystem() = default;
        ~MaterialSystem() override { Shutdown(); }

        MaterialSystem(const MaterialSystem&) = delete;
        MaterialSystem& operator=(const MaterialSystem&) = delete;

        // Binds the system to a device and creates default GPU resources: a sampler, and white
        // and flat-normal 1x1 fallback textures used when a texture slot is unbound.
        Status Initialize(rhi::Device& device)
        {
            m_device = &device;
            m_queue = device.GetQueue(rhi::QueueType::Graphics);
            if (m_queue == nullptr)
            {
                return Status{ErrorCode::Unknown};
            }
            return CreateDefaultResources();
        }

        [[nodiscard]] rhi::Device* Device() const noexcept { return m_device; }
        [[nodiscard]] rhi::SamplerHandle DefaultSampler() const noexcept { return m_defaultSampler; }
        [[nodiscard]] rhi::TextureViewHandle WhiteTexture() const noexcept { return m_whiteView; }
        [[nodiscard]] rhi::TextureViewHandle NormalTexture() const noexcept { return m_normalView; }
        [[nodiscard]] rhi::TextureViewHandle BlackTexture() const noexcept { return m_blackView; }

        // Ensures the instance's uniform buffer is up to date and returns it (null if the material
        // declares no uniforms). Lets a renderer assemble its own fixed set-2 layout (UBO and textures)
        // while still sourcing the packed uniform data from the material system.
        [[nodiscard]] rhi::BufferHandle EnsureUniformBuffer(MaterialInstance& instance)
        {
            Material* material = instance.GetMaterial();
            if (material == nullptr || material->UniformDataSize() == 0)
            {
                return {};
            }
            instance.SetSink(this);
            if (instance.IsUniformDirty())
            {
                if (!UpdateUniformBuffer(instance))
                {
                    return {};
                }
                instance.ClearUniformDirty();
            }
            rhi::BufferHandle* buf = m_uniformBuffers.Find(&instance);
            return buf != nullptr ? *buf : rhi::BufferHandle{};
        }

        // Bind-group layout inferred from the material's property definitions, cached.
        [[nodiscard]] rhi::BindGroupLayoutHandle GetOrCreateLayout(Material& material)
        {
            const u64 hash = ComputeLayoutHash(material);
            if (rhi::BindGroupLayoutHandle* cached = m_layoutCache.Find(hash))
            {
                return *cached;
            }

            Array<rhi::BindGroupLayoutEntry> entries;

            bool hasUniforms = false;
            for (const MaterialPropertyDef& p : material.Properties())
            {
                if (p.IsUniform())
                {
                    hasUniforms = true;
                    break;
                }
            }
            if (hasUniforms && material.UniformDataSize() > 0)
            {
                // Vertex too: a surface shader's Vertex() reads its material's properties.
                entries.PushBack(rhi::BindGroupLayoutEntry::UniformBuffer(
                    0, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment));
            }
            // Each effect group's buffer, right after the material's (the bind group pushes them at
            // the same positions: WebGPU matches entries by position). An effect block binds at
            // b1 of the material's set (kShaderEffectRegister). The engine declares one effect per
            // flag and its shaders declare one (Wind), so a second group would take b2, which no
            // shader declares; effects would need registers of their own first. The stage is
            // Vertex because the effects are vertex effects (the sway).
            u32 effectBinding = kFirstEffectBinding;
            for (const MaterialEffectGroup& group : material.EffectGroups())
            {
                if (group.uniformSize > 0)
                {
                    entries.PushBack(rhi::BindGroupLayoutEntry::UniformBuffer(
                        effectBinding++, rhi::ShaderStage::Vertex));
                }
            }

            u32 texBinding = 0, sampBinding = 0;
            for (const MaterialPropertyDef& p : material.Properties())
            {
                switch (p.type)
                {
                case MaterialPropertyType::Texture2D:
                    entries.PushBack(rhi::BindGroupLayoutEntry::SampledTexture(
                        texBinding++, rhi::ShaderStage::Fragment));
                    break;
                case MaterialPropertyType::TextureCube:
                    entries.PushBack(rhi::BindGroupLayoutEntry::SampledTexture(
                        texBinding++, rhi::ShaderStage::Fragment,
                        rhi::TextureViewDimension::TextureCube));
                    break;
                case MaterialPropertyType::Sampler:
                    entries.PushBack(rhi::BindGroupLayoutEntry::Sampler(
                        sampBinding++, rhi::ShaderStage::Fragment));
                    break;
                default:
                    break; // scalars live in the uniform buffer
                }
            }
            if (entries.IsEmpty())
            {
                return {};
            }

            rhi::BindGroupLayoutDesc desc{};
            desc.entries = Span<const rhi::BindGroupLayoutEntry>{entries.Data(), entries.Size()};
            rhi::BindGroupLayoutHandle layout{};
            if (!m_device->CreateBindGroupLayout(desc, layout).IsOk())
            {
                return {};
            }
            m_layoutCache.InsertOrAssign(hash, layout);
            return layout;
        }

        // (Re)builds an instance's uniform buffer and bind group if dirty. Returns its
        // bind group, ready to bind for rendering.
        [[nodiscard]] rhi::BindGroupHandle PrepareInstance(MaterialInstance& instance,
                                                      rhi::BindGroupLayoutHandle layout = {})
        {
            Material* material = instance.GetMaterial();
            if (material == nullptr)
            {
                return {};
            }
            instance.SetSink(this);

            rhi::BindGroupLayoutHandle bgLayout = layout;
            if (!bgLayout.IsValid())
            {
                bgLayout = GetOrCreateLayout(*material);
            }
            if (!bgLayout.IsValid())
            {
                return {};
            }

            if (instance.IsUniformDirty() && HasUniformBuffers(*material))
            {
                if (!UpdateUniformBuffer(instance))
                {
                    return {};
                }
                instance.ClearUniformDirty();
            }
            instance.SetBindGroupLayout(bgLayout);

            if (instance.IsBindGroupDirty())
            {
                if (!UpdateBindGroup(instance, bgLayout))
                {
                    return {};
                }
                instance.ClearBindGroupDirty();
            }
            rhi::BindGroupHandle* bg = m_bindGroups.Find(&instance);
            return (bg != nullptr) ? *bg : rhi::BindGroupHandle{};
        }

        // A bind group over the instance's textures and samplers alone, one for every instance with
        // the same ones: for a shader that reads its constants elsewhere (ShaderFlags::MaterialTable),
        // so materials that differ only by them bind the same group. It has the material's own layout,
        // its constant buffers' places filled by one buffer nothing reads. Kept until the last instance
        // that uses it changes its textures or goes. None when it could not be made.
        [[nodiscard]] rhi::BindGroupHandle PrepareTextureGroup(MaterialInstance& instance)
        {
            Material* material = instance.GetMaterial();
            if (material == nullptr)
            {
                return {};
            }
            const rhi::BindGroupLayoutHandle layout = GetOrCreateLayout(*material);
            if (!layout.IsValid() || material->UniformDataSize() > kUnreadUniformBytes || !EnsureUnreadUniforms())
            {
                return {};
            }
            instance.SetSink(this);
            Array<rhi::BindGroupEntry> entries;
            Array<u64> identity;
            identity.PushBack(layout.Key());
            if (!GatherEntries(instance, /*textureGroup*/ true, entries, &identity))
            {
                return {};
            }
            const u64 key = HashBytes(identity.Data(), identity.Size() * sizeof(u64));
            if (const u64* held = m_textureGroupOf.Find(&instance))
            {
                if (*held == key)
                {
                    const TextureGroup* group = m_textureGroups.Find(key);
                    return group != nullptr ? group->group : rhi::BindGroupHandle{};
                }
                ReleaseTextureGroup(&instance);
            }
            TextureGroup* group = m_textureGroups.Find(key);
            if (group != nullptr && (group->identity.Size() != identity.Size() ||
                                     MemCompare(group->identity.Data(), identity.Data(), identity.Size() * sizeof(u64)) != 0))
            {
                return {}; // other textures hashed here: the instance draws with its own group
            }
            if (group == nullptr)
            {
                rhi::BindGroupDesc desc{};
                desc.layout = layout;
                desc.entries = Span<const rhi::BindGroupEntry>{entries.Data(), entries.Size()};
                TextureGroup created;
                if (!m_device->CreateBindGroup(desc, created.group).IsOk())
                {
                    return {};
                }
                created.identity = Move(identity);
                group = &m_textureGroups.InsertOrAssign(key, Move(created));
            }
            ++group->users;
            const rhi::BindGroupHandle handle = group->group;
            m_textureGroupOf.InsertOrAssign(&instance, key);
            return handle;
        }
        // The instance's values as its buffers would hold them (colours linear), in whole 16-byte rows:
        // its effect groups', the first group last, then its own constants, so a shader finds both from
        // where the constants begin (GenerateEffectDeclaration). That place is returned, in rows.
        static u32 EncodeConstants(const MaterialInstance& instance, Array<u8>& out)
        {
            const Material& material = *instance.GetMaterial();
            u32 own = 0;
            for (const MaterialEffectGroup& group : material.EffectGroups())
            {
                own += group.uniformSize; // a whole row already (Material::SetEffectGroup)
            }
            out.Clear();
            out.Resize(own + ((material.UniformDataSize() + 15u) & ~15u), static_cast<u8>(0));
            u32 at = own;
            for (usize g = 0; g < material.EffectGroupCount(); ++g)
            {
                const MaterialEffectGroup& group = material.GetEffectGroup(g);
                at -= group.uniformSize;
                const Span<const u8> values = instance.EffectData(g);
                if (values.Size() > 0 && values.Size() <= group.uniformSize)
                {
                    EncodeUniformsForGpu(
                        Span<const MaterialPropertyDef>{group.properties.Data(), group.properties.Size()}, values,
                        out.Data() + at);
                }
            }
            const Span<const u8> data = instance.UniformData();
            if (data.Size() > 0)
            {
                EncodeUniformsForGpu(material, data, out.Data() + own);
            }
            return own / 16u;
        }
        // How many texture groups are kept (tests, measurements).
        [[nodiscard]] usize TextureGroupCount() const noexcept { return m_textureGroups.Size(); }

        [[nodiscard]] rhi::BindGroupHandle GetBindGroup(MaterialInstance& instance)
        {
            rhi::BindGroupHandle* bg = m_bindGroups.Find(&instance);
            return (bg != nullptr) ? *bg : rhi::BindGroupHandle{};
        }

        // Hands the instance's uniform buffer to the caller (removed from the system) without
        // destroying it, like DetachBindGroup. ReleaseInstance frees immediately, so an instance
        // that in-flight frames may still reference must have both its bind group and its
        // uniform buffer detached for deferred retirement before it dies; detaching only the
        // bind group frees memory the GPU is still using.
        [[nodiscard]] rhi::BufferHandle DetachUniformBuffer(MaterialInstance* instance)
        {
            if (instance == nullptr)
            {
                return {};
            }
            if (rhi::BufferHandle* buf = m_uniformBuffers.Find(instance))
            {
                rhi::BufferHandle b = *buf;
                m_uniformBuffers.Remove(instance);
                return b;
            }
            return {};
        }

        // Hands the instance's effect buffers to the caller (removed from the system) without
        // destroying them, appended to `out`: DetachUniformBuffer for the effect groups'
        // buffers, retired the same way.
        void DetachEffectBuffers(MaterialInstance* instance, Array<rhi::BufferHandle>& out)
        {
            if (instance == nullptr)
            {
                return;
            }
            if (EffectBuffers* buffers = m_effectBuffers.Find(instance))
            {
                for (rhi::BufferHandle b : buffers->buffers)
                {
                    if (b.IsValid())
                    {
                        out.PushBack(b);
                    }
                }
                m_effectBuffers.Remove(instance);
            }
        }

        // Hands the instance's bind group to the caller (removed from the system) without
        // destroying it, for deferred retirement while in-flight frames may still bind it.
        [[nodiscard]] rhi::BindGroupHandle DetachBindGroup(MaterialInstance* instance)
        {
            if (instance == nullptr)
            {
                return {};
            }
            if (rhi::BindGroupHandle* bg = m_bindGroups.Find(instance))
            {
                rhi::BindGroupHandle g = *bg;
                m_bindGroups.Remove(instance);
                return g;
            }
            return {};
        }

        void ReleaseInstance(MaterialInstance* instance) override
        {
            if (instance == nullptr)
            {
                return;
            }
            ReleaseTextureGroup(instance);
            if (rhi::BindGroupHandle* bg = m_bindGroups.Find(instance))
            {
                rhi::BindGroupHandle g = *bg;
                m_device->DestroyBindGroup(g);
                m_bindGroups.Remove(instance);
            }
            if (rhi::BufferHandle* buf = m_uniformBuffers.Find(instance))
            {
                rhi::BufferHandle b = *buf;
                m_device->DestroyBuffer(b);
                m_uniformBuffers.Remove(instance);
            }
            if (EffectBuffers* buffers = m_effectBuffers.Find(instance))
            {
                for (rhi::BufferHandle b : buffers->buffers)
                {
                    if (b.IsValid())
                    {
                        m_device->DestroyBuffer(b);
                    }
                }
                m_effectBuffers.Remove(instance);
            }
        }

        // Sampler cache keyed by address/filter combination.
        [[nodiscard]] rhi::SamplerHandle 
        GetOrCreateSampler(rhi::AddressMode u, rhi::AddressMode v,
                           rhi::FilterMode minF = rhi::FilterMode::Linear,
                           rhi::FilterMode magF = rhi::FilterMode::Linear,
                           rhi::MipmapFilterMode mip = rhi::MipmapFilterMode::Linear)
        {
            const u64 key = static_cast<u64>(u) | (static_cast<u64>(v) << 4) |
                            (static_cast<u64>(minF) << 8) | (static_cast<u64>(magF) << 12) |
                            (static_cast<u64>(mip) << 16);
            if (rhi::SamplerHandle* cached = m_samplerCache.Find(key))
            {
                return *cached;
            }

            rhi::SamplerDesc desc{};
            desc.addressU = u;
            desc.addressV = v;
            desc.addressW = rhi::AddressMode::Repeat;
            desc.minFilter = minF;
            desc.magFilter = magF;
            desc.mipmapFilter = mip;
            rhi::SamplerHandle sampler{};
            if (!m_device->CreateSampler(desc, sampler).IsOk())
            {
                return m_defaultSampler;
            }
            m_samplerCache.InsertOrAssign(key, sampler);
            return sampler;
        }

    private:
        Status CreateDefaultResources()
        {
            // The default material sampler repeats, the glTF default. Assets rely on it: UVs may
            // lie outside [0,1] (DamagedHelmet's V coordinates are in [1,2]), and clamping smears
            // them into the edge texels. Materials that want clamp get it per sampler through
            // GetOrCreateSampler.
            rhi::SamplerDesc sd{};
            sd.addressU = rhi::AddressMode::Repeat;
            sd.addressV = rhi::AddressMode::Repeat;
            sd.addressW = rhi::AddressMode::Repeat;
            if (!m_device->CreateSampler(sd, m_defaultSampler).IsOk())
            {
                return Status{ErrorCode::Unknown};
            }

            if (!CreateTexture1x1(Color32{255, 255, 255, 255}, m_whiteTex, m_whiteView))
            {
                return Status{ErrorCode::Unknown};
            }
            if (!CreateTexture1x1(Color32{128, 128, 255, 255}, m_normalTex, m_normalView))
            {
                return Status{ErrorCode::Unknown};
            }
            if (!CreateTexture1x1(Color32{0, 0, 0, 255}, m_blackTex, m_blackView))
            {
                return Status{ErrorCode::Unknown};
            }
            if (!CreateTexture1x1(Color32{255, 255, 255, 255}, m_whiteCubeTex, m_whiteCubeView,
                                  /*cube*/ true))
            {
                return Status{ErrorCode::Unknown};
            }
            return Status{};
        }

        // A 1x1 texture of one colour; `cube` makes it six layers seen as a cube.
        bool CreateTexture1x1(Color32 color, rhi::TextureHandle& outTex, rhi::TextureViewHandle& outView,
                              bool cube = false)
        {
            const u32 layers = cube ? 6u : 1u;
            rhi::TextureDesc td{};
            td.dimension = rhi::TextureDimension::Texture2D;
            td.format = rhi::TextureFormat::RGBA8Unorm;
            td.width = 1;
            td.height = 1;
            td.arrayLayerCount = layers;
            td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            td.label = cube ? u8"1x1.cube" : u8"1x1";
            if (!m_device->CreateTexture(td, outTex).IsOk())
            {
                return false;
            }

            const u8 pixel[4] = {color.r, color.g, color.b, color.a};
            rhi::TransferBatch* tb = nullptr;
            if (m_queue->CreateTransferBatch(tb).IsOk() && tb != nullptr)
            {
                rhi::TextureDataLayout layout{};
                layout.bytesPerRow = 4;
                layout.rowsPerImage = 1;
                for (u32 layer = 0; layer < layers; ++layer)
                {
                    tb->WriteTexture(outTex, Span<const u8>{pixel, 4}, layout, rhi::Extent3D{1, 1, 1},
                                     0, layer);
                }
                (void)tb->Submit();
                m_queue->DestroyTransferBatch(tb);
            }

            rhi::TextureViewDesc vd{};
            vd.format = rhi::TextureFormat::RGBA8Unorm;
            vd.dimension = cube ? rhi::TextureViewDimension::TextureCube
                                : rhi::TextureViewDimension::Texture2D;
            vd.arrayLayerCount = layers;
            return m_device->CreateTextureView(outTex, vd, outView).IsOk();
        }

        // Whether the material has a uniform buffer of any kind: its own or an effect group's.
        [[nodiscard]] static bool HasUniformBuffers(const Material& material) noexcept
        {
            if (material.UniformDataSize() > 0)
            {
                return true;
            }
            for (const MaterialEffectGroup& group : material.EffectGroups())
            {
                if (group.uniformSize > 0)
                {
                    return true;
                }
            }
            return false;
        }

        // The instance's effect group buffers, created on first use and written from its values.
        bool UpdateEffectBuffers(MaterialInstance& instance)
        {
            Material* material = instance.GetMaterial();
            if (material->EffectGroupCount() == 0)
            {
                return true;
            }
            EffectBuffers* buffers = m_effectBuffers.Find(&instance);
            if (buffers == nullptr)
            {
                buffers = &m_effectBuffers.InsertOrAssign(&instance, EffectBuffers{});
            }
            while (buffers->buffers.Size() < material->EffectGroupCount())
            {
                buffers->buffers.PushBack(rhi::BufferHandle{});
            }
            for (usize g = 0; g < material->EffectGroupCount(); ++g)
            {
                const MaterialEffectGroup& group = material->GetEffectGroup(g);
                if (group.uniformSize == 0)
                {
                    continue;
                }
                rhi::BufferHandle& buffer = buffers->buffers[g];
                if (!buffer.IsValid())
                {
                    rhi::BufferDesc bd{};
                    bd.size = group.uniformSize; // a whole row already (Material::SetEffectGroup)
                    bd.usage = rhi::BufferUsage::Uniform;
                    bd.memory = rhi::MemoryLocation::CpuToGpu;
                    if (!m_device->CreateBuffer(bd, buffer).IsOk())
                    {
                        buffer = {};
                        return false;
                    }
                }
                const Span<const u8> data = instance.EffectData(g);
                if (data.Size() > 0 && data.Size() <= group.uniformSize)
                {
                    if (void* ptr = m_device->Map(buffer))
                    {
                        EncodeUniformsForGpu(Span<const MaterialPropertyDef>{group.properties.Data(),
                                                                             group.properties.Size()},
                                             data, static_cast<u8*>(ptr));
                        m_device->Unmap(buffer);
                    }
                }
            }
            return true;
        }

        bool UpdateUniformBuffer(MaterialInstance& instance)
        {
            Material* material = instance.GetMaterial();
            if (!UpdateEffectBuffers(instance))
            {
                return false;
            }
            if (material->UniformDataSize() == 0)
            {
                return true;
            }

            rhi::BufferHandle buffer{};
            if (rhi::BufferHandle* existing = m_uniformBuffers.Find(&instance))
            {
                buffer = *existing;
            }
            else
            {
                rhi::BufferDesc bd{};
                // Round up to 16: an HLSL cbuffer is padded to a 16-byte multiple, so the bound
                // range must cover that even when the declared properties sum to less (a
                // {float4, float, float} block is 24 bytes of data but a 32-byte cbuffer).
                bd.size = (material->UniformDataSize() + 15u) & ~15u;
                bd.usage = rhi::BufferUsage::Uniform;
                bd.memory = rhi::MemoryLocation::CpuToGpu;
                if (!m_device->CreateBuffer(bd, buffer).IsOk())
                {
                    return false;
                }
                m_uniformBuffers.InsertOrAssign(&instance, buffer);
            }

            const Span<const u8> data = instance.UniformData();
            if (data.Size() > 0)
            {
                if (void* ptr = m_device->Map(buffer))
                {
                    EncodeUniformsForGpu(*material, data, static_cast<u8*>(ptr));
                    m_device->Unmap(buffer);
                }
            }
            return true;
        }

        // The instance's bind group entries, in its layout's order. For a texture group the constant
        // buffers are the unread one, and `identity` takes every texture's and sampler's handle.
        bool GatherEntries(MaterialInstance& instance, bool textureGroup, Array<rhi::BindGroupEntry>& entries,
                           Array<u64>* identity)
        {
            Material* material = instance.GetMaterial();
            if (textureGroup)
            {
                if (material->UniformDataSize() > 0)
                {
                    entries.PushBack(rhi::BindGroupEntry::BufferEntry(m_unreadUniforms, 0, material->UniformDataSize()));
                }
            }
            else if (rhi::BufferHandle* buf = m_uniformBuffers.Find(&instance))
            {
                entries.PushBack(
                    rhi::BindGroupEntry::BufferEntry(*buf, 0, material->UniformDataSize()));
            }
            // The effect groups' buffers, in the layout's order (GetOrCreateLayout).
            if (material->EffectGroupCount() > 0)
            {
                const EffectBuffers* buffers = m_effectBuffers.Find(&instance);
                for (usize g = 0; g < material->EffectGroupCount(); ++g)
                {
                    const MaterialEffectGroup& group = material->GetEffectGroup(g);
                    if (group.uniformSize == 0)
                    {
                        continue;
                    }
                    if (textureGroup)
                    {
                        if (group.uniformSize > kUnreadUniformBytes)
                        {
                            return false;
                        }
                        entries.PushBack(rhi::BindGroupEntry::BufferEntry(m_unreadUniforms, 0, group.uniformSize));
                        continue;
                    }
                    if (buffers == nullptr || g >= buffers->buffers.Size() || !buffers->buffers[g].IsValid())
                    {
                        return false; // never written: the layout's entry would go unfilled
                    }
                    entries.PushBack(rhi::BindGroupEntry::BufferEntry(buffers->buffers[g], 0, group.uniformSize));
                }
            }

            usize propIndex = 0;
            for (const MaterialPropertyDef& p : material->Properties())
            {
                if (p.IsTexture())
                {
                    rhi::TextureViewHandle view = instance.GetTexture(propIndex);
                    if (!view.IsValid())
                    {
                        // Neutral textures for unbound slots: a normal map decodes to (0,0,1), the
                        // geometric normal; every other map (albedo, metallic-roughness, occlusion,
                        // emissive) multiplies its factor, so white is the identity. For emission
                        // glTF defines factor x texture with the texture white when absent, so a glow
                        // authored as a colour alone shows, and a material that does not glow has a
                        // black EmissiveColor.
                        // A cube slot takes a white cube: its layout wants a cube view.
                        view = p.type == MaterialPropertyType::TextureCube ? m_whiteCubeView
                               : Contains(p.name, u8"ormal")               ? m_normalView
                                                                          : m_whiteView;
                    }
                    if (view.IsValid())
                    {
                        entries.PushBack(rhi::BindGroupEntry::TextureEntry(view));
                        if (identity != nullptr)
                        {
                            identity->PushBack(view.Key());
                        }
                    }
                }
                else if (p.IsSampler())
                {
                    rhi::SamplerHandle s = instance.GetSampler(propIndex);
                    if (!s.IsValid())
                    {
                        s = GetOrCreateSampler(material->samplerU, material->samplerV);
                    }
                    if (!s.IsValid())
                    {
                        s = m_defaultSampler;
                    }
                    if (s.IsValid())
                    {
                        entries.PushBack(rhi::BindGroupEntry::SamplerEntry(s));
                        if (identity != nullptr)
                        {
                            identity->PushBack(s.Key());
                        }
                    }
                }
                ++propIndex;
            }
            return !entries.IsEmpty();
        }

        // One buffer bound where a texture group's layout has a constant buffer no shader reads.
        bool EnsureUnreadUniforms()
        {
            if (m_unreadUniforms.IsValid())
            {
                return true;
            }
            rhi::BufferDesc bd{};
            bd.size = kUnreadUniformBytes;
            bd.usage = rhi::BufferUsage::Uniform;
            bd.memory = rhi::MemoryLocation::CpuToGpu;
            bd.label = u8"material.unread";
            if (!m_device->CreateBuffer(bd, m_unreadUniforms).IsOk())
            {
                m_unreadUniforms = {};
                return false;
            }
            return true;
        }

        // Lets go of the instance's texture group, destroyed with its last user.
        void ReleaseTextureGroup(MaterialInstance* instance)
        {
            const u64* held = m_textureGroupOf.Find(instance);
            if (held == nullptr)
            {
                return;
            }
            const u64 key = *held;
            m_textureGroupOf.Remove(instance);
            TextureGroup* group = m_textureGroups.Find(key);
            if (group != nullptr && --group->users == 0)
            {
                m_device->DestroyBindGroup(group->group); // the device keeps it for frames in flight
                m_textureGroups.Remove(key);
            }
        }

        bool UpdateBindGroup(MaterialInstance& instance, rhi::BindGroupLayoutHandle layout)
        {
            Array<rhi::BindGroupEntry> entries;
            if (!GatherEntries(instance, /*textureGroup*/ false, entries, nullptr))
            {
                return false;
            }

            if (rhi::BindGroupHandle* old = m_bindGroups.Find(&instance))
            {
                // The replaced group may still be bound by an in-flight frame: the device keeps it
                // until that frame has run.
                m_device->DestroyBindGroup(*old);
                m_bindGroups.Remove(&instance);
            }

            rhi::BindGroupDesc desc{};
            desc.layout = layout;
            desc.entries = Span<const rhi::BindGroupEntry>{entries.Data(), entries.Size()};
            rhi::BindGroupHandle bg{};
            if (!m_device->CreateBindGroup(desc, bg).IsOk())
            {
                return false;
            }
            m_bindGroups.InsertOrAssign(&instance, bg);
            return true;
        }

        static u64 ComputeLayoutHash(Material& material)
        {
            u64 h = 17;
            h = h * 31u + material.UniformDataSize();
            for (const MaterialPropertyDef& p : material.Properties())
            {
                h = h * 31u + static_cast<u64>(p.type);
                h = h * 31u + p.binding;
            }
            // Each effect group adds a binding: a material with one is another layout.
            u64 effectBindings = 0;
            for (const MaterialEffectGroup& group : material.EffectGroups())
            {
                effectBindings += group.uniformSize > 0 ? 1u : 0u;
            }
            h = h * 31u + 0x9E37u + effectBindings;
            return h;
        }

        // Plain substring check; callers search for "ormal" to match "normal" and "Normal".
        static bool Contains(StringView haystack, StringView needle)
        {
            if (needle.Size() == 0 || haystack.Size() < needle.Size())
            {
                return false;
            }
            const usize last = haystack.Size() - needle.Size();
            for (usize i = 0; i <= last; ++i)
            {
                bool match = true;
                for (usize j = 0; j < needle.Size(); ++j)
                {
                    if (haystack[i + j] != needle[j])
                    {
                        match = false;
                        break;
                    }
                }
                if (match)
                {
                    return true;
                }
            }
            return false;
        }

        void Shutdown()
        {
            if (m_device == nullptr)
            {
                return;
            }
            for (auto& e : m_bindGroups)
            {
                m_device->DestroyBindGroup(e.value);
            }
            for (auto& e : m_uniformBuffers)
            {
                m_device->DestroyBuffer(e.value);
            }
            for (auto& e : m_effectBuffers)
            {
                for (rhi::BufferHandle b : e.value.buffers)
                {
                    if (b.IsValid())
                    {
                        m_device->DestroyBuffer(b);
                    }
                }
            }
            m_effectBuffers.Clear();
            for (auto& e : m_layoutCache)
            {
                m_device->DestroyBindGroupLayout(e.value);
            }
            for (auto& e : m_samplerCache)
            {
                m_device->DestroySampler(e.value);
            }
            for (auto& e : m_textureGroups)
            {
                m_device->DestroyBindGroup(e.value.group);
            }
            m_textureGroups.Clear();
            m_textureGroupOf.Clear();
            if (m_unreadUniforms.IsValid())
            {
                m_device->DestroyBuffer(m_unreadUniforms);
                m_unreadUniforms = {};
            }
            m_bindGroups.Clear();
            m_uniformBuffers.Clear();
            m_layoutCache.Clear();
            m_samplerCache.Clear();

            if (m_whiteView)
            {
                m_device->DestroyTextureView(m_whiteView);
            }
            if (m_normalView)
            {
                m_device->DestroyTextureView(m_normalView);
            }
            if (m_blackView)
            {
                m_device->DestroyTextureView(m_blackView);
            }
            if (m_whiteTex)
            {
                m_device->DestroyTexture(m_whiteTex);
            }
            if (m_normalTex)
            {
                m_device->DestroyTexture(m_normalTex);
            }
            if (m_blackTex)
            {
                m_device->DestroyTexture(m_blackTex);
            }
            if (m_whiteCubeView)
            {
                m_device->DestroyTextureView(m_whiteCubeView);
            }
            if (m_whiteCubeTex)
            {
                m_device->DestroyTexture(m_whiteCubeTex);
            }
            if (m_defaultSampler)
            {
                m_device->DestroySampler(m_defaultSampler);
            }
            m_device = nullptr;
        }

        // The binding the first effect group's buffer takes in the material's set (b1:
        // foundation.shaders' kShaderEffectRegister).
        static constexpr u32 kFirstEffectBinding = 1;

        rhi::Device* m_device = nullptr;
        rhi::Queue* m_queue = nullptr;
        rhi::SamplerHandle m_defaultSampler{};

        rhi::TextureHandle m_whiteTex{};
        rhi::TextureViewHandle m_whiteView{};
        rhi::TextureHandle m_normalTex{};
        rhi::TextureViewHandle m_normalView{};
        rhi::TextureHandle m_blackTex{};
        rhi::TextureViewHandle m_blackView{};
        rhi::TextureHandle m_whiteCubeTex{};
        rhi::TextureViewHandle m_whiteCubeView{};

        HashMap<u64, rhi::BindGroupLayoutHandle> m_layoutCache;
        HashMap<u64, rhi::SamplerHandle> m_samplerCache;
        HashMap<MaterialInstance*, rhi::BufferHandle> m_uniformBuffers;
        // Each instance's effect group buffers, by group index (null for a group without uniforms).
        struct EffectBuffers
        {
            Array<rhi::BufferHandle> buffers;
        };
        HashMap<MaterialInstance*, EffectBuffers> m_effectBuffers;
        HashMap<MaterialInstance*, rhi::BindGroupHandle> m_bindGroups;
        // The texture groups (PrepareTextureGroup), by their textures and samplers, and each
        // instance's.
        struct TextureGroup
        {
            rhi::BindGroupHandle group{};
            Array<u64> identity; // the layout's, textures' and samplers' handles
            u32 users = 0;
        };
        static constexpr u32 kUnreadUniformBytes = 16384;
        HashMap<u64, TextureGroup> m_textureGroups;
        HashMap<MaterialInstance*, u64> m_textureGroupOf;
        rhi::BufferHandle m_unreadUniforms{};
    };

} // namespace foundation::materials
