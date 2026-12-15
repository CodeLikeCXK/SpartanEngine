/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

//= INCLUDES =====================
#include "pch.h"
#include "LightBaker.h"
#include "BakeBvh.h"
#include "../core/Stopwatch.h"
#include "../math/Helper.h"
#include "../rendering/Renderer.h"
#include "../rendering/GeometryBuffer.h"
#include "../rendering/LightProbeManager.h"
#include "../rhi/RHI_Buffer.h"
#include "../rhi/RHI_CommandList.h"
#include "../rhi/RHI_Device.h"
#include "../rhi/RHI_Pipeline.h"
#include "../rhi/RHI_PipelineState.h"
#include "../rhi/RHI_Shader.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
//================================

//= NAMESPACES ================
using namespace std;
using namespace spartan::math;
//=============================

namespace spartan
{
    namespace
    {
        // Octahedral encode [-1, 1]^2 mapped cleanly to 11+11 bits + 8-bit AO + bit 30 valid flag.
        uint32_t pack_vertex_ao_bent_normal(float ao, const Vector3& bent_normal)
        {
            const uint32_t ao8 = static_cast<uint32_t>(clamp(ao, 0.0f, 1.0f) * 255.0f + 0.5f) & VERTEX_BAKED_AO_MASK;

            Vector3 n = bent_normal;
            const float l_sq = n.LengthSquared();
            if (l_sq > 1e-8f)
            {
                n /= sqrtf(l_sq);
            }
            else
            {
                n = Vector3::Up;
            }

            const float denom = max(fabsf(n.x) + fabsf(n.y) + fabsf(n.z), 1e-20f);
            float ox = n.x / denom;
            float oy = n.y / denom;
            if (n.z < 0.0f)
            {
                const float tx = ox;
                ox = (1.0f - fabsf(oy)) * (tx >= 0.0f ? 1.0f : -1.0f);
                oy = (1.0f - fabsf(tx)) * (oy >= 0.0f ? 1.0f : -1.0f);
            }

            const float ux = clamp(ox * 0.5f + 0.5f, 0.0f, 1.0f);
            const float uy = clamp(oy * 0.5f + 0.5f, 0.0f, 1.0f);
            const uint32_t qx = static_cast<uint32_t>(ux * 2047.0f + 0.5f) & VERTEX_BAKED_OCT_MASK;
            const uint32_t qy = static_cast<uint32_t>(uy * 2047.0f + 0.5f) & VERTEX_BAKED_OCT_MASK;

            return VERTEX_BAKED_FLAG_VALID
                 | ao8
                 | (qx << VERTEX_BAKED_OCT_SHIFT_X)
                 | (qy << VERTEX_BAKED_OCT_SHIFT_Y);
        }

        void build_probe_grid(
            const BoundingBox&  bounds,
            float               spacing,
            uint32_t            max_probes,
            Sb_LightProbeGrid&  out_grid,
            vector<Vector4>&    out_positions
        )
        {
            float s = max(spacing, 0.5f);
            Vector3 bmin = bounds.GetMin() + Vector3(0.0f, 0.6f, 0.0f);
            Vector3 bmax = bounds.GetMax() + Vector3(0.0f, 1.0f, 0.0f);
            Vector3 ext  = bmax - bmin;
            ext.x = max(ext.x, s);
            ext.y = max(ext.y, s);
            ext.z = max(ext.z, s);

            auto compute_dims = [&](float step, uint32_t& dx, uint32_t& dy, uint32_t& dz)
            {
                dx = clamp(static_cast<uint32_t>(floorf(ext.x / step)) + 1u, 2u, 64u);
                dy = clamp(static_cast<uint32_t>(floorf(ext.y / step)) + 1u, 2u, 32u);
                dz = clamp(static_cast<uint32_t>(floorf(ext.z / step)) + 1u, 2u, 64u);
            };

            uint32_t dx = 2u, dy = 2u, dz = 2u;
            compute_dims(s, dx, dy, dz);
            while (static_cast<uint64_t>(dx) * dy * dz > max_probes && s < 256.0f)
            {
                s *= 1.25f;
                compute_dims(s, dx, dy, dz);
            }

            const uint32_t total = dx * dy * dz;
            out_grid = {};
            out_grid.bounds_min_spacing   = Vector4(bmin.x, bmin.y, bmin.z, s);
            out_grid.dim_x                = dx;
            out_grid.dim_y                = dy;
            out_grid.dim_z                = dz;
            out_grid.probe_count          = total;
            out_grid.intensity_bias_flags = Vector4(1.0f, 1.0f, min(s * 0.15f, 0.35f), 1.0f);

            out_positions.resize(total);
            for (uint32_t z = 0; z < dz; ++z)
            {
                for (uint32_t y = 0; y < dy; ++y)
                {
                    for (uint32_t x = 0; x < dx; ++x)
                    {
                        const uint32_t idx = x + y * dx + z * (dx * dy);
                        out_positions[idx] = Vector4(
                            bmin.x + static_cast<float>(x) * s,
                            bmin.y + static_cast<float>(y) * s,
                            bmin.z + static_cast<float>(z) * s,
                            s
                        );
                    }
                }
            }
        }

