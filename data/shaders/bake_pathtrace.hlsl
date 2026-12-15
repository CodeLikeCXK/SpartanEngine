/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

// Pure SM 6.2 Compute BVH2 GPU Pathtracer (Zero DXR / RayQuery dependency).
// Standalone pipeline: use_standard_resources = false, custom cbuffer at b0, SRVs at t0..t4, UAVs at u10..u11.

static const float BAKE_PI     = 3.14159265f;
static const float BAKE_TWO_PI = 6.28318530f;
static const float BAKE_INV_PI = 0.31830988f;

struct BakeBvhNode
{
    float3 aabb_min;
    uint   left_or_first; // internal: left child (right = left + 1); leaf: first triangle index
    float3 aabb_max;
    uint   tri_count;     // 0 = internal node, >0 = leaf triangle count
};

struct BakeTriangle
{
    float4 v0;
    float4 e1;           // v1 - v0
    float4 e2;           // v2 - v0
    float4 normal_pad;   // xyz = geometric normal
    float4 albedo_pad;   // rgb = linear albedo
    float4 emissive_pad; // rgb = linear emissive radiance
};

struct BakeLight
{
    float4 pos_or_dir;         // xyz = dir toward directional light OR world position; w = type (0 dir, 1 point, 2 spot)
    float4 color_intensity;    // rgb = linear color * radiometric intensity; w = range
    float4 spot_dir_cos_outer; // xyz = forward light direction (for spot); w = cos(outer)
    float4 extra;              // x = cos(inner)
};

struct BakeVertexInput
{
    float3 pos;
    uint   global_vertex_index;
    float3 normal;
    uint   pad;
};

cbuffer CbBake : register(b0)
{
    uint   cb_item_offset;
    uint   cb_item_count;
    uint   cb_sample_offset;
    uint   cb_batch_spp;
    uint   cb_total_spp;
    uint   cb_max_bounces;
    uint   cb_light_count;
    uint   cb_bvh_node_count;
    float  cb_ray_max_dist;
    float  cb_ray_bias;
    float  cb_sky_intensity;
    uint   cb_seed_salt;
    float4 cb_sky_zenith;
    float4 cb_sky_horizon;
    float4 cb_sky_ground;
};

StructuredBuffer<BakeBvhNode>     bake_bvh_nodes       : register(t0);
StructuredBuffer<BakeTriangle>    bake_triangles       : register(t1);
StructuredBuffer<BakeLight>       bake_lights          : register(t2);
StructuredBuffer<BakeVertexInput> bake_vertices        : register(t3);
StructuredBuffer<float4>          bake_probe_positions : register(t4);

RWStructuredBuffer<float4>        bake_vertex_accum    : register(u10);
RWStructuredBuffer<float4>        bake_probe_sh_accum  : register(u11);

