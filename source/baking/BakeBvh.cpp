/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

//= INCLUDES =====================
#include "pch.h"
#include "BakeBvh.h"
#include "../world/World.h"
#include "../world/Entity.h"
#include "../world/components/Render.h"
#include "../world/components/Light.h"
#include "../rendering/Material.h"
#include "../rendering/GeometryBuffer.h"
#include <algorithm>
#include <cmath>
#include <numeric>
//================================

//= NAMESPACES ================
using namespace std;
using namespace spartan::math;
//=============================

namespace spartan
{
    namespace
    {
        struct BvhAabb
        {
            Vector3 bmin = Vector3(FLT_MAX);
            Vector3 bmax = Vector3(-FLT_MAX);

            void grow(const Vector3& p)
            {
                bmin.x = min(bmin.x, p.x); bmin.y = min(bmin.y, p.y); bmin.z = min(bmin.z, p.z);
                bmax.x = max(bmax.x, p.x); bmax.y = max(bmax.y, p.y); bmax.z = max(bmax.z, p.z);
            }

            void grow(const BvhAabb& o)
            {
                bmin.x = min(bmin.x, o.bmin.x); bmin.y = min(bmin.y, o.bmin.y); bmin.z = min(bmin.z, o.bmin.z);
                bmax.x = max(bmax.x, o.bmax.x); bmax.y = max(bmax.y, o.bmax.y); bmax.z = max(bmax.z, o.bmax.z);
            }

            float area() const
            {
                Vector3 e = bmax - bmin;
                if (e.x < 0.0f || e.y < 0.0f || e.z < 0.0f)
                {
                    return 0.0f;
                }
                return 2.0f * (e.x * e.y + e.y * e.z + e.z * e.x);
            }
        };

        struct TriBuildInfo
        {
            BvhAabb bounds;
            Vector3 centroid;
        };