        enum class BakeStage
        {
            Idle,
            WaitPipelines,
            VertexAo,
            ProbeSh,
            Finalize,
        };

        bool is_compute_pipeline_ready(RHI_Shader* shader, const char* name)
        {
            if (!shader || !shader->IsCompiled())
            {
                return false;
            }
            RHI_PipelineState pso;
            pso.name                              = name;
            pso.use_standard_resources            = false;
            pso.shaders[RHI_Shader_Type::Compute] = shader;
            pso.Prepare();
            RHI_Pipeline* pipeline = nullptr;
            RHI_Device::GetOrCreatePipeline(pso, pipeline);
            return pipeline != nullptr && pipeline->GetRhiResource() != nullptr;
        }

        struct BakeJobState
        {
            mutex        state_mutex;
            bool         active           = false;
            bool         cancel_requested = false;
            bool         self_test        = false;
            BakeStage    stage            = BakeStage::Idle;
            BakeSettings settings;
            BakeScene    scene;
            vector<BakeBvhNode> bvh_nodes;
            Sb_LightProbeGrid   grid = {};
            vector<Vector4>     probe_positions;

            unique_ptr<RHI_Buffer> cb_buffer;
            unique_ptr<RHI_Buffer> bvh_buffer;
            unique_ptr<RHI_Buffer> tri_buffer;
            unique_ptr<RHI_Buffer> light_buffer;
            unique_ptr<RHI_Buffer> vert_buffer;
            unique_ptr<RHI_Buffer> probe_pos_buffer;
            unique_ptr<RHI_Buffer> vert_accum_buffer;
            unique_ptr<RHI_Buffer> probe_accum_buffer;

            uint32_t item_cursor   = 0;
            uint32_t sample_cursor = 0;
            uint32_t total_steps   = 1;
            uint32_t done_steps    = 0;
            Stopwatch timer;
            BakeStatus public_status;

            void release_gpu()
            {
                cb_buffer.reset();
                bvh_buffer.reset();
                tri_buffer.reset();
                light_buffer.reset();
                vert_buffer.reset();
                probe_pos_buffer.reset();
                vert_accum_buffer.reset();
                probe_accum_buffer.reset();
            }

            void reset_all()
            {
                release_gpu();
                scene = BakeScene{};
                bvh_nodes.clear();
                probe_positions.clear();
                grid          = {};
                item_cursor   = 0;
                sample_cursor = 0;
                total_steps   = 1;
                done_steps    = 0;
                stage         = BakeStage::Idle;
                active        = false;
                cancel_requested = false;
            }
        };

        BakeJobState g_job;