uint pcg_hash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float rand_float(inout uint rng)
{
    rng = pcg_hash(rng);
    return float(rng & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

void build_onb(float3 n, out float3 t, out float3 b)
{
    float3 up = abs(n.y) < 0.999f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 sample_cosine_hemisphere(float2 u, float3 n)
{
    float r   = sqrt(saturate(u.x));
    float phi = BAKE_TWO_PI * u.y;
    float x   = r * cos(phi);
    float y   = r * sin(phi);
    float z   = sqrt(max(0.0f, 1.0f - u.x));

    float3 t, b;
    build_onb(n, t, b);
    return normalize(t * x + b * y + n * z);
}

float3 sample_uniform_sphere(float2 u)
{
    float z   = 1.0f - 2.0f * saturate(u.x);
    float r   = sqrt(max(0.0f, 1.0f - z * z));
    float phi = BAKE_TWO_PI * u.y;
    return float3(r * cos(phi), z, r * sin(phi));
}

void bake_sh_eval_basis_l2(float3 dir, out float b[9])
{
    float x = dir.x;
    float y = dir.y;
    float z = dir.z;

    b[0] = 0.28209479177387814f;
    b[1] = -0.4886025119029199f * y;
    b[2] =  0.4886025119029199f * z;
    b[3] = -0.4886025119029199f * x;
    b[4] =  1.0925484305920792f * x * y;
    b[5] = -1.0925484305920792f * y * z;
    b[6] =  0.31539156525252005f * (3.0f * z * z - 1.0f);
    b[7] = -1.0925484305920792f * x * z;
    b[8] =  0.5462742152960396f * (x * x - y * y);
}

float3 eval_sky(float3 dir)
{
    float y = dir.y;
    float3 col = (y >= 0.0f)
        ? lerp(cb_sky_horizon.rgb, cb_sky_zenith.rgb, pow(saturate(y), 0.55f))
        : lerp(cb_sky_horizon.rgb, cb_sky_ground.rgb, pow(saturate(-y), 0.75f));
    return col * cb_sky_intensity;
}

float3 safe_inv_dir(float3 d)
{
    return float3(
        abs(d.x) > 1e-8f ? (1.0f / d.x) : (d.x >= 0.0f ? 1e8f : -1e8f),
        abs(d.y) > 1e-8f ? (1.0f / d.y) : (d.y >= 0.0f ? 1e8f : -1e8f),
        abs(d.z) > 1e-8f ? (1.0f / d.z) : (d.z >= 0.0f ? 1e8f : -1e8f)
    );
}

bool intersect_aabb(float3 orig, float3 inv_dir, float3 bmin, float3 bmax, float t_max, out float t_near)
{
    float3 t0   = (bmin - orig) * inv_dir;
    float3 t1   = (bmax - orig) * inv_dir;
    float3 tmin = min(t0, t1);
    float3 tmax = max(t0, t1);
    float  tn   = max(max(tmin.x, tmin.y), max(tmin.z, 0.0f));
    float  tf   = min(min(tmax.x, tmax.y), min(tmax.z, t_max));
    t_near      = tn;
    return tf >= tn;
}

bool intersect_triangle(float3 orig, float3 dir, BakeTriangle tri, float t_max, out float t_hit)
{
    t_hit = t_max;
    float3 pvec = cross(dir, tri.e2.xyz);
    float  det  = dot(tri.e1.xyz, pvec);
    if (abs(det) < 1e-8f)
    {
        return false;
    }

    float  inv_det = 1.0f / det;
    float3 tvec    = orig - tri.v0.xyz;
    float  u       = dot(tvec, pvec) * inv_det;
    if (u < 0.0f || u > 1.0f)
    {
        return false;
    }

    float3 qvec = cross(tvec, tri.e1.xyz);
    float  v    = dot(dir, qvec) * inv_det;
    if (v < 0.0f || (u + v) > 1.0f)
    {
        return false;
    }

    float t = dot(tri.e2.xyz, qvec) * inv_det;
    if (t <= 1e-4f || t >= t_max)
    {
        return false;
    }

    t_hit = t;
    return true;
}

bool trace_any_hit(float3 orig, float3 dir, float t_max)
{
    if (cb_bvh_node_count == 0u)
    {
        return false;
    }

    float3 inv_dir = safe_inv_dir(dir);
    float root_near;
    BakeBvhNode root = bake_bvh_nodes[0];
    if (!intersect_aabb(orig, inv_dir, root.aabb_min, root.aabb_max, t_max, root_near))
    {
        return false;
    }

    uint stack[32];
    int  sp = 0;
    stack[sp++] = 0u;

    [loop]
    while (sp > 0)
    {
        uint node_idx    = stack[--sp];
        BakeBvhNode node = bake_bvh_nodes[node_idx];

        if (node.tri_count > 0u)
        {
            [loop]
            for (uint i = 0u; i < node.tri_count; ++i)
            {
                float t_hit;
                if (intersect_triangle(orig, dir, bake_triangles[node.left_or_first + i], t_max, t_hit))
                {
                    return true;
                }
            }
        }
        else
        {
            uint left_idx  = node.left_or_first;
            uint right_idx = left_idx + 1u;

            float near_l, near_r;
            bool hit_l = intersect_aabb(orig, inv_dir, bake_bvh_nodes[left_idx].aabb_min,  bake_bvh_nodes[left_idx].aabb_max,  t_max, near_l);
            bool hit_r = intersect_aabb(orig, inv_dir, bake_bvh_nodes[right_idx].aabb_min, bake_bvh_nodes[right_idx].aabb_max, t_max, near_r);

            if (hit_l && sp < 31) stack[sp++] = left_idx;
            if (hit_r && sp < 31) stack[sp++] = right_idx;
        }
    }

    return false;
}

bool trace_closest_hit(float3 orig, float3 dir, float t_max, out float out_t, out uint out_tri_idx)
{
    out_t       = t_max;
    out_tri_idx = 0xFFFFFFFFu;
    if (cb_bvh_node_count == 0u)
    {
        return false;
    }

    float3 inv_dir = safe_inv_dir(dir);
    float root_near;
    BakeBvhNode root = bake_bvh_nodes[0];
    if (!intersect_aabb(orig, inv_dir, root.aabb_min, root.aabb_max, out_t, root_near))
    {
        return false;
    }

    uint stack[32];
    int  sp = 0;
    stack[sp++] = 0u;

    [loop]
    while (sp > 0)
    {
        uint node_idx    = stack[--sp];
        BakeBvhNode node = bake_bvh_nodes[node_idx];

        if (node.tri_count > 0u)
        {
            [loop]
            for (uint i = 0u; i < node.tri_count; ++i)
            {
                uint  tri_idx = node.left_or_first + i;
                float t_hit;
                if (intersect_triangle(orig, dir, bake_triangles[tri_idx], out_t, t_hit))
                {
                    out_t       = t_hit;
                    out_tri_idx = tri_idx;
                }
            }
        }
        else
        {
            uint left_idx  = node.left_or_first;
            uint right_idx = left_idx + 1u;

            float near_l, near_r;
            bool hit_l = intersect_aabb(orig, inv_dir, bake_bvh_nodes[left_idx].aabb_min,  bake_bvh_nodes[left_idx].aabb_max,  out_t, near_l);
            bool hit_r = intersect_aabb(orig, inv_dir, bake_bvh_nodes[right_idx].aabb_min, bake_bvh_nodes[right_idx].aabb_max, out_t, near_r);

            if (hit_l && hit_r)
            {
                uint first_c  = (near_l <= near_r) ? left_idx : right_idx;
                uint second_c = (near_l <= near_r) ? right_idx : left_idx;
                if (sp < 31) stack[sp++] = second_c;
                if (sp < 31) stack[sp++] = first_c;
            }
            else if (hit_l && sp < 31)
            {
                stack[sp++] = left_idx;
            }
            else if (hit_r && sp < 31)
            {
                stack[sp++] = right_idx;
            }
        }
    }

    return out_tri_idx != 0xFFFFFFFFu;
}

float3 eval_direct_lights(float3 hit_pos, float3 hit_n, float3 albedo)
{
    float3 direct = 0.0f;
    [loop]
    for (uint li = 0u; li < cb_light_count; ++li)
    {
        BakeLight L = bake_lights[li];
        uint ltype = (uint)(L.pos_or_dir.w + 0.5f);

        float3 ldir = float3(0.0f, 1.0f, 0.0f);
        float  max_d = cb_ray_max_dist;
        float  attenuation = 1.0f;

        if (ltype == 0u) // directional: pos_or_dir.xyz points toward light
        {
            ldir = normalize(L.pos_or_dir.xyz);
        }
        else // point or spot
        {
            float3 to_light = L.pos_or_dir.xyz - hit_pos;
            float  dist_sq  = dot(to_light, to_light);
            float  dist     = sqrt(max(dist_sq, 1e-8f));
            float  range    = max(L.color_intensity.w, 1e-3f);
            if (dist >= range)
            {
                continue;
            }
            ldir  = to_light / dist;
            max_d = dist - cb_ray_bias * 2.0f;
            float falloff = saturate(1.0f - pow(dist / range, 4.0f));
            attenuation = (falloff * falloff) / max(dist_sq + 0.25f, 0.25f);

            if (ltype == 2u) // spot
            {
                float cos_theta = dot(-ldir, normalize(L.spot_dir_cos_outer.xyz));
                float cos_outer = L.spot_dir_cos_outer.w;
                float cos_inner = max(L.extra.x, cos_outer + 1e-4f);
                attenuation *= saturate((cos_theta - cos_outer) / (cos_inner - cos_outer));
            }
        }

        float ndotl = dot(hit_n, ldir);
        if (ndotl <= 1e-4f || attenuation <= 1e-5f)
        {
            continue;
        }

        if (!trace_any_hit(hit_pos + hit_n * cb_ray_bias, ldir, max_d))
        {
            direct += (albedo * BAKE_INV_PI) * L.color_intensity.rgb * (ndotl * attenuation);
        }
    }
    return direct;
}

#ifdef BAKE_VERTEX_AO
[numthreads(64, 1, 1)]
void main_cs(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= cb_item_count)
    {
        return;
    }

    uint v_idx        = cb_item_offset + tid.x;
    BakeVertexInput v = bake_vertices[v_idx];
    float n_len       = length(v.normal);
    float3 n          = (n_len > 1e-5f) ? (v.normal / n_len) : float3(0.0f, 1.0f, 0.0f);
    float3 origin     = v.pos + n * cb_ray_bias;

    float4 acc = (cb_sample_offset == 0u) ? float4(0.0f, 0.0f, 0.0f, 0.0f) : bake_vertex_accum[v_idx];

    uint sample_end = min(cb_sample_offset + cb_batch_spp, cb_total_spp);
    [loop]
    for (uint s = cb_sample_offset; s < sample_end; ++s)
    {
        uint rng = pcg_hash(v_idx * 1973u ^ s * 9277u ^ cb_seed_salt);
        float2 u = float2(rand_float(rng), rand_float(rng));
        float3 dir = sample_cosine_hemisphere(u, n);

        if (!trace_any_hit(origin, dir, cb_ray_max_dist))
        {
            acc.xyz += dir;
            acc.w   += 1.0f;
        }
    }

    bake_vertex_accum[v_idx] = acc;
}
#endif

#ifdef BAKE_PROBE_SH
[numthreads(64, 1, 1)]
void main_cs(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= cb_item_count)
    {
        return;
    }

    uint p_idx       = cb_item_offset + tid.x;
    float3 probe_pos = bake_probe_positions[p_idx].xyz;

    float4 sh[9];
    uint sh_base = p_idx * 9u;
    [unroll]
    for (uint k = 0u; k < 9u; ++k)
    {
        sh[k] = (cb_sample_offset == 0u) ? float4(0.0f, 0.0f, 0.0f, 0.0f) : bake_probe_sh_accum[sh_base + k];
    }

    uint sample_end = min(cb_sample_offset + cb_batch_spp, cb_total_spp);
    [loop]
    for (uint s = cb_sample_offset; s < sample_end; ++s)
    {
        uint rng    = pcg_hash(p_idx * 7919u ^ s * 26699u ^ cb_seed_salt);
        float2 u0   = float2(rand_float(rng), rand_float(rng));
        float3 dir0 = sample_uniform_sphere(u0);

        float3 ray_o      = probe_pos;
        float3 ray_d      = dir0;
        float3 throughput = float3(1.0f, 1.0f, 1.0f);
        float3 radiance   = float3(0.0f, 0.0f, 0.0f);
        bool   first_valid = true;

        [loop]
        for (uint bounce = 0u; bounce < cb_max_bounces; ++bounce)
        {
            float t_hit;
            uint  tri_idx;
            if (!trace_closest_hit(ray_o, ray_d, cb_ray_max_dist, t_hit, tri_idx))
            {
                radiance += throughput * eval_sky(ray_d);
                break;
            }

            BakeTriangle tri = bake_triangles[tri_idx];
            float3 hit_n     = tri.normal_pad.xyz;
            bool   hit_back  = dot(hit_n, ray_d) > 0.0f;
            if (bounce == 0u && hit_back)
            {
                first_valid = false;
            }
            if (hit_back)
            {
                hit_n = -hit_n;
            }

            float3 hit_p = ray_o + ray_d * t_hit;
            radiance += throughput * tri.emissive_pad.rgb;
            radiance += throughput * eval_direct_lights(hit_p, hit_n, tri.albedo_pad.rgb);

            // Indirect diffuse bounce (cosine weighted cancels PI)
            float2 u_next = float2(rand_float(rng), rand_float(rng));
            ray_d       = sample_cosine_hemisphere(u_next, hit_n);
            ray_o       = hit_p + hit_n * cb_ray_bias;
            throughput *= tri.albedo_pad.rgb;
        }

        radiance = min(radiance, float3(20.0f, 20.0f, 20.0f));

        float basis[9];
        bake_sh_eval_basis_l2(dir0, basis);
        [unroll]
        for (uint k2 = 0u; k2 < 9u; ++k2)
        {
            sh[k2].rgb += radiance * basis[k2];
        }
        sh[0].w += first_valid ? 1.0f : 0.0f;
    }

    [unroll]
    for (uint k3 = 0u; k3 < 9u; ++k3)
    {
        bake_probe_sh_accum[sh_base + k3] = sh[k3];
    }
}
#endif
