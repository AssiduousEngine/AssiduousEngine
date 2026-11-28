// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Foundation::Render - the `:data` partition.
///
/// The render-data contract, and the boundary that keeps the renderer scene-agnostic.
/// Render data is *extracted and pushed to* the renderer; the renderer never reaches back
/// into a scene (one-way: the scene-integration layer in engine.render depends
/// on this, not the reverse).
///
/// A `RenderData` is a unit of renderable work: a `RenderCategory` tag plus the data a
/// draw needs (`MeshRenderData`, for example, is a world matrix, a mesh and a material). It is
/// allocated from a per-frame `FrameArena` (bump allocator), is trivially destructible, and is
/// valid for one frame. An `ExtractedScene` is the per-scene, once-per-frame, immutable
/// snapshot of all a scene's render data; every view of that scene shares it read-only.
///
/// A `RenderData` carries no view-dependent state: the sort key (which depends on the
/// camera) lives on a per-view `DrawItem`, computed during the view's cull and sort against the
/// shared snapshot.

module;
#include "Core/Prelude.h"
#include <new>
#include <type_traits>

module foundation.render;

import foundation.core;
import foundation.rhi;
import foundation.geometry;
import foundation.materials;

using namespace foundation::core;

namespace foundation::render
{
    CategoryRegistry& Categories() noexcept
    {
        static CategoryRegistry s_registry;
        return s_registry;
    }

    RenderCategory CategoryRegistry::Register(StringView name, SortMode sort, PassAffinity affinity)
    {
        for (u16 i = 0; i < m_count; ++i)
        {
            if (m_info[i].name == name)
            {
                return i;
            }
        }
        if (m_count >= kMaxCategories)
        {
            return kMaxCategories;
        }
        m_info[m_count] = Info{name, sort, affinity};
        return m_count++;
    }

    SortMode CategoryRegistry::Sort(RenderCategory c) const noexcept
    {
        return (c < m_count) ? m_info[c].sort : SortMode::FrontToBack;
    }

    PassAffinity CategoryRegistry::Affinity(RenderCategory c) const noexcept
    {
        return (c < m_count) ? m_info[c].affinity : PassAffinity::None;
    }

    StringView CategoryRegistry::Name(RenderCategory c) const noexcept
    {
        return (c < m_count) ? m_info[c].name : StringView{};
    }
    void* FrameArena::Allocate(usize size, usize alignment)
    {
        // Walk to a chunk that fits (reusing chunks retained across Reset), else grow.
        for (;;)
        {
            if (m_current < m_chunks.Size())
            {
                Chunk& c = m_chunks[m_current];
                const usize base = reinterpret_cast<usize>(c.data);
                const usize aligned = AlignUp(base + m_offset, alignment) - base;
                if (aligned + size <= c.size)
                {
                    m_offset = aligned + size;
                    return c.data + aligned;
                }
                // doesn't fit this chunk: advance to the next
                ++m_current;
                m_offset = 0;
                continue;
            }
            if (!AddChunk(size > m_chunkSize ? size : m_chunkSize))
            {
                return nullptr;
            }
        }
    }

    void FrameArena::Reset() noexcept
    {
        m_current = 0;
        m_offset = 0;
    }

    bool FrameArena::AddChunk(usize size)
    {
        void* mem = m_allocator->Allocate(size, kChunkAlign);
        if (mem == nullptr)
        {
            return false;
        }
        m_chunks.PushBack(Chunk{static_cast<byte*>(mem), size});
        return true;
    }
    void ExtractedScene::AddExternal(RenderData* data)
    {
        if (data != nullptr)
        {
            m_items.PushBack(data);
            m_indexed = false;
        }
    }

    void ExtractedScene::EnsureIndexed() const
    {
        if (m_indexed)
        {
            return;
        }
        const usize count = m_items.Size();
        m_itemBounds.Resize(count);
        m_itemSortInputs.Resize(count);
        m_skinnedMeshItems.Clear();
        m_multiMeshItems.Clear();
        for (usize i = 0; i < count; ++i)
        {
            const RenderData* data = m_items[i];
            if (data == nullptr)
            {
                m_itemBounds[i] = Float4{0.0f, 0.0f, 0.0f, -1.0f}; // no item: never visible
                m_itemSortInputs[i] = ItemSortInput{};
                continue;
            }
            m_itemBounds[i] = Float4{data->worldCenter.x, data->worldCenter.y, data->worldCenter.z, data->worldRadius};
            m_itemSortInputs[i] = ItemSortInput{data->category, data->sortBatchKey};
            if (data->kind == RenderDataKind::Mesh)
            {
                const auto* mesh = static_cast<const MeshRenderData*>(data);
                if (mesh->multiMesh)
                {
                    m_multiMeshItems.PushBack(static_cast<u32>(i));
                }
                else if (mesh->boneMatrices != nullptr && mesh->boneCount > 0)
                {
                    m_skinnedMeshItems.PushBack(static_cast<u32>(i));
                }
            }
        }
        m_indexed = true;
    }

