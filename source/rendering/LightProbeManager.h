/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

#pragma once

//= INCLUDES =====================
#include <cstdint>
#include <string>
#include <vector>
#include "Renderer_Buffers.h"
//================================

namespace spartan
{
    class RHI_Buffer;

    // Dual-tier baked GI manager: owns the GPU L2 SH9 3D probe grid + binary cache (.spartan_bake)
    // and applies loaded 4B/vertex AO + BentNormal records into GeometryBuffer.
    class LightProbeManager
    {
    public:
        struct BakedVertexRange
        {
            uint64_t              entity_id     = 0;
            uint32_t              vertex_offset = 0;
            std::vector<uint32_t> packed_data;
        };

        static void Initialize();
        static void Shutdown();

        static void SetProbeData(const Sb_LightProbeGrid& grid, std::vector<Sb_LightProbe>&& probes);
        static void Clear();

        static bool                   HasValidProbes();
        static RHI_Buffer*            GetProbeBuffer();
        static RHI_Buffer*            GetGridBuffer();
        static const Sb_LightProbeGrid& GetGridInfo();
        static uint32_t               GetProbeCount();
        static const std::string&     GetLastFilePath();

        static bool SaveBakeFile(const std::string& file_path, const std::vector<BakedVertexRange>& vertex_ranges);
        static bool LoadBakeFile(const std::string& file_path, std::vector<BakedVertexRange>* out_ranges = nullptr);
    };
}
