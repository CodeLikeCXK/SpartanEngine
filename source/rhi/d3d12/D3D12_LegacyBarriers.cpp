/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

//= INCLUDES =====================
#include "pch.h"
#include "D3D12_LegacyBarriers.h"
#include "../RHI_Implementation.h"
#include "D3D12_Internal.h"
#include "../../profiling/Profiler.h"
#include <unordered_map>
#include <vector>
#include <mutex>
#include <algorithm>
//================================

namespace spartan::d3d12_legacy_barriers
{
    namespace
    {
        struct LegacyResourceState
        {
            D3D12_HEAP_TYPE                    heap_type         = D3D12_HEAP_TYPE_DEFAULT;
            bool                               is_buffer         = false;
            bool                               is_depth          = false;
            bool                               is_accel_struct   = false;
            bool                               allows_uav        = false;
            uint32_t                           subresource_count = 1;
            D3D12_RESOURCE_STATES              uniform_state     = D3D12_RESOURCE_STATE_COMMON;
            std::vector<D3D12_RESOURCE_STATES> per_subresource;
        };

        std::unordered_map<ID3D12Resource*, LegacyResourceState> g_states;
        std::mutex g_states_mutex;

        D3D12_RESOURCE_STATES layout_to_state(D3D12_BARRIER_LAYOUT layout, bool is_depth, bool allows_uav, D3D12_COMMAND_LIST_TYPE cmd_type)
        {
            if (cmd_type == D3D12_COMMAND_LIST_TYPE_COPY)
            {
                switch (layout)
                {
                    case D3D12_BARRIER_LAYOUT_COPY_SOURCE: return D3D12_RESOURCE_STATE_COPY_SOURCE;
                    case D3D12_BARRIER_LAYOUT_COPY_DEST:   return D3D12_RESOURCE_STATE_COPY_DEST;
                    default:                               return D3D12_RESOURCE_STATE_COMMON;
                }
            }

            if (cmd_type == D3D12_COMMAND_LIST_TYPE_COMPUTE)
            {
                switch (layout)
                {
                    case D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS:         return allows_uav ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COMMON;
                    case D3D12_BARRIER_LAYOUT_SHADER_RESOURCE:          return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    case D3D12_BARRIER_LAYOUT_COPY_SOURCE:              return D3D12_RESOURCE_STATE_COPY_SOURCE;
                    case D3D12_BARRIER_LAYOUT_COPY_DEST:                return D3D12_RESOURCE_STATE_COPY_DEST;
                    case D3D12_BARRIER_LAYOUT_GENERIC_READ:             return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE;
                    default:                                            return D3D12_RESOURCE_STATE_COMMON;
                }
            }

            const D3D12_RESOURCE_STATES direct_tex_read = is_depth
                ? (D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE)
                : (D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE);

            switch (layout)
            {
                case D3D12_BARRIER_LAYOUT_UNDEFINED:
                case D3D12_BARRIER_LAYOUT_COMMON:                   return D3D12_RESOURCE_STATE_COMMON; // also PRESENT
                case D3D12_BARRIER_LAYOUT_RENDER_TARGET:            return D3D12_RESOURCE_STATE_RENDER_TARGET;
                case D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE:      return D3D12_RESOURCE_STATE_DEPTH_WRITE;
                case D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ:       return D3D12_RESOURCE_STATE_DEPTH_READ;
                case D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS:         return allows_uav ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COMMON;
                case D3D12_BARRIER_LAYOUT_SHADER_RESOURCE:          return D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
                case D3D12_BARRIER_LAYOUT_COPY_SOURCE:              return D3D12_RESOURCE_STATE_COPY_SOURCE;
                case D3D12_BARRIER_LAYOUT_COPY_DEST:                return D3D12_RESOURCE_STATE_COPY_DEST;
                case D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE:           return D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
                case D3D12_BARRIER_LAYOUT_RESOLVE_DEST:             return D3D12_RESOURCE_STATE_RESOLVE_DEST;
                case D3D12_BARRIER_LAYOUT_SHADING_RATE_SOURCE:      return D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
                case D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ:
                case D3D12_BARRIER_LAYOUT_GENERIC_READ:             return direct_tex_read;
                default:                                            return D3D12_RESOURCE_STATE_COMMON;
            }
        }

