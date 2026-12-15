/*
Copyright(c) 2015-2026 Panos Karabelas
Licensed under the Spartan Engine License. See license.md in the repository root.
https://github.com/PanosK92/SpartanEngine/blob/master/license.md
Commercial use requires written permission and negotiated payment terms.
*/

//= INCLUDES =====================
#include "pch.h"
#include "LightProbeManager.h"
#include "GeometryBuffer.h"
#include "../rhi/RHI_Buffer.h"
#include "../rhi/RHI_Device.h"
#include "../core/Event.h"
#include "../file_system/FileSystem.h"
#include <fstream>
#include <mutex>
//================================

//= NAMESPACES =====
using namespace std;
//==================

namespace spartan
{
    namespace
    {
        constexpr uint32_t spbk_magic   = 0x4B425053u; // "SPBK"
        constexpr uint32_t spbk_version = 1u;

        mutex                 probe_mutex;
        Sb_LightProbeGrid     cpu_grid = {};
        vector<Sb_LightProbe> cpu_probes;
        string                last_file_path;
        unique_ptr<RHI_Buffer> gpu_probe_buffer;
        unique_ptr<RHI_Buffer> gpu_grid_buffer;
        subscription_handle    world_unload_handle = 0;

        void ensure_gpu_buffers_locked()
        {
            if (!gpu_grid_buffer)
            {
                const Sb_LightProbeGrid empty_grid = {};
                gpu_grid_buffer = make_unique<RHI_Buffer>(
                    RHI_Buffer_Type::Storage,
                    sizeof(Sb_LightProbeGrid),
                    1u,
                    &empty_grid,
                    false,
                    "light_probe_grid"
                );
            }

            const uint32_t needed_probes = max(static_cast<uint32_t>(cpu_probes.size()), 1u);
            if (!gpu_probe_buffer || gpu_probe_buffer->GetElementCount() < needed_probes)
            {
                const Sb_LightProbe empty_probe = {};
                gpu_probe_buffer = make_unique<RHI_Buffer>(
                    RHI_Buffer_Type::Storage,
                    sizeof(Sb_LightProbe),
                    needed_probes,
                    needed_probes == 1u && cpu_probes.empty() ? &empty_probe : nullptr,
                    false,
                    "light_probes"
                );
            }
        }

        void upload_locked()
        {
            ensure_gpu_buffers_locked();

            if (gpu_grid_buffer && gpu_grid_buffer->GetRhiResource())
            {
                gpu_grid_buffer->UploadSubRegion(&cpu_grid, 0, sizeof(Sb_LightProbeGrid));
            }
            if (!cpu_probes.empty() && gpu_probe_buffer && gpu_probe_buffer->GetRhiResource())
            {
                gpu_probe_buffer->UploadSubRegion(cpu_probes.data(), 0, static_cast<uint64_t>(cpu_probes.size()) * sizeof(Sb_LightProbe));
            }
        }
    }

    void LightProbeManager::Initialize()
    {
        {
            lock_guard<mutex> lock(probe_mutex);
            cpu_grid = {};
            cpu_probes.clear();
            last_file_path.clear();
            ensure_gpu_buffers_locked();
        }

        if (world_unload_handle == 0)
        {
            world_unload_handle = SP_SUBSCRIBE_TO_EVENT(EventType::WorldUnloading, SP_EVENT_HANDLER_STATIC(Clear));
        }
    }

    void LightProbeManager::Shutdown()
    {
        if (world_unload_handle != 0)
        {
            SP_UNSUBSCRIBE_FROM_EVENT(EventType::WorldUnloading, world_unload_handle);
            world_unload_handle = 0;
        }

        lock_guard<mutex> lock(probe_mutex);
        gpu_probe_buffer.reset();
        gpu_grid_buffer.reset();
        cpu_probes.clear();
        cpu_grid = {};
        last_file_path.clear();
    }

    void LightProbeManager::SetProbeData(const Sb_LightProbeGrid& grid, vector<Sb_LightProbe>&& probes)
    {
        lock_guard<mutex> lock(probe_mutex);
        cpu_grid             = grid;
        cpu_probes           = move(probes);
        cpu_grid.probe_count = static_cast<uint32_t>(cpu_probes.size());
        upload_locked();
    }

    void LightProbeManager::Clear()
    {
        {
            lock_guard<mutex> lock(probe_mutex);
            cpu_grid = {};
            cpu_probes.clear();
            if (gpu_grid_buffer || gpu_probe_buffer)
            {
                upload_locked();
            }
        }
        GeometryBuffer::ClearVertexBakedLighting();
    }

    bool LightProbeManager::HasValidProbes()
    {
        lock_guard<mutex> lock(probe_mutex);
        return cpu_grid.probe_count > 0u && cpu_grid.bounds_min_spacing.w > 0.0f && !cpu_probes.empty();
    }

    RHI_Buffer* LightProbeManager::GetProbeBuffer()
    {
        lock_guard<mutex> lock(probe_mutex);
        ensure_gpu_buffers_locked();
        return gpu_probe_buffer.get();
    }

    RHI_Buffer* LightProbeManager::GetGridBuffer()
    {
        lock_guard<mutex> lock(probe_mutex);
        ensure_gpu_buffers_locked();
        return gpu_grid_buffer.get();
    }

    const Sb_LightProbeGrid& LightProbeManager::GetGridInfo()
    {
        return cpu_grid;
    }

    uint32_t LightProbeManager::GetProbeCount()
    {
        lock_guard<mutex> lock(probe_mutex);
        return static_cast<uint32_t>(cpu_probes.size());
    }

    const string& LightProbeManager::GetLastFilePath()
    {
        return last_file_path;
    }