        bool prepare_job(BakeJobState& job, const BakeSettings& settings, bool self_test, string& out_error)
        {
            RHI_Shader* shader_ao    = Renderer::GetShader(Renderer_Shader::bake_vertex_ao_c);
            RHI_Shader* shader_probe = Renderer::GetShader(Renderer_Shader::bake_probe_sh_c);
            if (!shader_ao || !shader_probe || !shader_ao->IsCompiled() || !shader_probe->IsCompiled())
            {
                out_error = "Bake shaders are not compiled yet";
                return false;
            }

            job.reset_all();
            job.settings  = settings;
            job.self_test = self_test;
            job.settings.ao_samples             = clamp(job.settings.ao_samples, 1u, 1024u);
            job.settings.probe_samples          = clamp(job.settings.probe_samples, 1u, 1024u);
            job.settings.probe_bounces          = clamp(job.settings.probe_bounces, 1u, 4u);
            job.settings.batch_spp              = clamp(job.settings.batch_spp, 1u, 64u);
            job.settings.max_items_per_dispatch = clamp(job.settings.max_items_per_dispatch, 64u, 65536u);
            job.timer.Start();

            const bool extracted = self_test
                ? (BakeScene::BuildSelfTestScene(job.scene), true)
                : BakeScene::ExtractFromWorld(job.scene);
            if (!extracted || job.scene.triangles.empty())
            {
                out_error = "No static opaque geometry available to bake";
                return false;
            }

            if (!BakeBvh::Build(job.scene.triangles, job.bvh_nodes) || job.bvh_nodes.empty())
            {
                out_error = "Failed to build BVH for scene";
                return false;
            }

            build_probe_grid(job.scene.bounds, job.settings.probe_spacing, job.settings.max_probes, job.grid, job.probe_positions);

            const BakeLight       dummy_light = {};
            const BakeVertexInput dummy_vert  = {};
            const Vector4         dummy_pos(0.0f, 1.0f, 0.0f, 1.0f);

            const uint32_t v_count = max(static_cast<uint32_t>(job.scene.vertices.size()), 1u);
            const uint32_t p_count = max(static_cast<uint32_t>(job.probe_positions.size()), 1u);

            const CbBake init_cb = {};
            job.cb_buffer = make_unique<RHI_Buffer>(RHI_Buffer_Type::Constant, sizeof(CbBake), 1u, &init_cb, true, "bake_cb");
            job.bvh_buffer = make_unique<RHI_Buffer>(RHI_Buffer_Type::Storage, sizeof(BakeBvhNode), static_cast<uint32_t>(job.bvh_nodes.size()), job.bvh_nodes.data(), false, "bake_bvh");
            job.tri_buffer = make_unique<RHI_Buffer>(RHI_Buffer_Type::Storage, sizeof(BakeTriangle), static_cast<uint32_t>(job.scene.triangles.size()), job.scene.triangles.data(), false, "bake_triangles");
            job.light_buffer = make_unique<RHI_Buffer>(
                RHI_Buffer_Type::Storage,
                sizeof(BakeLight),
                max(static_cast<uint32_t>(job.scene.lights.size()), 1u),
                job.scene.lights.empty() ? &dummy_light : job.scene.lights.data(),
                false,
                "bake_lights"
            );
            job.vert_buffer = make_unique<RHI_Buffer>(
                RHI_Buffer_Type::Storage,
                sizeof(BakeVertexInput),
                v_count,
                job.scene.vertices.empty() ? &dummy_vert : job.scene.vertices.data(),
                false,
                "bake_vertices"
            );
            job.probe_pos_buffer = make_unique<RHI_Buffer>(
                RHI_Buffer_Type::Storage,
                sizeof(Vector4),
                p_count,
                job.probe_positions.empty() ? &dummy_pos : job.probe_positions.data(),
                false,
                "bake_probe_positions"
            );
            job.vert_accum_buffer = make_unique<RHI_Buffer>(
                RHI_Buffer_Type::Storage,
                sizeof(Vector4),
                v_count,
                nullptr,
                false,
                "bake_vertex_accum"
            );
            job.probe_accum_buffer = make_unique<RHI_Buffer>(
                RHI_Buffer_Type::Storage,
                sizeof(Vector4),
                p_count * 9u,
                nullptr,
                false,
                "bake_probe_sh_accum"
            );

            if (!job.cb_buffer->GetRhiResource() || !job.bvh_buffer->GetRhiResource() || !job.tri_buffer->GetRhiResource() ||
                !job.light_buffer->GetRhiResource() || !job.vert_buffer->GetRhiResource() || !job.probe_pos_buffer->GetRhiResource() ||
                !job.vert_accum_buffer->GetRhiResource() || !job.probe_accum_buffer->GetRhiResource())
            {
                job.release_gpu();
                out_error = "Failed to allocate GPU bake buffers";
                return false;
            }

            const uint32_t ao_chunks_v    = static_cast<uint32_t>(job.scene.vertices.size()) > 0
                ? (static_cast<uint32_t>(job.scene.vertices.size()) + job.settings.max_items_per_dispatch - 1u) / job.settings.max_items_per_dispatch
                : 0u;
            const uint32_t ao_chunks_s    = (job.settings.ao_samples + job.settings.batch_spp - 1u) / job.settings.batch_spp;
            const uint32_t probe_chunks_p = (static_cast<uint32_t>(job.probe_positions.size()) + job.settings.max_items_per_dispatch - 1u) / job.settings.max_items_per_dispatch;
            const uint32_t probe_chunks_s = (job.settings.probe_samples + job.settings.batch_spp - 1u) / job.settings.batch_spp;

            // Trigger async compute PSO creation up front so dispatches are never skipped
            is_compute_pipeline_ready(shader_ao, "bake_vertex_ao");
            is_compute_pipeline_ready(shader_probe, "bake_probe_sh");

            job.total_steps = max(1u, ao_chunks_v * ao_chunks_s + probe_chunks_p * probe_chunks_s + 1u);
            job.done_steps  = 0u;
            job.item_cursor = 0u;
            job.sample_cursor = 0u;
            job.stage  = BakeStage::WaitPipelines;
            job.active = true;

            SP_LOG_INFO(
                "LightBaker started (%s): %zu tris, %zu BVH nodes, %zu verts, %zu probes (%ux%ux%u), %zu lights",
                self_test ? "self-test" : "world",
                job.scene.triangles.size(),
                job.bvh_nodes.size(),
                job.scene.vertices.size(),
                job.probe_positions.size(),
                job.grid.dim_x, job.grid.dim_y, job.grid.dim_z,
                job.scene.lights.size()
            );
            return true;
        }