        void build_recursive(
            vector<BakeBvhNode>&     nodes,
            const vector<TriBuildInfo>& tri_info,
            vector<uint32_t>&        tri_indices,
            uint32_t                 node_idx,
            uint32_t                 first,
            uint32_t                 count,
            uint32_t                 depth
        )
        {
            BvhAabb node_box;
            BvhAabb centroid_box;
            for (uint32_t i = 0; i < count; ++i)
            {
                const TriBuildInfo& info = tri_info[tri_indices[first + i]];
                node_box.grow(info.bounds);
                centroid_box.grow(info.centroid);
            }

            BakeBvhNode& node = nodes[node_idx];
            node.aabb_min[0] = node_box.bmin.x - 1e-4f;
            node.aabb_min[1] = node_box.bmin.y - 1e-4f;
            node.aabb_min[2] = node_box.bmin.z - 1e-4f;
            node.aabb_max[0] = node_box.bmax.x + 1e-4f;
            node.aabb_max[1] = node_box.bmax.y + 1e-4f;
            node.aabb_max[2] = node_box.bmax.z + 1e-4f;

            constexpr uint32_t max_leaf_tris = 4u;
            constexpr uint32_t max_depth     = 28u;
            if (count <= max_leaf_tris || depth >= max_depth)
            {
                node.left_or_first = first;
                node.tri_count     = count;
                return;
            }

            // Binned SAH across X/Y/Z
            constexpr uint32_t bin_count = 8u;
            int    best_axis = -1;
            float  best_pos  = 0.0f;
            float  best_cost = FLT_MAX;
            const Vector3 c_ext = centroid_box.bmax - centroid_box.bmin;

            for (int axis = 0; axis < 3; ++axis)
            {
                const float ext = (axis == 0) ? c_ext.x : (axis == 1 ? c_ext.y : c_ext.z);
                if (ext <= 1e-6f)
                {
                    continue;
                }

                struct Bin { BvhAabb box; uint32_t count = 0; } bins[bin_count];
                const float c_min = (axis == 0) ? centroid_box.bmin.x : (axis == 1 ? centroid_box.bmin.y : centroid_box.bmin.z);
                const float scale = static_cast<float>(bin_count) / ext;

                for (uint32_t i = 0; i < count; ++i)
                {
                    const TriBuildInfo& info = tri_info[tri_indices[first + i]];
                    const float c_val = (axis == 0) ? info.centroid.x : (axis == 1 ? info.centroid.y : info.centroid.z);
                    uint32_t b = static_cast<uint32_t>((c_val - c_min) * scale);
                    b = min(b, bin_count - 1u);
                    bins[b].count++;
                    bins[b].box.grow(info.bounds);
                }

                float left_area[bin_count - 1u];
                uint32_t left_count[bin_count - 1u];
                BvhAabb left_box;
                uint32_t left_sum = 0;
                for (uint32_t b = 0; b < bin_count - 1u; ++b)
                {
                    left_sum += bins[b].count;
                    left_box.grow(bins[b].box);
                    left_count[b] = left_sum;
                    left_area[b]  = left_box.area();
                }

                BvhAabb right_box;
                uint32_t right_sum = 0;
                for (int b = static_cast<int>(bin_count) - 2; b >= 0; --b)
                {
                    right_sum += bins[b + 1].count;
                    right_box.grow(bins[b + 1].box);
                    if (left_count[b] == 0u || right_sum == 0u)
                    {
                        continue;
                    }
                    const float cost = static_cast<float>(left_count[b]) * left_area[b] + static_cast<float>(right_sum) * right_box.area();
                    if (cost < best_cost)
                    {
                        best_cost = cost;
                        best_axis = axis;
                        best_pos  = c_min + (static_cast<float>(b + 1) * ext) / static_cast<float>(bin_count);
                    }
                }
            }

            const float leaf_cost = static_cast<float>(count) * node_box.area();
            uint32_t mid = first;

            if (best_axis >= 0 && best_cost < leaf_cost)
            {
                auto it = partition(tri_indices.begin() + first, tri_indices.begin() + first + count, [&](uint32_t tid)
                {
                    const Vector3& c = tri_info[tid].centroid;
                    const float v = (best_axis == 0) ? c.x : (best_axis == 1 ? c.y : c.z);
                    return v < best_pos;
                });
                mid = static_cast<uint32_t>(it - tri_indices.begin());
            }

            if (mid == first || mid == first + count)
            {
                // Equal-count median fallback when split collapsed
                if (count <= 8u)
                {
                    node.left_or_first = first;
                    node.tri_count     = count;
                    return;
                }
                mid = first + count / 2u;
            }

            const uint32_t left_child = static_cast<uint32_t>(nodes.size());
            nodes.emplace_back();
            nodes.emplace_back();
            nodes[node_idx].left_or_first = left_child;
            nodes[node_idx].tri_count     = 0u;

            build_recursive(nodes, tri_info, tri_indices, left_child, first, mid - first, depth + 1u);
            build_recursive(nodes, tri_info, tri_indices, left_child + 1u, mid, (first + count) - mid, depth + 1u);
        }

        void compute_normal_matrix(const Matrix& m, Vector3 out_rows[3])
        {
            const Vector3 r0(m.m00, m.m01, m.m02);
            const Vector3 r1(m.m10, m.m11, m.m12);
            const Vector3 r2(m.m20, m.m21, m.m22);
            out_rows[0] = Vector3::Cross(r1, r2);
            out_rows[1] = Vector3::Cross(r2, r0);
            out_rows[2] = Vector3::Cross(r0, r1);
            const float det = Vector3::Dot(r0, out_rows[0]);
            if (fabsf(det) > 1e-12f)
            {
                const float inv_det = 1.0f / det;
                out_rows[0] *= inv_det;
                out_rows[1] *= inv_det;
                out_rows[2] *= inv_det;
            }
            else
            {
                out_rows[0] = Vector3::Right;
                out_rows[1] = Vector3::Up;
                out_rows[2] = Vector3::Forward;
            }
        }

        Vector3 transform_normal(const Vector3& n, const Vector3 cof_rows[3])
        {
            Vector3 out = cof_rows[0] * n.x + cof_rows[1] * n.y + cof_rows[2] * n.z;
            if (out.LengthSquared() > 1e-12f)
            {
                out.Normalize();
                return out;
            }
            return Vector3::Up;
        }