    bool LightProbeManager::SaveBakeFile(const string& file_path, const vector<BakedVertexRange>& vertex_ranges)
    {
        if (file_path.empty())
        {
            return false;
        }

        const string dir = FileSystem::GetDirectoryFromFilePath(file_path);
        if (!dir.empty() && !FileSystem::Exists(dir))
        {
            FileSystem::CreateDirectory_(dir);
        }

        ofstream out(file_path, ios::binary | ios::trunc);
        if (!out.is_open())
        {
            SP_LOG_ERROR("LightProbeManager: Failed to open '%s' for writing", file_path.c_str());
            return false;
        }

        lock_guard<mutex> lock(probe_mutex);
        const uint32_t probe_count = static_cast<uint32_t>(cpu_probes.size());
        const uint32_t range_count = static_cast<uint32_t>(vertex_ranges.size());

        out.write(reinterpret_cast<const char*>(&spbk_magic), sizeof(spbk_magic));
        out.write(reinterpret_cast<const char*>(&spbk_version), sizeof(spbk_version));
        out.write(reinterpret_cast<const char*>(&cpu_grid), sizeof(cpu_grid));
        out.write(reinterpret_cast<const char*>(&probe_count), sizeof(probe_count));
        out.write(reinterpret_cast<const char*>(&range_count), sizeof(range_count));

        if (probe_count > 0)
        {
            out.write(reinterpret_cast<const char*>(cpu_probes.data()), static_cast<streamsize>(probe_count) * sizeof(Sb_LightProbe));
        }

        for (const BakedVertexRange& range : vertex_ranges)
        {
            const uint32_t v_count = static_cast<uint32_t>(range.packed_data.size());
            out.write(reinterpret_cast<const char*>(&range.entity_id), sizeof(range.entity_id));
            out.write(reinterpret_cast<const char*>(&range.vertex_offset), sizeof(range.vertex_offset));
            out.write(reinterpret_cast<const char*>(&v_count), sizeof(v_count));
            if (v_count > 0)
            {
                out.write(reinterpret_cast<const char*>(range.packed_data.data()), static_cast<streamsize>(v_count) * sizeof(uint32_t));
            }
        }

        if (!out.good())
        {
            SP_LOG_ERROR("LightProbeManager: I/O error writing '%s'", file_path.c_str());
            return false;
        }

        last_file_path = file_path;
        SP_LOG_INFO("Saved baked lighting cache: '%s' (%u probes, %u mesh vertex ranges)", file_path.c_str(), probe_count, range_count);
        return true;
    }

    bool LightProbeManager::LoadBakeFile(const string& file_path, vector<BakedVertexRange>* out_ranges)
    {
        ifstream in(file_path, ios::binary);
        if (!in.is_open())
        {
            SP_LOG_ERROR("LightProbeManager: Failed to open '%s' for reading", file_path.c_str());
            return false;
        }

        uint32_t magic = 0, version = 0;
        Sb_LightProbeGrid grid = {};
        uint32_t probe_count = 0, range_count = 0;

        in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
        in.read(reinterpret_cast<char*>(&version), sizeof(version));
        in.read(reinterpret_cast<char*>(&grid), sizeof(grid));
        in.read(reinterpret_cast<char*>(&probe_count), sizeof(probe_count));
        in.read(reinterpret_cast<char*>(&range_count), sizeof(range_count));

        if (!in.good() || magic != spbk_magic || version != spbk_version || probe_count > 1048576u || range_count > 1048576u)
        {
            SP_LOG_ERROR("LightProbeManager: Invalid bake header in '%s'", file_path.c_str());
            return false;
        }

        vector<Sb_LightProbe> probes(probe_count);
        if (probe_count > 0)
        {
            in.read(reinterpret_cast<char*>(probes.data()), static_cast<streamsize>(probe_count) * sizeof(Sb_LightProbe));
        }

        vector<BakedVertexRange> ranges(range_count);
        const uint32_t resident_v_count = GeometryBuffer::GetVertexCount();
        uint32_t applied_vertices = 0;

        for (uint32_t i = 0; i < range_count; ++i)
        {
            BakedVertexRange& range = ranges[i];
            uint32_t v_count = 0;
            in.read(reinterpret_cast<char*>(&range.entity_id), sizeof(range.entity_id));
            in.read(reinterpret_cast<char*>(&range.vertex_offset), sizeof(range.vertex_offset));
            in.read(reinterpret_cast<char*>(&v_count), sizeof(v_count));
            if (!in.good() || v_count > 16777216u)
            {
                SP_LOG_ERROR("LightProbeManager: Corrupt vertex range in '%s'", file_path.c_str());
                return false;
            }
            range.packed_data.resize(v_count);
            if (v_count > 0)
            {
                in.read(reinterpret_cast<char*>(range.packed_data.data()), static_cast<streamsize>(v_count) * sizeof(uint32_t));
                if (range.vertex_offset + v_count <= resident_v_count)
                {
                    GeometryBuffer::UpdateVertexBakedLighting(range.packed_data.data(), range.vertex_offset, v_count);
                    applied_vertices += v_count;
                }
            }
        }

        if (!in.good())
        {
            SP_LOG_ERROR("LightProbeManager: Truncated bake file '%s'", file_path.c_str());
            return false;
        }

        SetProbeData(grid, move(probes));
        last_file_path = file_path;
        if (out_ranges)
        {
            *out_ranges = move(ranges);
        }

        SP_LOG_INFO("Loaded baked lighting cache: '%s' (%u probes, %u vertex AO values applied)", file_path.c_str(), probe_count, applied_vertices);
        return true;
    }
}
