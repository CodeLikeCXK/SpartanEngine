/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

// = INCLUDES ========================
#include "brdf.hlsl"
#include "spherical_harmonics.hlsl"
#include "subsurface_scattering.hlsl"
//====================================

// last frame's opaque gbuffer normals, bound when the gi is last frame's async output
Texture2D<uint2>                 tex_normal_previous : register(t87);
StructuredBuffer<LightProbe>     light_probes        : register(t96);
StructuredBuffer<LightProbeGrid> light_probe_grid    : register(t97);

void sample_light_probe_grid(float3 world_pos, float3 normal, float3 bent_normal, float visibility, out float3 out_irradiance, out float out_weight)
{
    out_irradiance = 0.0f;
    out_weight     = 0.0f;

    LightProbeGrid grid = light_probe_grid[0];
    float spacing = grid.bounds_min_spacing.w;
    if (grid.probe_count == 0u || spacing <= 0.0f || grid.dim_x == 0u || grid.dim_y == 0u || grid.dim_z == 0u)
    {
        return;
    }

    float3 sample_pos = world_pos + normal * grid.intensity_bias_flags.z;
    float3 fcoord     = (sample_pos - grid.bounds_min_spacing.xyz) / spacing;
    float3 max_coord  = float3((float)(grid.dim_x - 1u), (float)(grid.dim_y - 1u), (float)(grid.dim_z - 1u));

    float3 fade_lo = saturate(fcoord + 1.0f);
    float3 fade_hi = saturate(max_coord - fcoord + 1.0f);
    float  bounds_fade = min(min(fade_lo.x, fade_hi.x), min(min(fade_lo.y, fade_hi.y), min(fade_lo.z, fade_hi.z)));
    if (bounds_fade <= 0.0f)
    {
        return;
    }

    float3 clamped = clamp(fcoord, 0.0f.xxx, max_coord);
    int3   base    = min(int3(floor(clamped)), int3((int)grid.dim_x - 1, (int)grid.dim_y - 1, (int)grid.dim_z - 1));
    float3 frac    = saturate(clamped - float3(base));

    float3 sh_accum[9];
    [unroll]
    for (uint i = 0; i < 9; ++i)
    {
        sh_accum[i] = 0.0f;
    }

    float total_weight = 0.0f;
    [unroll]
    for (uint corner = 0u; corner < 8u; ++corner)
    {
        int3 off = int3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
        int3 cid = min(base + off, int3((int)grid.dim_x - 1, (int)grid.dim_y - 1, (int)grid.dim_z - 1));
        uint idx = (uint)cid.x + (uint)cid.y * grid.dim_x + (uint)cid.z * (grid.dim_x * grid.dim_y);

        LightProbe p = light_probes[idx];
        float valid_w = p.sh_rgb2.w;
        if (valid_w <= 0.0f)
        {
            continue;
        }

        float wx = (off.x != 0) ? frac.x : (1.0f - frac.x);
        float wy = (off.y != 0) ? frac.y : (1.0f - frac.y);
        float wz = (off.z != 0) ? frac.z : (1.0f - frac.z);
        float w_tri = wx * wy * wz;

        float3 to_probe = p.pos_radius.xyz - world_pos;
        float  dist     = length(to_probe);
        float  w_normal = (dist > 1e-3f) ? (pow(saturate(dot(to_probe / dist, normal) * 0.5f + 0.5f), 2.0f) + 0.05f) : 1.0f;
        float  w        = w_tri * w_normal * valid_w;
        if (w <= 1e-6f)
        {
            continue;
        }

        sh_accum[0] += float3(p.sh_r0.x, p.sh_g0.x, p.sh_b0.x) * w;
        sh_accum[1] += float3(p.sh_r0.y, p.sh_g0.y, p.sh_b0.y) * w;
        sh_accum[2] += float3(p.sh_r0.z, p.sh_g0.z, p.sh_b0.z) * w;
        sh_accum[3] += float3(p.sh_r0.w, p.sh_g0.w, p.sh_b0.w) * w;
        sh_accum[4] += float3(p.sh_r1.x, p.sh_g1.x, p.sh_b1.x) * w;
        sh_accum[5] += float3(p.sh_r1.y, p.sh_g1.y, p.sh_b1.y) * w;
        sh_accum[6] += float3(p.sh_r1.z, p.sh_g1.z, p.sh_b1.z) * w;
        sh_accum[7] += float3(p.sh_r1.w, p.sh_g1.w, p.sh_b1.w) * w;
        sh_accum[8] += p.sh_rgb2.xyz * w;
        total_weight += w;
    }

    if (total_weight <= 1e-6f)
    {
        return;
    }

    float inv_w = 1.0f / total_weight;
    [unroll]
    for (uint j = 0; j < 9; ++j)
    {
        sh_accum[j] *= inv_w;
    }

    out_irradiance = sh_irradiance_l2(bent_normal, sh_accum, visibility);
    out_weight     = bounds_fade;
}

