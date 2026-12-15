/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

#pragma once

#include <d3d12.h>
#include <cstdint>

namespace spartan::d3d12_legacy_barriers
{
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
    );

    void RegisterResource(
        ID3D12Resource*       resource,
        D3D12_RESOURCE_STATES initial_state,
        D3D12_HEAP_TYPE       heap_type,
        bool                  is_buffer,
        bool                  is_depth,
        bool                  is_accel_struct,
        uint32_t              subresource_count,
        bool                  allows_uav = false
    );

    void SetTrackedState(ID3D12Resource* resource, D3D12_RESOURCE_STATES state);
    void RemoveResource(ID3D12Resource* resource);

    void SubmitLegacy(
        ID3D12GraphicsCommandList*   cmd_list,
        const D3D12_GLOBAL_BARRIER*  globals,
        uint32_t                     global_count,
        const D3D12_BUFFER_BARRIER*  buffers,
        uint32_t                     buffer_count,
        const D3D12_TEXTURE_BARRIER* textures,
        uint32_t                     texture_count
    );
}