        bool dispatch_chunk(BakeJobState& job, bool is_ao)
        {
            const uint32_t total_items = is_ao
                ? static_cast<uint32_t>(job.scene.vertices.size())
                : static_cast<uint32_t>(job.probe_positions.size());
            const uint32_t total_spp   = is_ao ? job.settings.ao_samples : job.settings.probe_samples;
            if (total_items == 0u || job.item_cursor >= total_items)
            {
                return false;
            }

            RHI_Shader* shader = Renderer::GetShader(is_ao ? Renderer_Shader::bake_vertex_ao_c : Renderer_Shader::bake_probe_sh_c);
            if (!shader || !shader->IsCompiled())
            {
                return false;
            }

            const uint32_t chunk_items = min(job.settings.max_items_per_dispatch, total_items - job.item_cursor);

            CbBake cb = {};
            cb.item_offset    = job.item_cursor;
            cb.item_count     = chunk_items;
            cb.sample_offset  = job.sample_cursor;
            cb.batch_spp      = job.settings.batch_spp;
            cb.total_spp      = total_spp;
            cb.max_bounces    = job.settings.probe_bounces;
            cb.light_count    = static_cast<uint32_t>(job.scene.lights.size());
            cb.bvh_node_count = static_cast<uint32_t>(job.bvh_nodes.size());
            cb.ray_max_dist   = is_ao ? job.settings.ao_ray_length : 200.0f;
            cb.ray_bias       = 0.015f;
            cb.sky_intensity  = job.settings.sky_intensity;
            cb.seed_salt      = is_ao ? 0x9E3779B9u : 0x85EBCA6Bu;
            job.cb_buffer->ResetOffset();
            job.cb_buffer->Update(nullptr, &cb, sizeof(CbBake));

            if (RHI_CommandList* cmd = RHI_CommandList::ImmediateExecutionBegin(RHI_Queue_Type::Graphics))
            {
                RHI_CommandList::SetPassName(is_ao ? "bake_vertex_ao" : "bake_probe_sh");
                RHI_CommandList::SetShader(shader);
                RHI_CommandList::SetUseStandardResources(false);
                RHI_CommandList::SetConstantBuffer(0u, job.cb_buffer.get());
                RHI_CommandList::SetBuffer(0u, job.bvh_buffer.get());
                RHI_CommandList::SetBuffer(1u, job.tri_buffer.get());
                RHI_CommandList::SetBuffer(2u, job.light_buffer.get());
                RHI_CommandList::SetBuffer(3u, job.vert_buffer.get());
                RHI_CommandList::SetBuffer(4u, job.probe_pos_buffer.get());
                RHI_CommandList::SetBuffer(is_ao ? 10u : 11u, is_ao ? job.vert_accum_buffer.get() : job.probe_accum_buffer.get());
                RHI_CommandList::Dispatch((chunk_items + 63u) / 64u, 1u, 1u);
                RHI_CommandList::ImmediateExecutionEnd(cmd, true);
            }

            job.done_steps++;
            job.sample_cursor += job.settings.batch_spp;
            if (job.sample_cursor >= total_spp)
            {
                job.sample_cursor = 0u;
                job.item_cursor  += chunk_items;
            }
            return true;
        }

