/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

#pragma once

//= INCLUDES =====
#include <cstdint>
#include <string>
//================

namespace spartan
{
    struct BakeSettings
    {
        uint32_t    ao_samples             = 64;
        float       ao_ray_length          = 8.0f;
        uint32_t    probe_samples          = 64;
        uint32_t    probe_bounces          = 2;
        float       probe_spacing          = 4.0f;
        uint32_t    max_probes             = 4096;
        uint32_t    batch_spp              = 16;    // TDR-safe chunk size per GPU submit on 8cx Gen 3
        uint32_t    max_items_per_dispatch = 16384; // TDR-safe item chunk size per GPU submit
        float       sky_intensity          = 1.0f;
        std::string output_path            = "cache/world.spartan_bake";
    };

    struct BakeResult
    {
        bool        success         = false;
        uint32_t    triangle_count  = 0;
        uint32_t    bvh_node_count  = 0;
        uint32_t    vertex_count    = 0;
        uint32_t    probe_count     = 0;
        float       elapsed_seconds = 0.0f;
        float       min_ao          = 1.0f;
        float       max_ao          = 0.0f;
        float       avg_ao          = 0.0f;
        float       max_probe_sh_l0 = 0.0f;
        std::string error_message;
    };

    struct BakeStatus
    {
        bool        active   = false;
        float       progress = 0.0f;
        std::string stage;
        BakeResult  last_result;
    };

    // SM 6.2 Compute BVH GPU Pathtracer orchestrator.
    // Supports blocking execution (--bake-lighting CLI) and per-frame TDR-safe incremental stepping (Editor UI).
    class LightBaker
    {
    public:
        static BakeResult BakeBlocking(const BakeSettings& settings, bool self_test = false);

        static void       RequestBake(const BakeSettings& settings);
        static void       CancelBake();
        static void       TickBakeStep();
        static BakeStatus GetStatus();
    };
}