        void append_triangle(
            BakeScene&     scene,
            const Vector3& p0,
            const Vector3& p1,
            const Vector3& p2,
            const Vector3& albedo,
            const Vector3& emissive
        )
        {
            const Vector3 e1 = p1 - p0;
            const Vector3 e2 = p2 - p0;
            Vector3 n = Vector3::Cross(e1, e2);
            if (n.LengthSquared() <= 1e-12f)
            {
                return;
            }
            n.Normalize();

            BakeTriangle t;
            t.v0[0] = p0.x; t.v0[1] = p0.y; t.v0[2] = p0.z; t.v0[3] = 0.0f;
            t.e1[0] = e1.x; t.e1[1] = e1.y; t.e1[2] = e1.z; t.e1[3] = 0.0f;
            t.e2[0] = e2.x; t.e2[1] = e2.y; t.e2[2] = e2.z; t.e2[3] = 0.0f;
            t.normal_pad[0]   = n.x;        t.normal_pad[1]   = n.y;        t.normal_pad[2]   = n.z;        t.normal_pad[3]   = 0.0f;
            t.albedo_pad[0]   = albedo.x;   t.albedo_pad[1]   = albedo.y;   t.albedo_pad[2]   = albedo.z;   t.albedo_pad[3]   = 0.0f;
            t.emissive_pad[0] = emissive.x; t.emissive_pad[1] = emissive.y; t.emissive_pad[2] = emissive.z; t.emissive_pad[3] = 0.0f;
            scene.triangles.push_back(t);
        }

        void append_box(BakeScene& scene, const Vector3& bmin, const Vector3& bmax, const Vector3& albedo, const Vector3& emissive, bool emit_vertices)
        {
            const Vector3 c[8] =
            {
                { bmin.x, bmin.y, bmin.z },
                { bmax.x, bmin.y, bmin.z },
                { bmax.x, bmax.y, bmin.z },
                { bmin.x, bmax.y, bmin.z },
                { bmin.x, bmin.y, bmax.z },
                { bmax.x, bmin.y, bmax.z },
                { bmax.x, bmax.y, bmax.z },
                { bmin.x, bmax.y, bmax.z }
            };

            const uint32_t faces[6][4] =
            {
                { 0, 1, 2, 3 }, // -Z
                { 5, 4, 7, 6 }, // +Z
                { 4, 0, 3, 7 }, // -X
                { 1, 5, 6, 2 }, // +X
                { 3, 2, 6, 7 }, // +Y
                { 4, 5, 1, 0 }  // -Y
            };
            const Vector3 normals[6] =
            {
                {  0.0f,  0.0f, -1.0f },
                {  0.0f,  0.0f,  1.0f },
                { -1.0f,  0.0f,  0.0f },
                {  1.0f,  0.0f,  0.0f },
                {  0.0f,  1.0f,  0.0f },
                {  0.0f, -1.0f,  0.0f }
            };

            for (uint32_t f = 0; f < 6; ++f)
            {
                const uint32_t* q = faces[f];
                append_triangle(scene, c[q[0]], c[q[1]], c[q[2]], albedo, emissive);
                append_triangle(scene, c[q[0]], c[q[2]], c[q[3]], albedo, emissive);
                if (emit_vertices)
                {
                    for (uint32_t k = 0; k < 4; ++k)
                    {
                        BakeVertexInput vi;
                        vi.pos[0] = c[q[k]].x; vi.pos[1] = c[q[k]].y; vi.pos[2] = c[q[k]].z;
                        vi.normal[0] = normals[f].x; vi.normal[1] = normals[f].y; vi.normal[2] = normals[f].z;
                        vi.global_vertex_index = UINT32_MAX;
                        scene.vertices.push_back(vi);
                    }
                }
            }
        }
    }

    bool BakeBvh::Build(vector<BakeTriangle>& triangles, vector<BakeBvhNode>& out_nodes)
    {
        out_nodes.clear();
        if (triangles.empty())
        {
            return false;
        }

        const uint32_t n = static_cast<uint32_t>(triangles.size());
        vector<TriBuildInfo> tri_info(n);
        vector<uint32_t>     tri_indices(n);

        for (uint32_t i = 0; i < n; ++i)
        {
            tri_indices[i] = i;
            const BakeTriangle& t = triangles[i];
            const Vector3 v0(t.v0[0], t.v0[1], t.v0[2]);
            const Vector3 v1 = v0 + Vector3(t.e1[0], t.e1[1], t.e1[2]);
            const Vector3 v2 = v0 + Vector3(t.e2[0], t.e2[1], t.e2[2]);

            tri_info[i].bounds.grow(v0);
            tri_info[i].bounds.grow(v1);
            tri_info[i].bounds.grow(v2);
            tri_info[i].centroid = (v0 + v1 + v2) * (1.0f / 3.0f);
        }

        out_nodes.reserve(n * 2u);
        out_nodes.emplace_back();
        build_recursive(out_nodes, tri_info, tri_indices, 0u, 0u, n, 0u);

        vector<BakeTriangle> reordered(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            reordered[i] = triangles[tri_indices[i]];
        }
        triangles.swap(reordered);

        return true;
    }