    Span<const Float4> ExtractedScene::ItemBounds() const
    {
        EnsureIndexed();
        return Span<const Float4>{m_itemBounds.Data(), m_itemBounds.Size()};
    }

    Span<const ExtractedScene::ItemSortInput> ExtractedScene::ItemSortInputs() const
    {
        EnsureIndexed();
        return Span<const ItemSortInput>{m_itemSortInputs.Data(), m_itemSortInputs.Size()};
    }

    Span<const u32> ExtractedScene::SkinnedMeshItems() const
    {
        EnsureIndexed();
        return Span<const u32>{m_skinnedMeshItems.Data(), m_skinnedMeshItems.Size()};
    }

    Span<const u32> ExtractedScene::MultiMeshItems() const
    {
        EnsureIndexed();
        return Span<const u32>{m_multiMeshItems.Data(), m_multiMeshItems.Size()};
    }

    Span<const LocalShadowCaster> ExtractedScene::LocalShadowCasters() const noexcept
    {
        return Span<const LocalShadowCaster>{m_localCasters.Data(), m_localCasters.Size()};
    }

    Span<const DecalInstance> ExtractedScene::Decals() const noexcept
    {
        return Span<const DecalInstance>{m_decals.Data(), m_decals.Size()};
    }

    Span<const ReflectionProbe> ExtractedScene::ReflectionProbes() const noexcept
    {
        return Span<const ReflectionProbe>{m_probes.Data(), m_probes.Size()};
    }

    const DirectionalShadow& ExtractedScene::DirectionalShadowData() const noexcept
    {
        return m_shadow;
    }

    void ExtractedScene::Reset() noexcept
    {
        m_items.Clear();
        m_indexed = false;
        m_lights.Clear();
        m_localCasters.Clear();
        m_decals.Clear();
        m_probes.Clear();
        m_ambient = Float3{0.03f, 0.03f, 0.03f};
        m_sky = {};
        m_shadow = {};
        m_shadowSettings = {};
        m_viewOrigin = Float3{0.0f, 0.0f, 0.0f};
        m_hasViewOrigin = false;
        m_timeSeconds = 0.0f;
        m_prevTimeSeconds = 0.0f;
        m_hasTime = false;
        m_sceneSerial = 0;
        m_arena.Reset();
    }

    Span<RenderData* const> ExtractedScene::Items() const noexcept
    {
        return Span<RenderData* const>{m_items.Data(), m_items.Size()};
    }

    Span<const GpuLight> ExtractedScene::Lights() const noexcept
    {
        return Span<const GpuLight>{m_lights.Data(), m_lights.Size()};
    }

    void ExtractedScene::RankLights()
    {
        if (m_lights.Size() <= kMaxLightsPerView)
        {
            return; // every light is shaded: keep extraction order
        }
        const Float3 origin = m_hasViewOrigin ? m_viewOrigin : Float3{0, 0, 0};
        const bool fromOrigin = m_hasViewOrigin;
        // What a light brings to the view: its strongest channel times its intensity, over the
        // distance to the view against its reach (a light whose reach covers the view counts in
        // full, one far off falls with the square of its distance).
        const auto contribution = [&](const GpuLight& light) noexcept
        {
            if (light.type == 0.0f)
            {
                return 3.4e38f; // directional: lights everything
            }
            const f32 strength =
                Max(light.intensity, 0.0f) * Max(Max(light.color.x, light.color.y), light.color.z);
            const f32 reach = Max(light.range, 1.0e-3f);
            if (!fromOrigin)
            {
                return strength * reach * reach;
            }
            const Float3 d = light.positionWS - origin;
            const f32 distanceSq = Dot(d, d);
            return strength * reach * reach / (reach * reach + distanceSq);
        };
        m_lights.Sort([&](const GpuLight& a, const GpuLight& b)
                      { return contribution(a) > contribution(b); });
    }
}