        BakeResult finalize_job(BakeJobState& job)
        {
            BakeResult res;
            res.triangle_count = static_cast<uint32_t>(job.scene.triangles.size());
            res.bvh_node_count = static_cast<uint32_t>(job.bvh_nodes.size());
            res.vertex_count   = static_cast<uint32_t>(job.scene.vertices.size());
            res.probe_count    = static_cast<uint32_t>(job.probe_positions.size());

            // 1. Read back vertex AO accumulators and pack into 4B/vertex uint32
            vector<uint32_t> packed_vertices(res.vertex_count, 0u);
            if (res.vertex_count > 0)
            {
                const uint64_t bytes = static_cast<uint64_t>(res.vertex_count) * sizeof(Vector4);
                RHI_Buffer readback(RHI_Buffer_Type::Readback, sizeof(Vector4), res.vertex_count, nullptr, true, "bake_vert_readback");
                if (RHI_CommandList* cmd = RHI_CommandList::ImmediateExecutionBegin(RHI_Queue_Type::Graphics))
                {
                    RHI_CommandList::CopyBuffer(job.vert_accum_buffer.get(), &readback, bytes);
                    RHI_CommandList::ImmediateExecutionEnd(cmd, true);
                }

                const float* raw = static_cast<const float*>(readback.GetMappedData());
                if (!raw)
                {
                    res.error_message = "Vertex AO readback buffer unmapped";
                    return res;
                }

                const float inv_spp = 1.0f / static_cast<float>(job.settings.ao_samples);
                double sum_ao = 0.0;
                res.min_ao = 1.0f;
                res.max_ao = 0.0f;

                for (uint32_t i = 0; i < res.vertex_count; ++i)
                {
                    const Vector3 bn_raw(raw[i * 4 + 0], raw[i * 4 + 1], raw[i * 4 + 2]);
                    const float   ao = clamp(raw[i * 4 + 3] * inv_spp, 0.0f, 1.0f);
                    const Vector3 default_n(job.scene.vertices[i].normal[0], job.scene.vertices[i].normal[1], job.scene.vertices[i].normal[2]);
                    const Vector3 bent = (bn_raw.LengthSquared() > 1e-6f) ? bn_raw : default_n;

                    packed_vertices[i] = pack_vertex_ao_bent_normal(ao, bent);
                    res.min_ao = min(res.min_ao, ao);
                    res.max_ao = max(res.max_ao, ao);
                    sum_ao    += ao;
                }
                res.avg_ao = static_cast<float>(sum_ao / static_cast<double>(res.vertex_count));
            }

            // Apply per-mesh baked vertex AO ranges into GeometryBuffer and build save records
            vector<LightProbeManager::BakedVertexRange> save_ranges;
            save_ranges.reserve(job.scene.vertex_ranges.size());
            const uint32_t resident_verts = GeometryBuffer::GetVertexCount();
            for (const BakeScene::VertexRangeMeta& meta : job.scene.vertex_ranges)
            {
                if (meta.bake_vertex_start + meta.vertex_count > packed_vertices.size())
                {
                    continue;
                }
                LightProbeManager::BakedVertexRange r;
                r.entity_id     = meta.entity_id;
                r.vertex_offset = meta.global_vertex_offset;
                r.packed_data.assign(
                    packed_vertices.begin() + meta.bake_vertex_start,
                    packed_vertices.begin() + meta.bake_vertex_start + meta.vertex_count
                );
                if (!job.self_test && r.vertex_offset + meta.vertex_count <= resident_verts)
                {
                    GeometryBuffer::UpdateVertexBakedLighting(r.packed_data.data(), r.vertex_offset, meta.vertex_count);
                }
                save_ranges.push_back(move(r));
            }

            // 2. Read back L2 SH9 probe accumulators
            vector<Sb_LightProbe> final_probes(res.probe_count);
            if (res.probe_count > 0)
            {
                const uint32_t accum_elems = res.probe_count * 9u;
                const uint64_t bytes       = static_cast<uint64_t>(accum_elems) * sizeof(Vector4);
                RHI_Buffer readback(RHI_Buffer_Type::Readback, sizeof(Vector4), accum_elems, nullptr, true, "bake_probe_readback");
                if (RHI_CommandList* cmd = RHI_CommandList::ImmediateExecutionBegin(RHI_Queue_Type::Graphics))
                {
                    RHI_CommandList::CopyBuffer(job.probe_accum_buffer.get(), &readback, bytes);
                    RHI_CommandList::ImmediateExecutionEnd(cmd, true);
                }

                const float* raw = static_cast<const float*>(readback.GetMappedData());
                if (!raw)
                {
                    res.error_message = "Probe SH readback buffer unmapped";
                    return res;
                }

                // Uniform sphere sampling PDF = 1 / (4*PI) -> integral weight = 4*PI / spp
                const float sh_scale = (4.0f * math::pi) / static_cast<float>(job.settings.probe_samples);

                for (uint32_t i = 0; i < res.probe_count; ++i)
                {
                    const uint32_t base = i * 9u;
                    auto sh_rgb = [&](uint32_t k, uint32_t ch) -> float
                    {
                        return raw[(base + k) * 4u + ch] * sh_scale;
                    };

                    Sb_LightProbe& p = final_probes[i];
                    p.sh_r0 = Vector4(sh_rgb(0, 0), sh_rgb(1, 0), sh_rgb(2, 0), sh_rgb(3, 0));
                    p.sh_r1 = Vector4(sh_rgb(4, 0), sh_rgb(5, 0), sh_rgb(6, 0), sh_rgb(7, 0));
                    p.sh_g0 = Vector4(sh_rgb(0, 1), sh_rgb(1, 1), sh_rgb(2, 1), sh_rgb(3, 1));
                    p.sh_g1 = Vector4(sh_rgb(4, 1), sh_rgb(5, 1), sh_rgb(6, 1), sh_rgb(7, 1));
                    p.sh_b0 = Vector4(sh_rgb(0, 2), sh_rgb(1, 2), sh_rgb(2, 2), sh_rgb(3, 2));
                    p.sh_b1 = Vector4(sh_rgb(4, 2), sh_rgb(5, 2), sh_rgb(6, 2), sh_rgb(7, 2));

                    const float valid_fraction = raw[(base + 0u) * 4u + 3u] / static_cast<float>(job.settings.probe_samples);
                    const float validity       = (valid_fraction > 0.25f) ? 1.0f : 0.0f;
                    p.sh_rgb2                  = Vector4(sh_rgb(8, 0), sh_rgb(8, 1), sh_rgb(8, 2), validity);
                    p.pos_radius               = job.probe_positions[i];

                    const float l0_luma = max({ p.sh_r0.x, p.sh_g0.x, p.sh_b0.x });
                    if (validity > 0.5f)
                    {
                        res.max_probe_sh_l0 = max(res.max_probe_sh_l0, l0_luma);
                    }
                }
            }

            LightProbeManager::SetProbeData(job.grid, move(final_probes));
            if (!job.settings.output_path.empty())
            {
                LightProbeManager::SaveBakeFile(job.settings.output_path, save_ranges);
            }

            res.elapsed_seconds = job.timer.GetElapsedTimeSec();
            res.success         = true;

            SP_LOG_INFO(
                "LightBaker finished in %.2fs: AO(min=%.3f, avg=%.3f, max=%.3f), max_probe_L0=%.3f, probes=%u",
                res.elapsed_seconds, res.min_ao, res.avg_ao, res.max_ao, res.max_probe_sh_l0, res.probe_count
            );
            return res;
        }