        D3D12_RESOURCE_STATES buffer_access_to_state(D3D12_BARRIER_ACCESS access, bool is_accel_struct, bool allows_uav, D3D12_COMMAND_LIST_TYPE cmd_type)
        {
            if (is_accel_struct && (access & (D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE)))
            {
                return D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
            }

            if (cmd_type == D3D12_COMMAND_LIST_TYPE_COPY)
            {
                if (access & D3D12_BARRIER_ACCESS_COPY_DEST)   return D3D12_RESOURCE_STATE_COPY_DEST;
                if (access & D3D12_BARRIER_ACCESS_COPY_SOURCE) return D3D12_RESOURCE_STATE_COPY_SOURCE;
                return D3D12_RESOURCE_STATE_COMMON;
            }

            if (access == D3D12_BARRIER_ACCESS_NO_ACCESS || access == D3D12_BARRIER_ACCESS_COMMON)
            {
                return D3D12_RESOURCE_STATE_COMMON;
            }

            const bool has_copy_dest   = (access & D3D12_BARRIER_ACCESS_COPY_DEST) != 0;
            const bool has_copy_source = (access & D3D12_BARRIER_ACCESS_COPY_SOURCE) != 0;
            const bool has_uav         = (access & D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) != 0;
            const D3D12_BARRIER_ACCESS non_copy_read_mask =
                D3D12_BARRIER_ACCESS_VERTEX_BUFFER |
                D3D12_BARRIER_ACCESS_CONSTANT_BUFFER |
                D3D12_BARRIER_ACCESS_INDEX_BUFFER |
                D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT |
                D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
            const bool has_non_copy_read = (access & non_copy_read_mask) != 0;

            // Post-copy catch-all (e.g. update_buffer/copy_buffer buffer_gpu_access) or ambiguous CopySrc|CopyDst:
            // transition to COMMON so D3D12 buffer implicit promotion cleanly serves any subsequent read or copy,
            // and explicit UAV writes transition COMMON -> UNORDERED_ACCESS via SynchronizeResources.
            if (has_copy_dest && (has_uav || has_non_copy_read || has_copy_source))
            {
                return D3D12_RESOURCE_STATE_COMMON;
            }
            if (has_copy_dest)
            {
                return D3D12_RESOURCE_STATE_COPY_DEST;
            }
            if (has_uav && allows_uav)
            {
                return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }

            if (has_non_copy_read || has_copy_source)
            {
                if (cmd_type == D3D12_COMMAND_LIST_TYPE_COMPUTE)
                {
                    D3D12_RESOURCE_STATES s = D3D12_RESOURCE_STATE_COMMON;
                    if (access & (D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER))
                    {
                        s |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    }
                    if (access & D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT)
                    {
                        s |= D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
                    }
                    if (has_copy_source)
                    {
                        s |= D3D12_RESOURCE_STATE_COPY_SOURCE;
                    }
                    return s;
                }

                return D3D12_RESOURCE_STATE_GENERIC_READ;
            }

            return D3D12_RESOURCE_STATE_COMMON;
        }

        void push_transition(
            ID3D12GraphicsCommandList*           cmd_list,
            std::vector<D3D12_RESOURCE_BARRIER>& out,
            ID3D12Resource*                      resource,
            UINT                                 subresource,
            D3D12_RESOURCE_STATES                state_before,
            D3D12_RESOURCE_STATES                state_after
        )
        {
            if (state_before == state_after)
            {
                return;
            }

            // Prevent duplicate transition on the same resource+subresource within a single ResourceBarrier batch
            for (const D3D12_RESOURCE_BARRIER& existing : out)
            {
                if (existing.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
                    existing.Transition.pResource == resource &&
                    (existing.Transition.Subresource == subresource ||
                     existing.Transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES ||
                     subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES))
                {
                    cmd_list->ResourceBarrier(static_cast<UINT>(out.size()), out.data());
                    Profiler::m_rhi_pipeline_barriers++;
                    out.clear();
                    break;
                }
            }

            D3D12_RESOURCE_BARRIER b = {};
            b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            b.Transition.pResource   = resource;
            b.Transition.Subresource = subresource;
            b.Transition.StateBefore = state_before;
            b.Transition.StateAfter  = state_after;
            out.push_back(b);
        }

