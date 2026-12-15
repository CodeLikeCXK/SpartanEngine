/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

//= INCLUDES =========
#define INDIRECT_DRAW
#define CACHE_MESH_TREE_WIND_CURRENT_ONLY
#define CACHE_MESH_TREE_WIND_PER_THREAD
#define CACHE_MESH_TREE_WIND
#include "common.hlsl"
//====================

// non-mesh-shader visibility pass: draws surviving triangles from visible_triangles via DrawIndirect (VS+PS),
// encoding VIS_FLAG_MESHLET | (mi_idx << VIS_TRI_BITS) | tri_id into the R32_Uint visibility_buffer.

struct vis_indirect_opaque_vertex
{
    precise float4       position : SV_POSITION;
    nointerpolation uint vis_id   : VIS_ID;
};

struct vis_indirect_alpha_vertex
{
    precise float4       position       : SV_POSITION;
    float4               uv_misc        : TEXCOORD;
    nointerpolation uint material_index : TEXCOORD1;
    nointerpolation uint vis_id         : VIS_ID;
};

gbuffer_vertex eval_visible_triangle_vertex(uint vertex_id, out uint vis_id_out, out MeshletInstance mi_out)
{
    uint local_triangle = vertex_id / 3u;
    uint corner         = vertex_id - local_triangle * 3u;
    uint region_base    = pass_uint(pass_visible_triangles::region_base);
    if (pass_bool(pass_visible_triangles::late))
    {
        region_base += cull_phase[region_base == 0u ? CULL_PHASE_TRIANGLE_BASE_OPAQUE : CULL_PHASE_TRIANGLE_BASE_ALPHA];
    }

    uint packed  = visible_triangles[region_base + local_triangle];
    uint mi_idx  = VISIBLE_TRI_MI(packed);
    uint tri_idx = VISIBLE_TRI_IDX(packed);

    mi_out = meshlet_instances[mi_idx];
    _draw  = indirect_draw_data[meshlet_instance_draw_index(mi_out)];
    cache_mesh_instance(_draw, mi_out.instance_index, meshlet_instance_wind_slot(mi_out, _draw.instance_offset));

    MeshletBounds mb      = meshlet_bounds[mi_out.meshlet_index];
    uint global_index_pos = _draw.geometry_first_index + meshlet_decode_first_index(mb) + tri_idx * 3u + corner;
    uint global_vertex_id = geometry_indices[global_index_pos] + _draw.geometry_vertex_offset;

    Vertex_PosUvNorTan input = pull_vertex_cached(global_vertex_id);

    float3 position_world             = 0.0f;
    float3 position_world_previous    = 0.0f;
    float3 position_relative          = 0.0f;
    float3 position_relative_previous = 0.0f;
    gbuffer_vertex vertex             = transform_to_world_space(input, mi_out.instance_index, _draw.transform, position_world, position_world_previous, position_relative, position_relative_previous);
    vertex.material_index             = _draw.material_index;

    vis_id_out = VIS_FLAG_MESHLET | ((mi_idx & VIS_MESHLET_MASK) << VIS_TRI_BITS) | (tri_idx & VIS_TRI_MASK);
    return transform_to_clip_space(vertex, position_relative, position_relative_previous, 0u);
}

#ifdef VISIBILITY_INDIRECT_OPAQUE

vis_indirect_opaque_vertex main_vs(uint vertex_id : SV_VertexID)
{
    uint vis_id = 0u;
    MeshletInstance mi;
    gbuffer_vertex clipped = eval_visible_triangle_vertex(vertex_id, vis_id, mi);

    vis_indirect_opaque_vertex out_v;
    out_v.position = clipped.position;
    out_v.vis_id   = vis_id;
    return out_v;
}

[earlydepthstencil]
uint main_ps(vis_indirect_opaque_vertex input) : SV_Target0
{
    return input.vis_id;
}

#elif defined(VISIBILITY_INDIRECT_ALPHA)

vis_indirect_alpha_vertex main_vs(uint vertex_id : SV_VertexID)
{
    uint vis_id = 0u;
    MeshletInstance mi;
    gbuffer_vertex clipped = eval_visible_triangle_vertex(vertex_id, vis_id, mi);

    float lod_fade = 2.0f;
    if ((_draw.flags & draw_flag_impostor) == 0u && _draw.impostor_uv_scale.x > 0.0f)
    {
        float f  = compute_tree_impostor_fade(_draw.impostor_center, _draw.impostor_radius, _draw.impostor_uv_scale.x, mesh_transform);
        lod_fade = (f > 0.0f && f < 1.0f) ? f : 2.0f;
    }

    vis_indirect_alpha_vertex out_v;
    out_v.position       = clipped.position;
    out_v.uv_misc        = clipped.uv_misc;
    out_v.uv_misc.w      = lod_fade;
    if ((_draw.flags & draw_flag_impostor) != 0u)
    {
        out_v.uv_misc.z = -1.0f - (float)meshlet_instance_draw_index(mi);
    }
    out_v.material_index = clipped.material_index;
    out_v.vis_id         = vis_id;
    return out_v;
}

uint main_ps(vis_indirect_alpha_vertex input) : SV_Target0
{
    pass_load_draw_data_from_vertex(input.material_index);

    MaterialParameters material = GetMaterial();
    const bool is_impostor      = input.uv_misc.z < -0.5f;
    if (!material.is_alpha_tested() && !is_impostor)
    {
        return input.vis_id;
    }

    if (input.uv_misc.w < 1.5f)
    {
        float d = noise_blue(input.position.xy, false);
        if (is_impostor ? (d < input.uv_misc.w) : (d >= input.uv_misc.w))
            discard;
    }

    const float alpha_threshold = material.is_hair()
        ? get_hair_alpha_threshold(input.position.xy, material.alpha_cutoff, is_taa_enabled())
        : ((linearize_depth(input.position.z) >= 4000.0f) ? 0.0f : saturate(material.alpha_cutoff));

    if (is_impostor)
    {
        _draw = indirect_draw_data[(uint)round(-input.uv_misc.z) - 1u];
        if (!impostor_alpha_test(input.uv_misc.xy, GET_TEXTURE(material_texture_index_albedo), alpha_threshold))
            discard;
        return input.vis_id;
    }

    float a = GET_TEXTURE(material_texture_index_albedo).Sample(samplers[sampler_bilinear_wrap], input.uv_misc.xy).a;
    if (a <= alpha_threshold)
        discard;

    return input.vis_id;
}

#endif
