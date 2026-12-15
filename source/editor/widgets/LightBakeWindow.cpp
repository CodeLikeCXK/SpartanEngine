/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

//= INCLUDES ================================
#include "pch.h"
#include "LightBakeWindow.h"
#include "rendering/Renderer.h"
#include "rendering/LightProbeManager.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
//===========================================

//= NAMESPACES =====
using namespace std;
using namespace spartan;
//==================

LightBakeWindow::LightBakeWindow(Editor* editor) : Widget(editor)
{
    m_title        = "Light Baker";
    m_visible      = false;
    m_size_initial = math::Vector2(420.0f, 500.0f);
}

void LightBakeWindow::OnTickVisible()
{
    ImGui::TextUnformatted("Runtime Baked GI (4B Vertex AO + L2 SH Probes)");
    ImGui::Separator();

    bool baked_gi_enabled = cvar_baked_gi.GetValueAs<bool>();
    if (ImGui::Checkbox("Enable Baked GI", &baked_gi_enabled))
    {
        cvar_baked_gi.SetValue(baked_gi_enabled ? 1.0f : 0.0f);
    }

    float intensity = cvar_baked_gi_intensity.GetValue();
    if (ImGui::SliderFloat("Probe GI Intensity", &intensity, 0.0f, 3.0f, "%.2f"))
    {
        cvar_baked_gi_intensity.SetValue(intensity);
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("SM 6.2 Compute BVH Pathtracer Settings");
    ImGui::Separator();

    int ao_samples    = static_cast<int>(m_settings.ao_samples);
    int probe_samples = static_cast<int>(m_settings.probe_samples);
    int probe_bounces = static_cast<int>(m_settings.probe_bounces);
    int batch_spp     = static_cast<int>(m_settings.batch_spp);
    int max_probes    = static_cast<int>(m_settings.max_probes);

    if (ImGui::SliderInt("Vertex AO Samples", &ao_samples, 16, 256))
    {
        m_settings.ao_samples = static_cast<uint32_t>(ao_samples);
    }
    ImGui::SliderFloat("AO Ray Length (m)", &m_settings.ao_ray_length, 1.0f, 32.0f, "%.1f");
    ImGui::SliderFloat("Probe Spacing (m)", &m_settings.probe_spacing, 1.0f, 16.0f, "%.1f");
    if (ImGui::SliderInt("Probe Samples", &probe_samples, 16, 256))
    {
        m_settings.probe_samples = static_cast<uint32_t>(probe_samples);
    }
    if (ImGui::SliderInt("Probe Bounces", &probe_bounces, 1, 3))
    {
        m_settings.probe_bounces = static_cast<uint32_t>(probe_bounces);
    }
    if (ImGui::SliderInt("Max Probes", &max_probes, 64, 8192))
    {
        m_settings.max_probes = static_cast<uint32_t>(max_probes);
    }
    if (ImGui::SliderInt("Batch SPP (TDR Guard)", &batch_spp, 4, 32))
    {
        m_settings.batch_spp = static_cast<uint32_t>(batch_spp);
    }
    ImGui::SliderFloat("Sky Intensity", &m_settings.sky_intensity, 0.1f, 5.0f, "%.2f");
    ImGui::InputText("Cache File", m_path_buffer, sizeof(m_path_buffer));
    m_settings.output_path = m_path_buffer;

    ImGui::Spacing();
    const BakeStatus status = LightBaker::GetStatus();
    if (!status.active)
    {
        if (ImGui::Button("Bake Scene"))
        {
            LightBaker::RequestBake(m_settings);
        }
        ImGui::SameLine();
        if (ImGui::Button("Load Bake"))
        {
            LightProbeManager::LoadBakeFile(m_settings.output_path);
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear Baked Data"))
        {
            LightProbeManager::Clear();
        }
    }
    else
    {
        if (ImGui::Button("Cancel Bake"))
        {
            LightBaker::CancelBake();
        }
        ImGui::ProgressBar(status.progress, ImVec2(-1.0f, 0.0f));
        ImGui::Text("Stage: %s", status.stage.c_str());
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Status & Telemetry");
    ImGui::Separator();

    const Sb_LightProbeGrid& grid = LightProbeManager::GetGridInfo();
    ImGui::Text("Active Grid: %u x %u x %u (%u probes, %.2fm spacing)",
        grid.dim_x, grid.dim_y, grid.dim_z, LightProbeManager::GetProbeCount(), grid.bounds_min_spacing.w);

    if (status.last_result.success)
    {
        const BakeResult& r = status.last_result;
        ImGui::Text("Last Bake: %.2fs | %u tris | %u BVH nodes", r.elapsed_seconds, r.triangle_count, r.bvh_node_count);
        ImGui::Text("Vertices: %u | AO min/avg/max: %.2f / %.2f / %.2f", r.vertex_count, r.min_ao, r.avg_ao, r.max_ao);
        ImGui::Text("Max Probe L0 Radiance: %.3f", r.max_probe_sh_l0);
    }
    else if (!status.last_result.error_message.empty())
    {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Error: %s", status.last_result.error_message.c_str());
    }
}