        void push_uav(std::vector<D3D12_RESOURCE_BARRIER>& out, ID3D12Resource* resource)
        {
            D3D12_RESOURCE_BARRIER b = {};
            b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            b.Flags         = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            b.UAV.pResource = resource;
            out.push_back(b);
        }
    }

    HRESULT CreateCommittedResourceCompat(
        const D3D12_HEAP_PROPERTIES* pHeapProperties,
        D3D12_HEAP_FLAGS             HeapFlags,
        const D3D12_RESOURCE_DESC1*  pDesc,
        D3D12_BARRIER_LAYOUT         InitialLayout,
        const D3D12_CLEAR_VALUE*     pOptimizedClearValue,
        UINT32                       NumCastableFormats,
        const DXGI_FORMAT*           pCastableFormats,
        REFIID                       riidResource,
        void**                       ppvResource
    )
    {
        if (d3d12_caps::IsEnhancedBarriersSupported() && RHI_Context::device10)
        {
            return RHI_Context::device10->CreateCommittedResource3(
                pHeapProperties,
                HeapFlags,
                pDesc,
                InitialLayout,
                pOptimizedClearValue,
                nullptr,
                NumCastableFormats,
                pCastableFormats,
                riidResource,
                ppvResource
            );
        }

        if (!pHeapProperties || !pDesc || !ppvResource)
        {
            return E_INVALIDARG;
        }

        D3D12_RESOURCE_DESC legacy_desc = {};
        legacy_desc.Dimension        = pDesc->Dimension;
        legacy_desc.Alignment        = pDesc->Alignment;
        legacy_desc.Width            = pDesc->Width;
        legacy_desc.Height           = pDesc->Height;
        legacy_desc.DepthOrArraySize = pDesc->DepthOrArraySize;
        legacy_desc.MipLevels        = pDesc->MipLevels;
        legacy_desc.Format           = pDesc->Format;
        legacy_desc.SampleDesc       = pDesc->SampleDesc;
        legacy_desc.Layout           = pDesc->Layout;
        legacy_desc.Flags            = pDesc->Flags;

        const bool is_accel_struct = (legacy_desc.Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE) != 0;
        const bool is_buffer       = (legacy_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER);
        const bool is_depth        = (legacy_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0;
        const bool allows_uav      = (legacy_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0;

        D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_COMMON;
        if (pHeapProperties->Type == D3D12_HEAP_TYPE_UPLOAD || pHeapProperties->Type == D3D12_HEAP_TYPE_GPU_UPLOAD)
        {
            initial_state = D3D12_RESOURCE_STATE_GENERIC_READ;
        }
        else if (pHeapProperties->Type == D3D12_HEAP_TYPE_READBACK)
        {
            initial_state = D3D12_RESOURCE_STATE_COPY_DEST;
        }
        else if (is_accel_struct)
        {
            initial_state = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
        }

        HRESULT hr = RHI_Context::device->CreateCommittedResource(
            pHeapProperties,
            HeapFlags,
            &legacy_desc,
            initial_state,
            pOptimizedClearValue,
            riidResource,
            ppvResource
        );

        if (SUCCEEDED(hr) && *ppvResource)
        {
            const uint32_t array_len = (legacy_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D || is_buffer)
                ? 1u
                : std::max<uint32_t>(1u, legacy_desc.DepthOrArraySize);
            const uint32_t mip_count = is_buffer ? 1u : std::max<uint32_t>(1u, legacy_desc.MipLevels);
            RegisterResource(
                static_cast<ID3D12Resource*>(*ppvResource),
                initial_state,
                pHeapProperties->Type,
                is_buffer,
                is_depth,
                is_accel_struct,
                mip_count * array_len,
                allows_uav
            );
        }

        return hr;
    }

    void RegisterResource(
        ID3D12Resource*       resource,
        D3D12_RESOURCE_STATES initial_state,
        D3D12_HEAP_TYPE       heap_type,
        bool                  is_buffer,
        bool                  is_depth,
        bool                  is_accel_struct,
        uint32_t              subresource_count,
        bool                  allows_uav
    )
    {
        if (!resource)
        {
            return;
        }
        std::lock_guard<std::mutex> lock(g_states_mutex);
        LegacyResourceState& s = g_states[resource];
        s.heap_type            = heap_type;
        s.is_buffer            = is_buffer;
        s.is_depth             = is_depth;
        s.is_accel_struct      = is_accel_struct;
        s.allows_uav           = allows_uav;
        s.subresource_count    = std::max(1u, subresource_count);
        s.uniform_state        = initial_state;
        s.per_subresource.clear();
    }

    void SetTrackedState(ID3D12Resource* resource, D3D12_RESOURCE_STATES state)
    {
        if (!resource)
        {
            return;
        }
        std::lock_guard<std::mutex> lock(g_states_mutex);
        auto it = g_states.find(resource);
        if (it != g_states.end())
        {
            it->second.per_subresource.clear();
            it->second.uniform_state = state;
        }
    }

    void RemoveResource(ID3D12Resource* resource)
    {
        if (!resource)
        {
            return;
        }
        std::lock_guard<std::mutex> lock(g_states_mutex);
        g_states.erase(resource);
    }

    void SubmitLegacy(
        ID3D12GraphicsCommandList*   cmd_list,
        const D3D12_GLOBAL_BARRIER*  globals,
        uint32_t                     global_count,
        const D3D12_BUFFER_BARRIER*  buffers,
        uint32_t                     buffer_count,
        const D3D12_TEXTURE_BARRIER* textures,
        uint32_t                     texture_count
    )
    {
        if (!cmd_list)
        {
            return;
        }

        const D3D12_COMMAND_LIST_TYPE cmd_type = cmd_list->GetType();
        thread_local std::vector<D3D12_RESOURCE_BARRIER> out_barriers;
        out_barriers.clear();

        if (global_count > 0 && globals && cmd_type != D3D12_COMMAND_LIST_TYPE_COPY)
        {
            push_uav(out_barriers, nullptr);
        }

        if ((buffer_count > 0 && buffers) || (texture_count > 0 && textures))
        {
            std::lock_guard<std::mutex> lock(g_states_mutex);

            if (buffer_count > 0 && buffers)
            {
                for (uint32_t i = 0; i < buffer_count; i++)
                {
                    ID3D12Resource* res = buffers[i].pResource;
                    if (!res)
                    {
                        continue;
                    }

                    auto it = g_states.find(res);
                    if (it == g_states.end())
                    {
                        // Unknown buffer: lazily register as DEFAULT/COMMON
                        LegacyResourceState& inserted = g_states[res];
                        inserted.is_buffer            = true;
                        inserted.allows_uav           = d3d12_state::AllowsUav(res);
                        inserted.uniform_state        = D3D12_RESOURCE_STATE_COMMON;
                        it = g_states.find(res);
                    }

                    LegacyResourceState& s = it->second;
                    if (s.heap_type == D3D12_HEAP_TYPE_UPLOAD || s.heap_type == D3D12_HEAP_TYPE_GPU_UPLOAD || s.heap_type == D3D12_HEAP_TYPE_READBACK)
                    {
                        continue;
                    }

                    const D3D12_RESOURCE_STATES dst = buffer_access_to_state(buffers[i].AccessAfter, s.is_accel_struct, s.allows_uav, cmd_type);
                    const D3D12_RESOURCE_STATES cur = s.uniform_state;

                    if (s.is_accel_struct && dst == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE && cur == dst)
                    {
                        if (cmd_type != D3D12_COMMAND_LIST_TYPE_COPY)
                        {
                            push_uav(out_barriers, res);
                        }
                        continue;
                    }

                    if (cur == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && dst == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    {
                        if (s.allows_uav && cmd_type != D3D12_COMMAND_LIST_TYPE_COPY)
                        {
                            push_uav(out_barriers, res);
                        }
                    }
                    else if (cur != dst)
                    {
                        push_transition(cmd_list, out_barriers, res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, cur, dst);
                        s.uniform_state = dst;
                    }
                }
            }

            if (texture_count > 0 && textures)
            {
                for (uint32_t i = 0; i < texture_count; i++)
                {
                    ID3D12Resource* res = textures[i].pResource;
                    if (!res)
                    {
                        continue;
                    }

                    auto it = g_states.find(res);
                    if (it == g_states.end())
                    {
                        LegacyResourceState& inserted = g_states[res];
                        inserted.is_buffer            = false;
                        inserted.is_depth             = d3d12_state::IsCrossQueue(res, &inserted.is_depth) ? inserted.is_depth : false;
                        inserted.allows_uav           = d3d12_state::AllowsUav(res);
                        inserted.subresource_count    = std::max(1u, d3d12_state::GetSubresourceCount(res));
                        inserted.uniform_state        = D3D12_RESOURCE_STATE_COMMON;
                        it = g_states.find(res);
                    }

                    LegacyResourceState& s = it->second;
                    const D3D12_RESOURCE_STATES dst = layout_to_state(textures[i].LayoutAfter, s.is_depth, s.allows_uav, cmd_type);

                    const UINT first = textures[i].Subresources.IndexOrFirstMipLevel;
                    const UINT num_mips = textures[i].Subresources.NumMipLevels;

                    if (num_mips == 0 && first == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
                    {
                        if (s.per_subresource.empty())
                        {
                            if (s.uniform_state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && dst == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                            {
                                if (s.allows_uav && cmd_type != D3D12_COMMAND_LIST_TYPE_COPY)
                                {
                                    push_uav(out_barriers, res);
                                }
                            }
                            else if (s.uniform_state != dst)
                            {
                                push_transition(cmd_list, out_barriers, res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, s.uniform_state, dst);
                                s.uniform_state = dst;
                                Profiler::m_rhi_layout_barriers++;
                            }
                        }
                        else
                        {
                            for (uint32_t sub = 0; sub < s.per_subresource.size(); sub++)
                            {
                                if (s.per_subresource[sub] == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && dst == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                                {
                                    if (s.allows_uav && cmd_type != D3D12_COMMAND_LIST_TYPE_COPY)
                                    {
                                        push_uav(out_barriers, res);
                                    }
                                }
                                else if (s.per_subresource[sub] != dst)
                                {
                                    push_transition(cmd_list, out_barriers, res, sub, s.per_subresource[sub], dst);
                                    Profiler::m_rhi_layout_barriers++;
                                }
                            }
                            s.per_subresource.clear();
                            s.uniform_state = dst;
                        }
                    }
                    else
                    {
                        // Single linear subresource index (make_subresource_range passes NumMipLevels == 0)
                        auto transition_one = [&](uint32_t sub)
                        {
                            if (s.per_subresource.empty())
                            {
                                if (s.uniform_state == dst)
                                {
                                    if (s.allows_uav && dst == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && cmd_type != D3D12_COMMAND_LIST_TYPE_COPY)
                                    {
                                        push_uav(out_barriers, res);
                                    }
                                    return;
                                }
                                if (s.subresource_count <= 1 && sub == 0)
                                {
                                    push_transition(cmd_list, out_barriers, res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, s.uniform_state, dst);
                                    s.uniform_state = dst;
                                    Profiler::m_rhi_layout_barriers++;
                                    return;
                                }
                                s.per_subresource.assign(std::max<uint32_t>(s.subresource_count, sub + 1), s.uniform_state);
                            }

                            if (sub >= s.per_subresource.size())
                            {
                                s.per_subresource.resize(sub + 1, s.uniform_state);
                            }

                            if (s.per_subresource[sub] == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && dst == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                            {
                                if (s.allows_uav && cmd_type != D3D12_COMMAND_LIST_TYPE_COPY)
                                {
                                    push_uav(out_barriers, res);
                                }
                            }
                            else if (s.per_subresource[sub] != dst)
                            {
                                push_transition(cmd_list, out_barriers, res, sub, s.per_subresource[sub], dst);
                                s.per_subresource[sub] = dst;
                                Profiler::m_rhi_layout_barriers++;
                            }
                        };

                        if (num_mips == 0)
                        {
                            transition_one(first);
                        }
                        else
                        {
                            const uint32_t mip_end = std::min<uint32_t>(s.subresource_count, first + num_mips);
                            for (uint32_t sub = first; sub < mip_end; sub++)
                            {
                                transition_one(sub);
                            }
                        }
                    }
                }
            }
        }

        if (!out_barriers.empty())
        {
            cmd_list->ResourceBarrier(static_cast<UINT>(out_barriers.size()), out_barriers.data());
            Profiler::m_rhi_pipeline_barriers++;
        }
    }
}
