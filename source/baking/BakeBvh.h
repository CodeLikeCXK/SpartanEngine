/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

#pragma once

//= INCLUDES ===========================
#include <cstdint>
#include <vector>
#include "../math/BoundingBox.h"
#include "../rendering/LightProbeManager.h"
//======================================

namespace spartan
{
    struct BakeBvhNode
    {
        float    aabb_min[3]   = {};
        uint32_t left_or_first = 0;
        float    aabb_max[3]   = {};
        uint32_t tri_count     = 0;
    };
    static_assert(sizeof(BakeBvhNode) == 32);

    struct BakeTriangle
    {
        float v0[4]           = {};
        float e1[4]           = {};
        float e2[4]           = {};
        float normal_pad[4]   = {};
        float albedo_pad[4]   = {};
        float emissive_pad[4] = {};
    };
    static_assert(sizeof(BakeTriangle) == 96);

    struct BakeLight
    {
        float pos_or_dir[4]         = {};
        float color_intensity[4]    = {};
        float spot_dir_cos_outer[4] = {};
        float extra[4]              = {};
    };
    static_assert(sizeof(BakeLight) == 64);

    struct BakeVertexInput
    {
        float    pos[3]              = {};
        uint32_t global_vertex_index = 0;
        float    normal[3]           = {};
        uint32_t pad                 = 0;
    };
    static_assert(sizeof(BakeVertexInput) == 32);

    struct CbBake
    {
        uint32_t item_offset     = 0;
        uint32_t item_count      = 0;
        uint32_t sample_offset   = 0;
        uint32_t batch_spp       = 16;
        uint32_t total_spp       = 64;
        uint32_t max_bounces     = 2;
        uint32_t light_count     = 0;
        uint32_t bvh_node_count  = 0;
        float    ray_max_dist    = 100.0f;
        float    ray_bias        = 0.01f;
        float    sky_intensity   = 1.0f;
        uint32_t seed_salt       = 1u;
        float    sky_zenith[4]   = { 0.24f, 0.45f, 0.85f, 1.0f };
        float    sky_horizon[4]  = { 0.65f, 0.72f, 0.80f, 1.0f };
        float    sky_ground[4]   = { 0.14f, 0.12f, 0.10f, 1.0f };
    };
    static_assert(sizeof(CbBake) == 96);

    struct BakeScene
    {
        struct VertexRangeMeta
        {
            uint64_t entity_id            = 0;
            uint32_t global_vertex_offset = 0;
            uint32_t bake_vertex_start    = 0;
            uint32_t vertex_count         = 0;
        };

        std::vector<BakeTriangle>    triangles;
        std::vector<BakeLight>       lights;
        std::vector<BakeVertexInput> vertices;
        std::vector<VertexRangeMeta> vertex_ranges;
        math::BoundingBox            bounds = math::BoundingBox::Zero;

        static bool ExtractFromWorld(BakeScene& out_scene, uint32_t max_vertices = 2000000u);
        static void BuildSelfTestScene(BakeScene& out_scene);
    };

    class BakeBvh
    {
    public:
        static bool Build(std::vector<BakeTriangle>& triangles, std::vector<BakeBvhNode>& out_nodes);
    };
}