        void step_job_locked(BakeJobState& job)
        {
            if (!job.active)
            {
                return;
            }

            if (job.cancel_requested)
            {
                job.public_status.active             = false;
                job.public_status.stage              = "Cancelled";
                job.public_status.progress           = 0.0f;
                job.public_status.last_result.success = false;
                job.public_status.last_result.error_message = "Cancelled by user";
                job.reset_all();
                return;
            }

            if (job.stage == BakeStage::WaitPipelines)
            {
                const bool ao_ready    = job.scene.vertices.empty() || is_compute_pipeline_ready(Renderer::GetShader(Renderer_Shader::bake_vertex_ao_c), "bake_vertex_ao");
                const bool probe_ready = is_compute_pipeline_ready(Renderer::GetShader(Renderer_Shader::bake_probe_sh_c), "bake_probe_sh");
                if (ao_ready && probe_ready)
                {
                    job.stage = job.scene.vertices.empty() ? BakeStage::ProbeSh : BakeStage::VertexAo;
                }
                else if (job.timer.GetElapsedTimeSec() > 60.0f)
                {
                    job.public_status.active                    = false;
                    job.public_status.progress                  = 0.0f;
                    job.public_status.stage                     = "Failed: Timed out waiting for bake compute PSOs";
                    job.public_status.last_result.success       = false;
                    job.public_status.last_result.error_message = "Timed out waiting for bake compute PSOs";
                    job.reset_all();
                    return;
                }
                else
                {
                    job.public_status.active = true;
                    job.public_status.stage  = "Compiling Bake Compute Pipelines";
                    return;
                }
            }
            if (job.stage == BakeStage::VertexAo)
            {
                if (job.item_cursor < job.scene.vertices.size())
                {
                    dispatch_chunk(job, true);
                }
                if (job.item_cursor >= job.scene.vertices.size())
                {
                    job.item_cursor   = 0u;
                    job.sample_cursor = 0u;
                    job.stage         = BakeStage::ProbeSh;
                }
                job.public_status.stage = "Pathtracing Vertex AO & Bent Normals";
            }
            else if (job.stage == BakeStage::ProbeSh)
            {
                if (job.item_cursor < job.probe_positions.size())
                {
                    dispatch_chunk(job, false);
                }
                if (job.item_cursor >= job.probe_positions.size())
                {
                    job.stage = BakeStage::Finalize;
                }
                job.public_status.stage = "Pathtracing 3D Light Probes (L2 SH9)";
            }
            else if (job.stage == BakeStage::Finalize)
            {
                job.public_status.stage       = "Finalizing & Uploading Baked GI";
                job.public_status.last_result = finalize_job(job);
                job.public_status.active      = false;
                job.public_status.progress    = 1.0f;
                job.public_status.stage       = job.public_status.last_result.success ? "Completed" : "Failed";
                job.reset_all();
                return;
            }

            job.public_status.active   = true;
            job.public_status.progress = clamp(static_cast<float>(job.done_steps) / static_cast<float>(max(job.total_steps, 1u)), 0.0f, 0.99f);
        }
    }