// approx of multi-bounce (inter-reflection) for ao
float3 gtao_multi_bounce(float visibility, float3 albedo)
{
    // Jimenez et al. 2016 approximation
    float3 a = 2.0404f * albedo - 0.3324f;
    float3 b = -4.7951f * albedo + 0.6417f;
    float3 c = 2.7552f * albedo + 0.6903f;
    
    return max(visibility, ((visibility * a + b) * visibility + c) * visibility);
}

float3 fresnel_schlick_roughness(float cos_theta, float3 F0, float roughness)
{
    // roughness modified fresnel
    return F0 + (max(1.0f - roughness.xxx, F0) - F0) * pow(saturate(1.0f - cos_theta), 5.0f);
}

[numthreads(THREAD_GROUP_COUNT_X, THREAD_GROUP_COUNT_Y, 1)]
void main_cs(uint3 thread_id : SV_DispatchThreadID)
{
    // surface setup
    float2 resolution_out;
    tex_uav.GetDimensions(resolution_out.x, resolution_out.y);
    Surface surface;
    surface.Build(thread_id.xy, resolution_out, true, false);

    // sky check
    if (surface.is_sky())
        return;

    // the opaque pass lit everything else before the refraction background was copied
    if (pass_is_transparent() && !surface.is_transparent())
        return;

    // view and energy calculations
    const float3 view_dir = normalize(-surface.camera_to_pixel);
    const float n_dot_v   = saturate(dot(surface.normal, view_dir));
    
    // split-sum approximation: use F0 (not full fresnel) as the LUT already encodes fresnel response
    const float2 envBRDF = surface.is_water() ? reflection_env_brdf(surface.roughness, n_dot_v) : tex2.SampleLevel(samplers[sampler_bilinear_clamp], float2(n_dot_v, surface.roughness), 0.0f).xy;
    float3 specular_energy = (surface.F0 * envBRDF.x + envBRDF.y) * compute_multiscatter_energy_split_sum(surface.F0, envBRDF);
    
    if (surface.is_water()) specular_energy = saturate(specular_energy);

    // diffuse energy uses roughness-modified fresnel for proper energy conservation
    const float3 F              = fresnel_schlick_roughness(n_dot_v, surface.F0, surface.roughness);
    const float3 diffuse_energy = compute_diffuse_energy(F, surface.metallic);

    // specular reflection setup
    float3 dominant_specular_direction = get_dominant_specular_direction(surface.normal, view_dir, surface.roughness);
    float mip_count_environment        = pass_float(pass_light_image_based::environment_mip_count);
    float mip_level                    = surface.roughness * surface.roughness * (mip_count_environment - 1.0f);
    
    // water has analytic normals and an unoccluded sky view, the ao and bent normal terms run on placeholder data and wrongly crush its reflection, so the open ocean keeps only the horizon fade
    float specular_occlusion = 1.0f;
    if (!surface.is_water())
    {
        specular_occlusion = specular_occlusion_bent(surface.bent_normal, surface.occlusion, dominant_specular_direction, n_dot_v, surface.roughness, surface.roughness_alpha);
    }

    // horizon fade, lagarde 2014, stops sampling the panorama below the surface plane
    float horizon       = saturate(1.0f + dot(dominant_specular_direction, surface.normal));
    specular_occlusion *= horizon * horizon;

    // environment sampling, specular stays on the prefiltered skysphere
    float3 specular_skysphere = tex3.SampleLevel(
        samplers[sampler_trilinear_clamp],
        direction_sphere_uv(dominant_specular_direction),
        mip_level
    ).rgb;

    // diffuse directional gtao on sh, the sky is integrated over the visibility cone around the
    // bent normal, multi-bounce is applied as a relative boost so occlusion is not squared on top of the cone
    float3 sky_sh[9];
    sh_load_l2(tex5, sky_sh);
    const float ibl_visibility_floor = 0.1f;
    float  raw_visibility = surface.is_grass_blade()
        ? grass_canopy_visibility(surface.occlusion)
        : (surface.is_foliage() ? foliage_canopy_visibility(surface.occlusion, surface.subsurface_scattering) : surface.occlusion);
    float  ibl_visibility = max(raw_visibility, ibl_visibility_floor);
    float3 diffuse_skysphere = sh_irradiance_l2(
        surface.bent_normal,
        sky_sh,
        ibl_visibility
    );
    // Thin leaves receive luminous sky transmission through their reverse side, weighted by crown cavity visibility
    float3 transmitted_sky = 0.0f;
    if (surface.is_foliage() && !surface.is_transparent())
    {
        float transmit_vis = lerp(ibl_visibility, 1.0f, 0.22f);
        transmitted_sky = sh_irradiance_l2(-surface.normal, sky_sh, transmit_vis) *
                          saturate(surface.subsurface_scattering) * 0.48f *
                          foliage_transmission_tint(surface.albedo.rgb);
    }
    float3 multi_bounce = gtao_multi_bounce(ibl_visibility, surface.albedo.rgb);
    float3 bounce_boost = multi_bounce / ibl_visibility;

    // screen-probe ray traced gi replaces diffuse sky-sh ambient on opaque surfaces with true multi-bounce indirect lighting
    const bool use_rt_gi = is_ray_traced_gi_enabled() && pass_is_opaque() && pass_bool(pass_light_image_based::rt_gi_ready);
    float3 indirect_diffuse_irradiance = diffuse_skysphere * INV_PI * bounce_boost;
    if (use_rt_gi)
    {
        float3 rt_gi_irradiance = tex6.Load(int3(thread_id.xy, 0)).rgb;
        uint   rt_gi_debug      = pass_uint(pass_light_image_based::rt_gi_debug);
        if (rt_gi_debug > 0u)
        {
            tex_uav[thread_id.xy] = validate_output(float4(rt_gi_irradiance, 0.0f));
            return;
        }
        indirect_diffuse_irradiance = rt_gi_irradiance;
        if (surface.is_foliage() && !surface.is_transparent())
        {
            transmitted_sky = rt_gi_irradiance * PI * saturate(surface.subsurface_scattering) * 0.48f * foliage_transmission_tint(surface.albedo.rgb);
        }
    }
    else if (pass_bool(pass_light_image_based::baked_gi_enabled) && pass_is_opaque())
    {
        float3 baked_irradiance;
        float  baked_weight;
        sample_light_probe_grid(surface.position, surface.normal, surface.bent_normal, ibl_visibility, baked_irradiance, baked_weight);
        if (baked_weight > 0.0f)
        {
            float3 probe_diffuse = baked_irradiance * INV_PI * bounce_boost * pass_float(pass_light_image_based::baked_gi_intensity);
            indirect_diffuse_irradiance = lerp(indirect_diffuse_irradiance, probe_diffuse, baked_weight);
        }
    }

    // SH convolution returns irradiance, so the Lambert BRDF still needs 1/pi.
    float3 diffuse_ibl          = indirect_diffuse_irradiance * diffuse_energy * surface.albedo.rgb;
    float3 diffuse_ibl_transmit = transmitted_sky * INV_PI * diffuse_energy * surface.albedo.rgb;
    float3 specular_ibl = specular_skysphere * specular_energy * specular_occlusion;
    if (surface.is_foliage())
    {
        // Subtle sky cuticle sheen on exposed outer leaves while keeping interior crown cavities deep velvety green
        specular_ibl *= 0.42f * lerp(0.16f, 1.0f, ibl_visibility);
    }
    else if (surface.is_hair())
    {
        specular_ibl *= hair_environment_weight(surface.normal, view_dir, surface.hair_tangent_packed, surface.occlusion) * ibl_visibility;
        diffuse_ibl  *= lerp(0.24f, 0.52f, ibl_visibility);
    }
    else if (!surface.is_transparent() && surface.clearcoat >= 0.95f && surface.clearcoat_roughness <= 0.03f && surface.subsurface_scattering > 0.20f)
    {
        // Living eye: natural upper-eyelid & orbital-socket ambient shadow over the eyeball
        float eye_lid_shadow = lerp(1.0f, 0.38f, smoothstep(0.04f, 0.52f, surface.normal.y));
        diffuse_ibl         *= eye_lid_shadow;
        specular_ibl        *= 0.72f;
    }
    else if (!surface.is_transparent() && surface.has_subsurface_profile() && surface.clearcoat <= 0.05f)
    {
        // Multi-bounce colored hemoglobin occlusion lifts dead coal-black inner ears & nostrils into warm living skin cavities,
        // paired with a soft grazing vellus peach-fuzz IBL rim
        float  occ_safe     = max(surface.occlusion, 0.06f);
        float3 skin_occ_rgb = pow(occ_safe, float3(0.56f, 0.85f, 1.06f)) / occ_safe;
        diffuse_ibl        *= min(skin_occ_rgb, float3(2.8f, 1.45f, 1.05f));
        float  vellus_rim   = pow(1.0f - saturate(n_dot_v), 3.8f) * 0.045f * ibl_visibility;
        specular_ibl       += diffuse_skysphere * INV_PI * float3(1.0f, 0.91f, 0.83f) * vellus_rim;
    }

    // transparents have no diffuse lobe, transmission is composited in reflections_apply, a sky
    // lambert layer on top reads as an opaque milky sheet, the specular sky reflection stays
    if (surface.is_water() || surface.is_glass())
    {
        diffuse_ibl = 0.0f;
    }

    diffuse_ibl += diffuse_ibl_transmit;

    // metallic flakes mirror the surroundings through a lobe far wider than the traced reflection, the
    // sky irradiance stands in for it, half of what they reflect is trapped by the coat's total internal reflection
    if (surface.flake_weight > 0.0f && !surface.is_transparent())
    {
        float flake_exit = 0.5f * coat_transmission(surface.clearcoat, n_dot_v, n_dot_v);
        diffuse_ibl     *= 1.0f - surface.flake_weight * 0.6f;
        diffuse_ibl     += indirect_diffuse_irradiance * surface.flake_color * surface.flake_weight * flake_exit;
    }

    // Traced reflections own specular at every roughness. The sky probe has no
    // scene visibility, so blending it back in makes sheltered rough surfaces glow.
    if (is_ray_traced_reflections_enabled())
    {
        specular_ibl = 0.0f;
    }

    // transparents take full ibl, fresnel inside the split sum already governs the reflection split
    float3 ibl  = diffuse_ibl + specular_ibl;
    ibl        *= surface.is_glass() ? 1.0f : surface.alpha;

    // output
    tex_uav[thread_id.xy] += validate_output(float4(ibl, 0.0f));
}
