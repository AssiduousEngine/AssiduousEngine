// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::RenderGraph - :transient_buffer_pool partition
//
// Keeps GPU buffers alive between frames so transient buffers reuse them, as the texture pool
// does for targets: a frame's transient buffers were made and destroyed every frame.

module;
#include "Core/Prelude.h"

export module foundation.rendergraph:transient_buffer_pool;

import foundation.core;
import foundation.rhi;
import :descriptors;

using namespace foundation::core;

export namespace foundation::rendergraph
{
    namespace rhi = foundation::rhi;

    // Matches by the exact size and usage, and lets go of an entry nothing has asked for in
    // maxUnusedFrames frames. The graph's buffers are written on the GPU's queue (no usage maps
    // them), so a buffer reused the next frame is ordered after the frame that used it last.
    class TransientBufferPool
    {
    public:
        TransientBufferPool(IAllocator& allocator, rhi::Device& device) noexcept
            : m_device(&device), m_pool(allocator)
        {
        }
        ~TransientBufferPool() { DestroyAll(); }

        TransientBufferPool(const TransientBufferPool&) = delete;
        TransientBufferPool& operator=(const TransientBufferPool&) = delete;

        i32 maxUnusedFrames = 4;

        [[nodiscard]] usize Count() const noexcept { return m_pool.Size(); }

        // Takes a matching buffer out of the pool; true if there was one.
        [[nodiscard]] bool TryAcquire(const RGBufferDesc& desc, rhi::BufferHandle& buffer)
        {
            for (usize i = 0; i < m_pool.Size(); ++i)
            {
                if (m_pool[i].desc.size == desc.size && m_pool[i].desc.usage == desc.usage)
                {
                    buffer = m_pool[i].buffer;
                    m_pool.RemoveAt(i);
                    return true;
                }
            }
            buffer = {};
            return false;
        }

        void ReturnToPool(const RGBufferDesc& desc, rhi::BufferHandle buffer)
        {
            m_pool.PushBack(PooledBuffer{desc, buffer, 0});
        }

        // Ages the pool, freeing whatever has gone unwanted for longer than maxUnusedFrames.
        void EndFrame()
        {
            for (usize i = m_pool.Size(); i-- > 0;)
            {
                ++m_pool[i].unusedFrames;
                if (m_pool[i].unusedFrames > maxUnusedFrames)
                {
                    m_device->DestroyBuffer(m_pool[i].buffer);
                    m_pool.RemoveAt(i);
                }
            }
        }

        void DestroyAll()
        {
            for (PooledBuffer& entry : m_pool)
            {
                m_device->DestroyBuffer(entry.buffer);
            }
            m_pool.Clear();
        }

    private:
        struct PooledBuffer
        {
            RGBufferDesc desc;
            rhi::BufferHandle buffer{};
            i32 unusedFrames = 0;
        };

        rhi::Device* m_device;
        Array<PooledBuffer> m_pool;
    };
}