    BakeResult LightBaker::BakeBlocking(const BakeSettings& settings, bool self_test)
    {
        lock_guard<mutex> lock(g_job.state_mutex);

        BakeResult error_res;
        string error_msg;
        if (!prepare_job(g_job, settings, self_test, error_msg))
        {
            error_res.success       = false;
            error_res.error_message = error_msg;
            SP_LOG_ERROR("LightBaker: %s", error_msg.c_str());
            return error_res;
        }

        while (g_job.active)
        {
            step_job_locked(g_job);
            if (g_job.active && g_job.stage == BakeStage::WaitPipelines)
            {
                this_thread::sleep_for(chrono::milliseconds(10));
            }
        }

        return g_job.public_status.last_result;
    }

    void LightBaker::RequestBake(const BakeSettings& settings)
    {
        lock_guard<mutex> lock(g_job.state_mutex);
        if (g_job.active)
        {
            SP_LOG_WARNING("LightBaker: Bake already in progress");
            return;
        }

        string error_msg;
        if (!prepare_job(g_job, settings, false, error_msg))
        {
            g_job.public_status.active                   = false;
            g_job.public_status.progress                 = 0.0f;
            g_job.public_status.stage                    = "Failed: " + error_msg;
            g_job.public_status.last_result.success      = false;
            g_job.public_status.last_result.error_message = error_msg;
            SP_LOG_ERROR("LightBaker: %s", error_msg.c_str());
            return;
        }

        g_job.public_status.active   = true;
        g_job.public_status.progress = 0.0f;
        g_job.public_status.stage    = "Starting Bake";
    }

    void LightBaker::CancelBake()
    {
        lock_guard<mutex> lock(g_job.state_mutex);
        if (g_job.active)
        {
            g_job.cancel_requested = true;
        }
    }

    void LightBaker::TickBakeStep()
    {
        lock_guard<mutex> lock(g_job.state_mutex);
        if (g_job.active)
        {
            step_job_locked(g_job);
        }
    }

    BakeStatus LightBaker::GetStatus()
    {
        lock_guard<mutex> lock(g_job.state_mutex);
        return g_job.public_status;
    }
}