    bool BakeScene::ExtractFromWorld(BakeScene& out_scene, uint32_t max_vertices)
    {
        out_scene = BakeScene{};
        Vector3 scene_min(FLT_MAX);
        Vector3 scene_max(-FLT_MAX);

        // Extract active world lights
        for (Entity* entity : World::GetEntitiesLights())
        {
            if (!entity || !entity->GetActive())
            {
                continue;
            }
            Light* light = entity->GetComponent<Light>();
            if (!light)
            {
                continue;
            }

            const LightType ltype = light->GetLightType();
            if (ltype == LightType::Area || ltype == LightType::Max)
            {
                continue;
            }

            BakeLight bl;
            const Color c   = light->GetColorEffective();
            const float rad = min(max(light->GetIntensityRadiometric(), 0.0f), 25.0f);
            bl.color_intensity[0] = c.r * rad;
            bl.color_intensity[1] = c.g * rad;
            bl.color_intensity[2] = c.b * rad;
            bl.color_intensity[3] = max(light->GetRange(), 1.0f);

            if (ltype == LightType::Directional)
            {
                Vector3 to_light = -entity->GetForward();
                if (to_light.LengthSquared() < 1e-6f) to_light = Vector3::Up;
                to_light.Normalize();
                bl.pos_or_dir[0] = to_light.x;
                bl.pos_or_dir[1] = to_light.y;
                bl.pos_or_dir[2] = to_light.z;
                bl.pos_or_dir[3] = 0.0f;
            }
            else if (ltype == LightType::Point)
            {
                const Vector3 p = entity->GetPosition();
                bl.pos_or_dir[0] = p.x; bl.pos_or_dir[1] = p.y; bl.pos_or_dir[2] = p.z; bl.pos_or_dir[3] = 1.0f;
            }
            else if (ltype == LightType::Spot)
            {
                const Vector3 p = entity->GetPosition();
                Vector3 fwd = entity->GetForward();
                if (fwd.LengthSquared() < 1e-6f) fwd = Vector3::Down;
                fwd.Normalize();
                bl.pos_or_dir[0] = p.x; bl.pos_or_dir[1] = p.y; bl.pos_or_dir[2] = p.z; bl.pos_or_dir[3] = 2.0f;
                const float outer_cos = cosf(clamp(light->GetAngle(), 0.05f, 1.50f));
                const float inner_cos = cosf(clamp(light->GetAngle() * 0.7f, 0.02f, 1.45f));
                bl.spot_dir_cos_outer[0] = fwd.x; bl.spot_dir_cos_outer[1] = fwd.y; bl.spot_dir_cos_outer[2] = fwd.z; bl.spot_dir_cos_outer[3] = outer_cos;
                bl.extra[0] = inner_cos;
            }

            out_scene.lights.push_back(bl);
        }

        // Extract static opaque renderables into triangles + unique-vertex inputs
        vector<uint32_t> local_indices;
        vector<RHI_Vertex_PosTexNorTan> local_vertices;

        for (Entity* entity : World::GetEntitiesWithRender())
        {
            if (!entity || !entity->GetActive())
            {
                continue;
            }
            Render* render = entity->GetComponent<Render>();
            if (!render || !render->HasGeometry() || render->IsSpatiallyDynamic() || render->HasFlag(RenderFlags::ExcludeFromRayTracing))
            {
                continue;
            }
            Material* mat = render->GetMaterial();
            if (!mat || mat->IsTransparent())
            {
                continue;
            }

            local_indices.clear();
            local_vertices.clear();
            render->GetGeometry(&local_indices, &local_vertices);
            if (local_indices.size() < 3 || local_vertices.empty())
            {
                continue;
            }

            const Vector3 albedo(
                clamp(mat->GetProperty(MaterialProperty::ColorR), 0.0f, 1.0f),
                clamp(mat->GetProperty(MaterialProperty::ColorG), 0.0f, 1.0f),
                clamp(mat->GetProperty(MaterialProperty::ColorB), 0.0f, 1.0f)
            );
            const float emissive_strength = max(mat->GetProperty(MaterialProperty::EmissiveIntensity), 0.0f);
            const Vector3 emissive(
                max(mat->GetProperty(MaterialProperty::EmissiveColorR), 0.0f) * emissive_strength,
                max(mat->GetProperty(MaterialProperty::EmissiveColorG), 0.0f) * emissive_strength,
                max(mat->GetProperty(MaterialProperty::EmissiveColorB), 0.0f) * emissive_strength
            );

            const uint32_t inst_count = render->HasInstancing() ? min(render->GetInstanceCount(), 256u) : 1u;
            for (uint32_t inst_idx = 0; inst_idx < inst_count; ++inst_idx)
            {
                const Matrix xform = render->HasInstancing() ? render->GetInstance(inst_idx, true) : entity->GetMatrix();
                Vector3 cof_rows[3];
                compute_normal_matrix(xform, cof_rows);

                // Emit per-vertex AO inputs for non-instanced static meshes that fit in budget
                const bool record_vertices = !render->HasInstancing() &&
                    (out_scene.vertices.size() + local_vertices.size() <= max_vertices);
                if (record_vertices)
                {
                    VertexRangeMeta meta;
                    meta.entity_id            = entity->GetObjectId();
                    meta.global_vertex_offset = render->GetVertexOffset();
                    meta.bake_vertex_start    = static_cast<uint32_t>(out_scene.vertices.size());
                    meta.vertex_count         = static_cast<uint32_t>(local_vertices.size());
                    out_scene.vertex_ranges.push_back(meta);

                    out_scene.vertices.reserve(out_scene.vertices.size() + local_vertices.size());
                    for (uint32_t vi = 0; vi < static_cast<uint32_t>(local_vertices.size()); ++vi)
                    {
                        const Vector3 wp = xform * local_vertices[vi].get_position();
                        const Vector3 wn = transform_normal(local_vertices[vi].get_normal(), cof_rows);

                        BakeVertexInput bvi;
                        bvi.pos[0] = wp.x; bvi.pos[1] = wp.y; bvi.pos[2] = wp.z;
                        bvi.normal[0] = wn.x; bvi.normal[1] = wn.y; bvi.normal[2] = wn.z;
                        bvi.global_vertex_index = render->GetVertexOffset() + vi;
                        out_scene.vertices.push_back(bvi);

                        scene_min.x = min(scene_min.x, wp.x); scene_min.y = min(scene_min.y, wp.y); scene_min.z = min(scene_min.z, wp.z);
                        scene_max.x = max(scene_max.x, wp.x); scene_max.y = max(scene_max.y, wp.y); scene_max.z = max(scene_max.z, wp.z);
                    }
                }

                // Append world-space triangles for BVH occlusion & indirect bounces
                const size_t tri_count = local_indices.size() / 3u;
                out_scene.triangles.reserve(out_scene.triangles.size() + tri_count);
                for (size_t ti = 0; ti < tri_count; ++ti)
                {
                    const uint32_t i0 = local_indices[ti * 3u + 0u];
                    const uint32_t i1 = local_indices[ti * 3u + 1u];
                    const uint32_t i2 = local_indices[ti * 3u + 2u];
                    if (i0 >= local_vertices.size() || i1 >= local_vertices.size() || i2 >= local_vertices.size())
                    {
                        continue;
                    }
                    const Vector3 p0 = xform * local_vertices[i0].get_position();
                    const Vector3 p1 = xform * local_vertices[i1].get_position();
                    const Vector3 p2 = xform * local_vertices[i2].get_position();
                    append_triangle(out_scene, p0, p1, p2, albedo, emissive);
                    if (!record_vertices)
                    {
                        const Vector3* pts[3] = { &p0, &p1, &p2 };
                        for (const Vector3* p : pts)
                        {
                            scene_min.x = min(scene_min.x, p->x); scene_min.y = min(scene_min.y, p->y); scene_min.z = min(scene_min.z, p->z);
                            scene_max.x = max(scene_max.x, p->x); scene_max.y = max(scene_max.y, p->y); scene_max.z = max(scene_max.z, p->z);
                        }
                    }
                }
            }
        }

        if (out_scene.triangles.empty())
        {
            return false;
        }

        out_scene.bounds = BoundingBox(scene_min, scene_max);
        return true;
    }

    void BakeScene::BuildSelfTestScene(BakeScene& out_scene)
    {
        out_scene = BakeScene{};

        // 1. Floor grid [-6, 6] x [-6, 6] at y = 0 (subdivided 8x8 -> center vertices occluded by low roof, edge vertices open to sky)
        constexpr int grid_n = 8;
        constexpr float half_extent = 6.0f;
        const Vector3 floor_albedo(0.55f, 0.52f, 0.48f);

        for (int gz = 0; gz < grid_n; ++gz)
        {
            for (int gx = 0; gx < grid_n; ++gx)
            {
                const float x0 = -half_extent + (2.0f * half_extent) * static_cast<float>(gx) / static_cast<float>(grid_n);
                const float x1 = -half_extent + (2.0f * half_extent) * static_cast<float>(gx + 1) / static_cast<float>(grid_n);
                const float z0 = -half_extent + (2.0f * half_extent) * static_cast<float>(gz) / static_cast<float>(grid_n);
                const float z1 = -half_extent + (2.0f * half_extent) * static_cast<float>(gz + 1) / static_cast<float>(grid_n);

                const Vector3 p00(x0, 0.0f, z0);
                const Vector3 p10(x1, 0.0f, z0);
                const Vector3 p11(x1, 0.0f, z1);
                const Vector3 p01(x0, 0.0f, z1);

                append_triangle(out_scene, p00, p11, p10, floor_albedo, Vector3::Zero);
                append_triangle(out_scene, p00, p01, p11, floor_albedo, Vector3::Zero);
            }
        }

        for (int gz = 0; gz <= grid_n; ++gz)
        {
            for (int gx = 0; gx <= grid_n; ++gx)
            {
                const float x = -half_extent + (2.0f * half_extent) * static_cast<float>(gx) / static_cast<float>(grid_n);
                const float z = -half_extent + (2.0f * half_extent) * static_cast<float>(gz) / static_cast<float>(grid_n);
                BakeVertexInput v;
                v.pos[0] = x; v.pos[1] = 0.0f; v.pos[2] = z;
                v.normal[0] = 0.0f; v.normal[1] = 1.0f; v.normal[2] = 0.0f;
                v.global_vertex_index = UINT32_MAX;
                out_scene.vertices.push_back(v);
            }
        }

        // 2. Low terracotta-tinted occluding roof directly above the center (creates low AO on floor underneath + warm bounce in probes)
        append_box(out_scene, Vector3(-2.5f, 1.2f, -2.5f), Vector3(2.5f, 1.8f, 2.5f), Vector3(0.75f, 0.35f, 0.25f), Vector3::Zero, false);

        // 3. Asymmetric side wall at x = -4.5 (breaks directional symmetry for L1 SH verification)
        append_box(out_scene, Vector3(-5.0f, 0.0f, -4.0f), Vector3(-4.4f, 4.0f, 4.0f), Vector3(0.65f, 0.65f, 0.70f), Vector3::Zero, false);

        // 4. Warm directional sun
        BakeLight sun;
        Vector3 sun_dir(0.45f, 0.85f, 0.30f);
        sun_dir.Normalize();
        sun.pos_or_dir[0] = sun_dir.x; sun.pos_or_dir[1] = sun_dir.y; sun.pos_or_dir[2] = sun_dir.z; sun.pos_or_dir[3] = 0.0f;
        sun.color_intensity[0] = 3.2f; sun.color_intensity[1] = 2.85f; sun.color_intensity[2] = 2.3f; sun.color_intensity[3] = 100.0f;
        out_scene.lights.push_back(sun);

        out_scene.bounds = BoundingBox(Vector3(-6.0f, 0.0f, -6.0f), Vector3(6.0f, 4.0f, 6.0f));
    }
}
