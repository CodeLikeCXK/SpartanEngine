# SpartanEngine 8cx Gen 3 低配化方案修改意见（整合版）

> 目标设备：Snapdragon 8cx Gen 3 同级（Adreno 690 / Windows ARM64 / D3D12 SM 6.2）。
> 性能目标：Zorah 级大场景 540p30；激烈 Character Action 720p60。
> 说明：原方案的整体技术选型（ARM64 原生构建 + SM 6.2 + 非 MS Visibility Buffer + 烘焙顶点 AO/BentNormal + 探针 GI + 静态阴影缓存 + 显存裁剪）基本合理；本文档是对原方案各模块的代码级修正与整合，尤其是模块六改为 **统一 Bake Core + 编辑器入口 + Headless CLI**。

---

## 0. 总体结论

1. **方向正确，但原方案不能按文本直接实施**：存在若干与当前代码不符的事实错误、被低估的工作量，以及会破坏现有功能的跳过/降格式改动。
2. **必须最先跑通的是平台与 RHI 基线**：ARM64 构建、SM 6.2 着色器目标、能力门控、Legacy Barriers、非 RT/非 MS 回退路径。没有基线数据前，不应投入完整的探针运行时和本地 GPU 烘焙。
3. **模块五、六不是 540p30/720p60 的前置条件**。模块六优先做成“离线/Headless 可产出资产”的工具链；8cx 本地烘焙作为可选开发/迭代能力，先保证功耗、内存和 TDR 安全。
4. **建议按阶段推进**：阶段 0 平台 + 基线 → 阶段 1 非 MS Visibility Buffer → 阶段 2 顶点光照 + 探针运行时 + 烘焙 CLI → 阶段 3 可选优化（GPU 蒙皮、静态阴影缓存、Post Uber、进程内 Preview 烘焙等）。

---

## 1. 模块一：Windows ARM64 构建链与平台层修改意见

### 1.1 已经存在或判断正确的部分

- `source/math/Intrinsics.h:12-16` **已经有** `_M_ARM64` / `__aarch64__` 分支并引入 `sse2neon.h`；需要补的是 `tools/premake.lua` 的 include dir 和 `/WX` 警告屏蔽，不是从头添加。
- `source/math/Simd.h:15` 的 `#if !defined(__AVX2__) && !defined(__aarch64__)` 确实漏了 MSVC 的 `_M_ARM64`，需加入。
- `source/editor/imgui/source/imgui_internal.h:62` 已经排除 `_M_ARM64`，ImGui SSE 不是问题。
- `third_party/sse2neon/sse2neon.h:2509-2516` 的 `_mm_setcsr` 明确只支持改舍入模式（FIXME），确实不会置 FTZ；原方案的 FTZ 问题判断正确。

### 1.2 构建与配置修正

- `tools/premake.lua`：
  - 不要在现有 `filter { "system:windows" }` 里简单追加 ARM64，而是参数化 `--arch=arm64` 或生成独立平台配置；
  - ARM64 下去掉 `/arch:AVX2`（`:244`）和 x86 专用选项（如 `/Oy-` 在 `:219`，应以 MSVC ARM64 是否接受为准）；
  - `architecture "ARM64"`、`platforms` 和 `preferredtoolarchitecture` 要匹配 Premake/VS 生成器；
  - `LIBRARY_DIR` 指向 `../third_party/libraries/windows_arm64`；
  - 加入 `includedirs { "../third_party/sse2neon" }`；
  - Windows 下 recast 源码直接编入工程：`third_party/recast/**.cpp`（当前 `:310-312` 只在非 Windows 编）；
  - **meshoptimizer 路径修正**：源码实际在 `third_party/meshoptimizer/meshoptimizer/*.cpp`，不是 `third_party/meshoptimizer/*.cpp`；
  - 剔除 `libxess`、`nvsdk_ngx_*`、`steam_api64`、`NRD/NRI` 及对应 `/DELAYLOAD`；注意 `link_windows_libraries` 对 webgpu/d3d12 分支分别处理；
  - 静态库统一 `/MT`、`/MTd`：在依赖脚本中对每个 CMake 项目设置 `CMAKE_MSVC_RUNTIME_LIBRARY` 并确保 `CMP0091 NEW`；部分旧项目会直接写 `/MD`，需要 patch，不能只假设 CMake 参数生效。
- `tools/setup.lua` / `generate_project_files.bat`：
  - `setup.lua:97` 的 `AGILITY_BIN_DIR` 和提取路径硬编码为 `bin/x64`，必须按 `--arch`/`PROCESSOR_ARCHITECTURE` 参数化到 `bin/arm64`；
  - 先做 **ARM64 二进制存在性验证**：Agility SDK `1.619.5` 的 NuGet 是否含 `build/native/bin/arm64/D3D12Core.dll`，DXC 的 ARM64 包是否含 `dxcompiler.dll` / `dxil.dll` / `dxcompiler.lib`；缺失/签名/加载失败时尽早报错，不要等到运行期；
  - 验证 PhysX 5.12 的 Win-ARM64 构建支持、FreeImage 3.18 的 ARM64 编译、OpenXR/SDL3/Assimp/FreeType/Lua 的 `/MT` 静态库产物；
  - 缓存/依赖 hash 要包含架构和运行时库配置，避免 x64/ARM64 产物混用。

### 1.3 平台源码修正

- `source/core/Definitions.cpp:40-60`：`_WIN32` 分支目前在 ARM64 也会编译 x64 的 `CONTEXT.Rip/Rbp/Rsp` 与 `IMAGE_FILE_MACHINE_AMD64`。增加 `#if defined(_M_ARM64)` 分支，使用 `context.Pc/Sp/Fp`（按 Windows ARM64 `CONTEXT` 字段确认）与 `IMAGE_FILE_MACHINE_ARM64`；注意 `STACKFRAME64.AddrPC/AddrFrame/AddrStack` 的 `.Offset` 赋值。
- `source/profiling/Profiler.cpp:284-293`：ARM64 读取注册表 `HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0\ProcessorNameString`；`__cpuid` 分支只保留 x86/x64。
- 次正规数刷新：
  - `source/car/CarEngineSoundSynthesis.cpp:67-76`、`CarTireSquealSynthesis.h:160-169`、`source/world/RainSoundSynthesis.h:78-80` 的 `_mm_setcsr(saved | 0x8040)` 在 sse2neon 下不会置 FTZ；
  - 修改为 `_MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON)`（sse2neon 已映射到 FPCR FZ bit24）或直接保存/恢复 `_ReadStatusReg(ARM64_FPCR)`；
  - `_controlfp_s(&old, _DN_FLUSH, _MCW_DN)` 可作为备选，但需先在 ARM64 MSVC CRT 上验证其确实映射到 FPCR.FZ、且是线程局部生效。

### 1.4 厂商 SDK 宏替换不能只改列出的文件

当前 `SP_ENABLE_*` 并不存在；把 `#ifdef _WIN32` 换成宏后，必须保证所有调用点在宏关闭时仍能编译/链接：

- `source/rhi/d3d12/D3D12_VendorTechnology.cpp` 顶部无条件 `#include "NRD.h"`、`#include "nvsdk_ngx.h"`，整个文件同时实现 DLSS/XeSS/NRD，需要按 `SP_ENABLE_DLSS/XESS/NRD` 分段 guard，或提供返回 false/0 的 stub；
- 未在 guard 中的调用点至少包括：
  - `source/rendering/Renderer_Passes_Lighting.cpp:354,592,1504` 调用 `NRD_Dispatch`；
  - `source/rendering/Renderer_Passes_Post.cpp:641,696,711` 调用 DLSS/XeSS；
  - `source/rendering/Renderer.cpp:1437,3234,3360,3365,9389` 调用 DLSS/XeSS/NRD；
  - `source/editor/GeneralWindows.cpp:374-388` 直接调用 `xessGetVersion`；
  - `source/core/Engine.cpp:154`、`source/steam/Steam.cpp` 的 Steam 调用；
- 建议为所有 `RHI_VendorTechnology::*` 提供 `SP_ENABLE_*=0` 的完整 stub，调用点尽量不加宏，减少维护分叉；
- FFX 的 frame generation DLL 是运行期 `LoadLibraryW("amd_fidelityfx_dx12.dll")`（`D3D12_FrameGeneration.cpp:76`），缺失时应正常禁用；CAS/SPD 是 HLSL 编译，不依赖该 DLL。移除 DLL staging 时要确认 UI 和 `RHI_FrameGeneration::IsSupported()` 的提示路径正常。

---

## 2. 模块二：D3D12 SM 6.2、Legacy Barriers 与 RenderPass 修改意见

### 2.1 着色器目标与能力门控（这部分原方案是对的）

- `source/rhi/RHI_Shader.cpp:488-503` 将所有着色器目标硬编码为 `*_6_8`，`D3D12_BlitGraphics.cpp:135-137` 硬编码 `vs_6_6/ps_6_6`。需要新增 D3D12 专用 profile 选择：
  - 按 `d3d12_caps::GetHighestShaderModel()` 映射到 `vs_6_2/hs_6_2/ds_6_2/ps_6_2/cs_6_2`（RT/mesh shader 仍按能力门控）；
  - Blit 同步降到 `6_2`；
  - `RHI_DirectXShaderCompiler` 的缓存 hash 已包含 `arguments`（含 `-T`），不会复用 SM6.8 的旧缓存，但需确认所有 shader 在 6.2 目标下能通过编译（RT 相关由 `rt_only` 跳过，mesh 相关由 `ms_only` 跳过；`SV_StartInstanceLocation` 在 D3D12 宏关闭时不出现；SM6.2 不支持的 `RayQuery` 等路径必须由 `RAY_TRACING_ENABLED` 门控）。
- `D3D12_Device.cpp:834`：`ray_tracing` 需改为 `RaytracingTier >= D3D12_RAYTRACING_TIER_1_1 && highest_shader_model >= D3D_SHADER_MODEL_6_5`（引擎 DXR 路径使用 DXR 1.1 / state object / RayQuery）。
- `:862`：`mesh_shaders` 需同时要求 `MeshShaderTier >= TIER_1 && highest_shader_model >= D3D_SHADER_MODEL_6_5`。
- `:859`：`xess` 应同时受 `SP_ENABLE_XESS` 与厂商/SDK 条件门控；`dlss` 受 `SP_ENABLE_DLSS` 门控；ARM64 下强制 false，避免默认 CVar 和 shader 表选择不可用路径。
- 补充查询 `D3D12_FEATURE_DATA_D3D12_OPTIONS1`（`WaveLaneCountMin/Max`、`WaveOps`）与 `D3D12_OPTIONS3`（`BarycentricsSupported`），记录到 `RHI_DeviceCaps`。注意 `tbdr_architecture` 只作为启发式，不能替代实测。

### 2.2 `ID3D12Device10` 与 Enhanced Barriers 不是同一件事

原方案要把 `RHI_Context::device` 降为 `ID3D12Device4*`，并让 `device10` 仅在 `IsEnhancedBarriersSupported()` 时非空。这是错误耦合：

- `ID3D12Device10` 是运行时接口版本；`EnhancedBarriersSupported` 是 `D3D12_FEATURE_D3D12_OPTIONS12` 里的硬件/驱动特性。只要加载了新版 Agility SDK runtime，即使硬件不支持 enhanced barriers，设备仍可能支持 `ID3D12Device10` 接口。
- “FL 12_1 必有”错误：引擎实际用 `D3D_FEATURE_LEVEL_12_0` 创建设备（`D3D12_Device.cpp:792`）；`ID3D12Device4` 也不对应 FL 12.1。
- 如果真把 `RHI_Context::device` 降成 `ID3D12Device4*`，以下代码会编译失败或运行错误：
  - `D3D12_Texture.cpp:384,398` 的 `GetCopyableFootprints1` 是 `ID3D12Device8` 方法；
  - `D3D12_Pipeline.cpp:904` 的 `CreateStateObject` 是 `ID3D12Device5` 方法；
  - `D3D12_AccelerationStructure.cpp` 多处 DXR 方法均为 Device5 方法（即使运行时禁用 RT，这些文件仍参与 D3D12 编译）；
  - 命令列表在 `D3D12_CommandList.cpp:973,1596,1893,2259,3674` 等直接 `static_cast<ID3D12GraphicsCommandList7*>`，其中 `RSSetShadingRateImage` 等方法不在 List4；需要 `QueryInterface` 或把后端拆成不同接口辅助函数。
- `CreateCommittedResource3` 调用点不止原方案列的 3 处：
  - `D3D12_Buffer.cpp:132,151`
  - `D3D12_Texture.cpp:304`
  - `D3D12_CommandList.cpp:1120`
  - **`D3D12_CommandList.cpp:4143`（readback scratch）漏了**
  - **`D3D12_Device.cpp:2042`（staging pool）漏了**
  - `D3D12_AccelerationStructure.cpp:67,126,183,200`（RT 禁用时可编译隔离，但需处理）
- `CreateCommittedResource3` 支持 castable formats、`D3D12_RESOURCE_DESC1`，legacy `CreateCommittedResource` 没有这些参数；回退时要确认没有依赖 `RelaxedFormatCasting` / castable format view 的纹理路径。

**修正建议**：接口版本与特性开关分离。保留 `ID3D12Device*` 基础指针并按需 QI 到 Device5/8/10；仅当 `D3D12CreateDevice(..., IID_ID3D12Device10)` 失败（旧 in-box runtime）时回退到 Device8/Device4。`EnhancedBarriersSupported` 只决定 barrier 后端，不决定 `device10` 是否存在。

### 2.3 Legacy Barriers 回退是大型 RHI 改造，不是四个映射函数

原方案的 `SetResourceState/GetResourceState/LayoutToResourceState/AccessToResourceState` 太简化：

- `D3D12_CommandList.cpp:46-221` 的全局 `d3d12_state` 每个资源只存一个 layout；每命令列表的 `per_subresource` 仅在录制期存在，且 `commit_states_to_global`（`:1002-1029`）会把不同 subresource layout 收拢到 subresource 0 的 layout；
- 引擎大量依赖 queue-common layout：`GENERIC_READ` / `DIRECT_QUEUE_GENERIC_READ` 配合 `RHI_Texture_ConcurrentSharing` 和 async compute（`Renderer.cpp`、`Renderer_Resources.cpp` 中大量纹理）。Legacy 跨队列共享通常要求 `COMMON` 或显式队列兼容状态，compute queue 不支持 `PIXEL_SHADER_RESOURCE` 等状态；
- `D3D12_GLOBAL_BARRIER` 在 legacy 中没有等价物，只能用全局 UAV barrier 部分模拟；`D3D12_BARRIER_ACCESS` 位掩码映射到 legacy `D3D12_RESOURCE_STATES` 有损；
- enhanced barrier 的 `D3D12_BARRIER_SUBRESOURCE_RANGE` 是 mip/slice 语义，legacy `Transition` 是线性 subresource 索引；
- barrier 提交/状态更新发生在录制期，多命令列表/多队列并行时需要和 fence/timeline 提交顺序对齐。

**修正建议**：

1. 接受 legacy 模式是单独后端，而不是 enhanced barrier 的薄包装；
2. 第一阶段用**粗粒度策略**保证正确和可测：
   - 尽量保持 `COMMON` 状态，在 pass 边界显式 transition；
   - legacy 模式下先关闭/串行化跨队列 async compute，避免 queue-common 语义缺失；
   - 使用每命令队列的状态跟踪与合批，不追求逐 access 位精确模拟；
3. 全量开启 D3D12 debug layer 验证资源状态，并测量 legacy transition 带来的额外同步开销；
4. 如果 8cx 上 `D3D12_OPTIONS12.EnhancedBarriersSupported == false`，优先验证“粗粒度 legacy 能否跑通”而不是先写复杂的映射表。

### 2.4 BeginRenderPass 改造注意事项

- `RenderPassBegin()`（`D3D12_CommandList.cpp:1690-1913`）当前依赖延迟 barrier flush：非清除 pass 把 RTV/DSV/VRS 的 transition 留到首次 draw 再 flush（`:1833-1838`）。`BeginRenderPass` 要求进入前状态已就绪，需要调整 flush 时机，不能直接替换 `OMSetRenderTargets`；
- 当前存在大量 `m_load_color_render_targets` / `m_load_depth_render_target` 的“保留上一 pass 内容”语义；映射到 BEGINNING `PRESERVE / CLEAR / DISCARD` 与 ENDING `PRESERVE / DISCARD` 时必须严格区分 `rhi_color_load`、`rhi_color_dont_care`、`clear_color`；
- `ClearTexture`（UAV clear）、`EarlyDepthStencil`、multiview、swapchain RTV 等路径要纳入；
- `RHI_PipelineState` 新增 `color_discard_end_mask/depth_discard_end` 后必须更新 `GetHash`/比较运算符，否则 PSO 缓存键冲突；
- **GMEM 收益未验证**：Adreno 是 TBDR，但 Windows D3D12 UMD 是否通过 `BeginRenderPass` 把 load/store 真正映射到 GMEM 的 on-chip tile 合并，必须用实机 GPU 计数器/Profiler 验证。且引擎的 G-buffer、visibility buffer、depth 后续都被 compute resolve/lighting 读取，能以 ENDING_DISCARD 丢弃的瞬态附件有限。

### 2.5 Wave64/128 审计的修正

- 原方案说“所有 `WaveActiveBallot` 都截断为单 uint32_t”不准确：
  - `data/shaders/instance_cull.hlsl:314-356` 已按 `WaveGetLaneCount()` 分 32/64/其它路径，64 分支使用完整 `uint4`；
  - `instance_cull.hlsl:441-457` 使用 `.xy` 覆盖 64 lane；
  - `common_vertex_processing.hlsl:518-521` 使用 `uint4 active[word]`，3 号 word 可覆盖 128 lane。
- 真正应检查的是小工作组（1/8/124 线程）和 wave 依赖；注入 `SP_WAVE_MIN_64` 宏本身没有任何效果，除非所有 related HLSL 使用该宏改 `numthreads`，而改 `numthreads` 还必须同步修改 CPU 端 dispatch group 数；不要盲目把所有 compute 改成 8×8。

---

## 3. 模块三：非 MS Visibility Buffer + 顶点 AO/BentNormal 修改意见

### 3.1 可行性与基础

- 引擎已有 `visible_triangles`、`indirect_cull_triangle.hlsl`、`depth_prepass_indirect_v`、`bind_visible_triangle_geometry` 等非 MS 回退路径，复用合理；
- `Renderer_Resources.cpp:1763-1770` 的 8 个 visibility shader 目前 `ms_only=true`，改为 false 并调整 `use_visibility_buffer()`（`Renderer_Passes_Geometry.cpp:257-292`）的 required shader 列表是正确方向；
- 24B 顶点布局、`GeometryPage` 等基础判断正确。`Sb_MeshletBounds` 为 24 字节，512→32 节省 480×24=11,520B=11.25 KiB，加 6 KiB 顶点光照流，净省约 5.25 KiB/页（原文 11.5/5.5 为取整误差）。32 个 slot 在 512 三角形/64 顶点 meshlet 正常拓扑下（约 ≤25 个 meshlet）够用，但要在 `GeometryPage::Decode` 和构建处强制校验 `meshlets.size() <= 32`。

### 3.2 必须补齐的接口细节

1. **PS 输入签名不能同时匹配 mesh 与 VS 路径**
   - `depth_prepass.hlsl:19-24` 的 `visibility_opaque_p` 通过 `SV_PrimitiveID` 接收 vis_id；mesh 路径由 `meshlet_mesh_depth.hlsl:175-176` 把 `vis_id` 写到 `SV_PrimitiveID` primitive attribute；
   - 非 MS 路径方案新增 `nointerpolation uint vis_id : TEXCOORD5`，同一个 PS 无法同时匹配两种 VS/MS 输出签名；
   - 必须为 VS 路径建立独立 PS 变体（或用宏/不同文件），并保证 `nointerpolation` 匹配。

2. **Impostor 非 MS 路径缺少间接参数生成**
   - `impostor_mesh.hlsl` 是 64 线程 mesh shader，按 16 quad/group 展开，`VIS_FLAG_IMPOSTOR | (list_base + first_quad + q)`；
   - 新增 `impostor_indirect.hlsl` 只写 VS 不够，还要生成 `DrawIndirect` 所需的 args（当前 `Pass_Cull` 仅在 `use_mesh_shaders()` 时传 `max_impostors`，`Renderer_Passes_Geometry.cpp:1582`）；
   - 非 MS VS 的 clip-space 顶点、UV、lod fade、alpha 必须与 `visibility_resolve.hlsl` 从 draw record 重建的几何严格一致，否则 depth 与 resolve 不一致。

3. **visible_triangles 容量与帧槽**
   - `renderer_frame_resource_count = 2 视图 × 4 = 8`（`Renderer_Definitions.h:85-88`）；
   - 非 MS 路径在 `Pass_IndirectCull_Meshlets` 对每个使用的帧槽增长到 16M（主视图 4 槽 × 64 MiB = **256 MiB**），次视图降为 8M（最多再加 128 MiB）；
   - 缩到 2M（每半区 1M）在密集植被/大场景可能溢出，`indirect_cull_triangle.hlsl:164-173` 只是 clamp 静默丢三角形；
   - 修改建议：动态/世界预算 2M–4M 可配置，增加 overflow 计数与日志/Profiler telemetry；不要只全局写死 2M。

### 3.3 G-Buffer 没有 BentNormal 通道（关键阻塞）

- `common.hlsl:1026-1096`：`gbuffer_normal` 32 位全满（12+12 bit oct normal + 8 bit material index low），`gbuffer_material` 32 位全满（roughness 8 + paint 8 + occlusion 6 + metal 4 + material index high 6）；
- `common_structs.hlsl:158-185` 的 `Surface::Build`：`occlusion` 来自 material 的 6-bit 字段（带 dither）再与 SSAO 取 min；`bent_normal` 只来自 `tex_ssao`，否则等于几何法线；
- 因此“把顶点 AO/BentNormal 写入 G-Buffer”在当前布局下没有位置放 BentNormal。必须二选一并纳入方案：
  - 新增 G-Buffer 目标/扩大格式（如额外 R16G16 或复用某个通道），增加带宽；
  - 或改造 SSAO 输出/在 lighting 前单独存储顶点 AO/BentNormal（例如占用或替换 SSAO 纹理，并定义与屏幕空间 AO/GTAO 的合成公式，避免双重遮蔽）；
- 6-bit occlusion 的精度与 temporal dither 特性要评估；`min(tex_ao, local_ao * world_ao)` 的双重遮蔽也需美术验证。

### 3.4 LOD、流式页、缓存与实例化缺口

- `meshopt_simplifyWithAttributes` 不止 `Mesh.cpp:2431-2462` 一处：
  - `Mesh.cpp:1571` 页面细化 LOD 仍使用 5 属性 `{uv.x,uv.y,n.x,n.y,n.z}`；
  - `GeometryProcessing.cpp:129,159` 的 simplify 只有 UV 2 属性；
  - 只改 `AddVirtualGeometry` 会丢失页面细化 LOD 的 AO/BentNormal 保留。
- 页面构建会执行 `meshopt_optimizeVertexFetch` 重排顶点，`ReadGeometry` 还会做页边界焊接；sidecar `vertex_lighting` 数组必须同步做相同重排/插值焊接，否则光照流与顶点错位。
- `GeometryPage::Decode` 当前校验 `meshlets.size() > max_triangles`，需扩展 `vertex_lighting` 解码和校验，并收紧到 `<= 32`。
- 池预留/容量提示修改点：`GeometryBuffer.cpp:713,723,967-974,1469` 和 `geometry_capacity` 缓存 key/version；不要把旧缓存 hint 套到新布局。
- `GeneratedCache` 的 encode/decode 增加 `vertex_lighting` 后，要 bump 对应 cache schema/recipe/version，否则旧缓存解码失败或加载陈旧数据。
- 世界 AO 放在 `Render::m_world_vertex_lighting_offset` 对合并实例化网格不成立：`RenderSceneData` 有 `instances` 向量（`Render.h:60-80`），一个 Render 可包含大量实例（森林、岩石）；需要 per-instance offset 或把世界 AO 放进 instance/packed 数据。
- 蒙皮网格的局部空间 BentNormal 烘在 bind pose，不随骨骼变形；手臂抬起后 GI 方向错误。蒙皮网格需在 GPU skinning 中同步变换 BentNormal，或者禁用/单独处理；不能和静态网格共用同一假设。
- 草、Impostor、地形等路径没有 sidecar 顶点流；需要定义跳过或独立处理策略。
- 顶点光照 buffer 的绑定设计缺失：D3D12 bindless buffer 表只有 16 槽（`D3D12_Device.cpp:371`）且已接近用满；需要选新增 bindless 槽（并同步修改 D3D12/Vulkan/Metal/WebGPU root signature/descriptor 布局）或每 pass 显式 SRV 绑定。
- `DrawData` 增加 `vertex_lighting_offset` 需同步修改所有 CPU fill 点（`Renderer.cpp` 的 `fill_draw_data` 及 shadow/indirect 路径），并更新任何固定大小/哈希假设。

### 3.5 大三角形细分

`subdivide_large_triangles(max_world_edge=0.75m)` 会使大型地板/墙面三角形按网格平方增长，可能显著增大 Zorah 级场景几何预算。建议只对需要顶点 AO 的接收体执行，并纳入几何缓存版本；或改为烘焙阶段按需细分/采样，避免运行时/流式几何膨胀。

---

## 4. 模块四：720p60 带宽瘦身、GPU 蒙皮、静态阴影与物理修改意见

### 4.1 内存数字修正：最大项被漏掉

原方案称“跳过 RadianceCache/Restir*/GeometryInfo 可立省 ~700 MiB”，与代码不符：

| 缓冲 | 实际大小 |
|---|---|
| `GeometryInfo` | `sizeof(Sb_GeometryInfo) * 65536` ≈ 152B × 65536 ≈ **9.5 MiB** |
| `RadianceCache` | `(1<<19)*6*4` = **12 MiB** |
| `RestirLightTiles` | 128K × 36B ≈ **4.5 MiB** |
| `RestirEnvironmentCdf` | 512 × 1025 × 8B ≈ **4 MiB** |
| `RestirPairing` | 161,516 × 4B ≈ **0.6 MiB** |
| `RestirInstanceRemap/PoolRemap` | < 1 MiB |
| `EmissiveTriangles` 初始 | ~1.5 MiB |

合计仅约 **33 MiB**。RT 纹理在 `rt_supported=false` 时 `create_lighting_buffers()` 已把 reflections/ray_traced_shadows 做成 1×1，NRD 目标只在 `rt_supported` 创建，ReSTIR 纹理还受 `r.restir_pt`（默认 0）和 `can_trace` 门控。

真正的大项是：

| 实际大项 | 当前大小 |
|---|---|
| **`shadow_atlas` 8192² D32_Float** | **256 MiB**（`Renderer_Definitions.h:160`、`Renderer_Resources.cpp:1303-1306`） |
| visible_triangles（非 MS 路径，主视图 4 槽 + 次视图槽） | 256 MiB + 最多 128 MiB |
| GrassBladeState + GrassInstances | ~161 MiB（`shared_buffers.h:1356` + `Renderer_Resources.cpp:511-545`） |
| Fog 3D volumes | 约 **117 MiB**（128×72×128；原方案 108 MiB 略少算） |
| Ocean | ~72–77 MiB |
| DrawData/AABBs 等 8 个 frame resource | DrawData 约 300B × 32768 × 8 ≈ **80 MiB 量级**，AABBs 另算 |
| 720p G-buffer/RT 全家桶 | 约 100–150 MiB |

**修改建议**：

- `r.shadow_atlas_resolution` 默认 2048 是收益最大的改动之一（256→16 MiB），必须同步更新 `Renderer.cpp:2690+` 的 shadow_set hash、`UpdateShadowAtlas` 打包和 `Light::UpdateViewMatrix` 的 texel snap；同时考虑格式从 D32_Float 降到 D16_UNORM 的精度/格式支持/比较采样验证；
- 如果加静态阴影缓存再用第二张 atlas，必须同时缩小原 atlas，否则内存反增；
- 减少 8 个 frame resource 的 DrawData/AABB 预分配或让次视图槽懒分配；
- Toaster 下不要只“没草才省 161 MiB”，有草场景也要下调 `GRASS_BLADE_STATE_CAPACITY` / scatter 数量和 `renderer_max_gpu_scatter_per_lod`；
- CarRain/CarDirt 当前是 4×4 占位、有车才放大（`Renderer_Resources.cpp:1400-1402`），这部分收益已经被现状部分覆盖。

### 4.2 Lazy Allocation 的绑定与分配点

`create_clouds()`、`create_wind()`、`create_ocean()`、fog 创建目前在 `CreateRenderTargets`/`CreateBuffers` 中无条件执行（`Renderer_Resources.cpp:1438-1489`）。要真正省内存：

- 条件跳过资源创建；
- 修改所有无条件绑定这些资源的 pass：
  - `Pass_Light` 绑 `cloud_shadow`（`Renderer_Passes_Lighting.cpp:1978`）；
  - `Pass_Fog` 绑 `cloud_shadow` 与 fog volumes（`:1886`）；
  - `Pass_Reflections_Apply` 绑定 5 张 fog 纹理（`:98-102`）；
  - `Pass_Reflections_Shade` 绑定 fog 纹理（`:257-261`）；
  - `Pass_Fog_Composite` 绑定全部 fog 纹理（`:1960-1964`）；
- 为缺失资源提供 dummy/白/黑纹理回退；
- 处理编辑器运行时增删 Water/Grass 组件后的动态分配/重建；
- `r.toaster_mode` 应在 `Renderer::Initialize`/`CreateRenderTargets` 之前生效，不要先分配再释放。

### 4.3 `gbuffer_velocity` 降为 RG16F 破坏 TAAU/运动模糊

`Renderer_Resources.cpp:1207-1208` 注释已明确：
- `xy` = NDC velocity；
- `z` = radial motion blur mask；
- `w` = signed previous surface depth。

使用点：
- `taau.hlsl:332-334,390` 用 `center_velocity.w` 做历史深度校验和 foliage coverage（`w < 0`）；
- `motion_blur.hlsl:271,794,1026` 使用 `.z`。

720p 下 velocity + velocity_previous 共 8B/px，降为 RG16F 两张只省约 **7.4 MiB**，却会导致 TAAU 质量下降（失去 previous depth 会走 `taau.hlsl:157` 深度重投影回退）和运动模糊功能缺失。建议保留 RGBA16F，或仅当 Toaster 明确禁用运动模糊并把 previous-depth 移入其他通道/开启 TAAU fallback 时再考虑。

### 4.4 跳过 `Pass_Reflections_Apply` / `Pass_Fog` 会破坏功能

- `Pass_Reflections_Apply` 不只做 RT 反射：
  - 绑定 fog 纹理、`frame_render_opaque` 折射源、`light_diffuse`、`gbuffer_depth_opaque_output`、`sky_sh`；
  - `reflections_apply.hlsl` 对普通不透明像素在反射为 0 时早退，但**水面/玻璃分支仍执行折射、水下散射、玻璃吸收等**；
  - “RT 与 SSR 都关就跳过”只在场景无水/玻璃时成立；若有水面/玻璃必须保留廉价路径，同时避开缺失的 fog binding。
- `Pass_Fog` 不只是体积雾：
  - 包含天空可见度、雾注入、积分和 `Pass_Fog_Composite`；
  - `Renderer_ConsoleVariables.cpp:239` 明确“baseline atmospheric scattering always remains”；
  - 跳过会移除整个大气透视/雾，还会让 `reflections_apply` 等 pass 读取未初始化/缺失的 fog 纹理；
  - 应提供廉价解析雾/大气回退，或明确 Toaster 模式关闭水/雾相关画面功能并清理所有绑定；
- “省 9.2 GB/s”需用 GPU 计数器/Profiler 实测，不要写死未验证数字。

### 4.5 Post Uber

当前后处理顺序（`Renderer_Passes_Post.cpp:357-376,384-449`）：Bloom（prefilter + 多级 downsample/upsample + blend frame）→ Tonemap → DisplayEffects（CAS → film grain → chromatic → VHS → cinematic → dither）。

- CAS 是 3×3 邻域操作且在 tonemap 之后；单次 Compute 合并 Bloom blend + Tonemap + CAS + Dither 必须做 **groupshared tile + 1px halo**，否则每线程重复 tonemap 9 次或读到未 tonemap 的邻域；
- Bloom 金字塔的多 pass 不会因合并最终 blend 消失；Post Uber 属于微优化，不应作为主要性能依据。

### 4.6 GPU 蒙皮与现有 CPU 玩法系统冲突

`Animator::FlushSkinningBatch()`（`Animator.cpp:223-318`）不只是 CPU 蒙皮后上传：

- 紧接 `StepSkinnedCloth`、`StepProceduralEyes`、`StepStrandHair`（`:255-256` 及后续）以及大量对 `m_skinned_vertices` / `m_bind_vertices` 的面部/毛发/碰撞/IK/下摆修改；
- `PublishPoseBounds`、`MarkBlasNeedsRefit`、物理/拾取/渲染绑定都依赖 CPU 顶点；
- `SkeletalMeshSection::gpu_influence_offset` 虽存在（`SkeletalMeshBinding.h:34`），全仓库未使用。

修改建议：

- 先 profile CPU 蒙皮 + 上传耗时；100k 顶点 × 24B × 60fps ≈ 144 MB/s 上传，在共享内存总带宽里不是最大头；
- 只对**无布料/眼球/发丝/胡须/程序化变形的简单背景角色**启用 GPU compute 蒙皮；复杂/主角保留 CPU 或混合；
- 若做完整 GPU 蒙皮，需额外设计：
  - per-instance 骨骼矩阵调色板、previous pose palette、double-buffer/vertex history；
  - GPU 顶点 buffer UAV 写入与 `previous_vertex_offset` 语义；
  - `owner` 物理/BLAS/picking/布料等 CPU 读取路径的替代（回读或保留 CPU 副本）；
  - 骨骼数上限/palette buffer 绑定方式。

### 4.7 静态阴影缓存

- **方向光级联是相机跟随的**：`Light.cpp:835-857` 明确 `both cascades follow the camera` 并按 atlas 宽度 texel snap。若默认 `Stationary` 并只渲染一次静态几何，相机移动后级联矩阵变化，静态阴影错位；需要世界锚定级联 + 重渲染策略，或**只对点光/聚光的固定 slice 做静态缓存**，方向光仍每帧渲染。
- 静态缓存还需要：
  - CPU 驱动和 GPU 驱动两条 shadow cull 路径（`Pass_ShadowMaps` / `Pass_ShadowMaps_GpuDriven`）拆分静态/动态 caster 列表和间接参数；
  - 第二张 atlas 在 `light.hlsl` 采样 min，但 `fog_froxel.hlsl` 的体积雾也采样 `shadow_atlas`（`Renderer_Passes_Lighting.cpp:1886`），以及 `Pass_Light`/`Pass_Reflections_Apply`/`Pass_Post` 的绑定都要同步；
  - 脏标记来源：静态 Render 移动/增删、材质变化、光源移动/强度/开关、昼夜循环、`UpdateShadowAtlas` 重排矩形等；
  - `LightMobility` 的序列化、编辑器面板、旧世界兼容；默认值应为 `Dynamic` 以免误缓存方向光；
  - `Render::IsSpatiallyDynamic()` 需要覆盖风动植被、布料、可破坏物、粒子/动画物体，漏标会残留错误阴影；
  - D16_UNORM comparison sampler 格式支持、深度 bias/精度/反向 Z 清值验证；当前是 D32_Float。

### 4.8 PhysX 与 ActionCamera

- `PhysicsSceneConfig.h:15-20` 当前强制 `eTGS` + `eENABLE_CCD`，注释说明 TGS 是为了车辆闭合悬架；`PhysicsWorld.cpp` 的 `hz = 200.0f` 是固定值；
- 建议 `p.fixed_hz`/`p.enable_ccd` 做 per-world 配置，默认保持 200Hz + CCD；只在动作关卡设为 60Hz/按 body 关闭 CCD，避免影响车辆/headless 测试和快速攻击/弹道穿透；
- `ActionCamera` 属于玩法/相机功能，建议从低配化模块中拆出独立需求，不阻塞性能改造。

---

## 5. 模块五：`LightProbeVolume` 与运行时接入修改意见

### 5.1 运行时采样成本需要重新设计

原方案每像素在 `light_image_based.hlsl` 中：

1. 遍历 16–32 个体积做 AABB 判定（含矩阵变换）；
2. 找 8 个晶格探针；
3. 每探针读 9 个 half3 SH：8 × 9 × 6B ≈ **432 B/像素**；
4. 每探针采样 `oct_distance_atlas` RG16F 双线性 4 tap：8 × 4 × 4B ≈ **128 B/像素** + Chebyshev；
5. 三线性 × 可见度 × 背面权重混合。

按 720p（约 92 万像素）60fps，仅逻辑读取约 24 GB/s（SH）+ 7 GB/s（distance），尚未计 G-buffer/光照/阴影/后处理，且是随机访问 + 大量 ALU。8cx 共享内存下风险很高。

**修改建议**：

- 优先使用**全局共享的 3D 纹理或八面体辐照度/可见度纹理**，利用硬件三线性采样，避免每像素 8×9 SH 逐个加载；
- 或使用 tetrahedral 4 权重插值代替 8 探针；
- 体积定位不要在每像素循环 32 个体积：用 GPU 预构建的 3D 查找表/粗网格/cluster/bounds 索引；
- 环境漫反射可半分辨率或降频更新；可见度 Chebyshev 可按质量档位关闭/简化；
- 先在 8cx 上做 microbenchmark，确认 720p60 下 IBL pass 实际耗时再决定完整 DDGI 规格。

### 5.2 每体积资源与共享结构的矛盾

`LightProbeVolume` 类设计每个体积持有独立的：
- `m_sh_buffer`（RHI_Buffer）
- `m_oct_distance_atlas`（RHI_Texture）
- `m_reflection_cubemap`（RHI_Texture）

但 `Sb_ProbeVolumeInfo` 使用 `sh_buffer_offset`、`oct_atlas_rect`、`reflection_index`，暗示全局拼接 buffer/atlas。必须统一：

- 若每体积独立资源：需要 bindless 索引访问不同 buffer/texture，但 D3D12 bindless buffer 表只有 16 个槽（`D3D12_Device.cpp:371`），放不下 16–32 个体积；
- 若全局拼接：`LightProbeVolume` 不应各自持有独立 buffer，应统一向全局 SH buffer / distance atlas / reflection cubemap 数组分配子区间，并处理重分配、流式、烘焙写回；
- cubemap 的绑定方式（TextureCube 数组/bindless 索引/root 参数）必须明确；
- 这会牵动 D3D12/Vulkan/Metal/WebGPU 的描述符布局和 root signature，不能只在 shader 里新增结构体。

### 5.3 G-Buffer / Surface 依赖

模块五依赖模块三的 `surface.bent_normal` 与 `surface.occlusion`，但当前 `Surface::Build` 的 `bent_normal` 只来自 SSAO 纹理，G-buffer 没有 BentNormal 通道（见 3.3）。需要先完成顶点光照存储通路，并定义与屏幕空间 AO/GTAO 的合成关系（避免 AO 双重相乘/漏光）。

### 5.4 烘焙光照的动态变化

- 引擎有 `LightFlags::DayNightCycle`、可移动太阳、车灯/闪烁灯、动态强度/颜色；
- 探针第一跳直接光和天空球是一次烘焙的，太阳旋转/灯光变化后会过期；
- 需要拆分：
  - 静态天空/静态灯烘焙进探针 SH；
  - 动态灯实时贡献；
  - 昼夜循环/大型光照变化的 probe 重烘或时间切片/relight 方案；
- `LightMobility` 的语义要与探针烘焙一致，不能只影响阴影缓存。

### 5.5 探针内存、放置与质量

- 每探针 distance atlas：18×18×4B = **1296 B**；SH：9×half3 = 54B，按 56B 对齐；
- 32 个体积 × 8×4×8=512 探针 = 16,384 探针约 21 MiB distance + 0.9 MiB SH；
- Zorah 级大场景按 2m 间距（100×30×100m 约 37,500 探针）约 **49 MiB** distance + 2.1 MiB SH，多体积/重叠/反射 cubemap 后可达上百 MiB；需要自适应放置、无效探针剔除、流式加载；
- 16×16 oct 纹理的边界 wrap 需 seam-aware dilation，不是简单 wrap；256 条均匀 ray 投影到 oct 纹素不是一一对应，建议直接按 oct 纹素方向发射；
- 处理体积旋转/缩放、重叠优先级、边界混合、体积外回退、从旧亮到新亮的过渡。

### 5.6 组件接入

`SP_ENGINE_COMPONENT_LIST` 的 X-macro 不只用于 `Component.h`/`Properties.cpp`，还用于 `Component.cpp`、`Entity.cpp:862`、`McpCommandsComponents.cpp:349/367` 等；新增 `LightProbeVolume` 需要审计所有使用点、序列化、编辑器属性面板、MCP 工具。烘焙文件按 `probes_<entity_id>.bin` 命名对实体复制/ID 重用脆弱，建议使用稳定 UUID/资源 hash 作为 key。

---

## 6. 模块六（整合修订版）：8cx 本地 GPU 烘焙 + 编辑器入口 + Headless CLI

### 6.1 总体形态

不要保持原方案“`LightBaker::StartBakeWorld()` + `Renderer::ProduceFrame` 每帧固定 65,536 顶点/256 探针”的单一进程内模式。改为：

```
                  ┌──────────────────────────┐
                  │  Bake Core / Scheduler   │  ← 只依赖 RHI + World 快照，不依赖 Editor
                  │  LightBaker              │
                  └────────────┬─────────────┘
             ┌─────────────────┴─────────────────┐
             ▼                                   ▼
   Editor Frontend                       Headless CLI Frontend
   - Properties / MenuBar 按钮            - --bake-world
   - ProgressTracker + 取消               - 退出码 / 进度 JSON / manifest / 日志
   - 小场景/Preview：进程内                - 大场景：Tile/Shard/Resume
   - Final/大场景：可拉起子进程 CLI         - 最小启动、释放渲染目标
```

### 6.2 Bake Core 重构

建议接口：

```cpp
struct BakeSettings
{
    std::string world_path;
    std::string output_dir;                    // 默认 <world>_resources/lighting/
    uint32_t stages = BakeStage_All;           // AssetAo | WorldAo | Probes | Reflections
    BakeQuality quality = BakeQuality::Final;  // Preview / Final
    uint32_t asset_rays = 64;
    uint32_t world_rays = 64;
    uint32_t probe_rays = 256;
    uint32_t probe_bounces = 3;
    uint32_t probe_slab = 8;                   // 每次处理 Z 层探针
    uint32_t vertex_packet = 4096;             // 单次 dispatch 顶点数（不固定 65536）
    float    frame_budget_ms = 6.0f;           // 编辑器进程内每帧 GPU 预算
    float    packet_budget_ms = 300.0f;        // CLI 单次提交软上限，远低于 TDR
    uint32_t max_memory_mb = 0;                // 0 = 按可用显存保守估算
    uint32_t tile_size = 0;                    // 0 = 不分块；大场景按 tile 切分
    bool     incremental = true;
    bool     overwrite = false;
    bool     resume = false;
    uint64_t seed = 0x5EEDu;
};

struct BakeTickResult { bool done; bool failed; float fraction; };

class LightBaker
{
public:
    static bool Start(const BakeSettings& settings);
    static void Cancel();
    static bool IsRunning();
    static BakeTickResult Tick(float budget_ms);   // 在渲染线程或 CLI 宿主循环调用
    static const BakeProgress& GetProgress();
    static const BakeResult&   GetResult();
};
```

要点：

1. **`Start()` 抓取不可变的 `BakeSceneSnapshot`**（主线程）：
   - 静态 Render 实体 + 展开的实例变换（`RenderSceneData::instances`）；
   - 唯一 mesh 资产（LOD0/root 几何、材质 Alpha-Test 信息）；
   - 灯光参数、`LightProbeVolume` 列表与网格参数；
   - 世界/资产 hash。
   烘焙不再直接访问 live World；编辑器烘焙期间修改场景不会污染结果，CI 结果可复现。
2. **`Tick()` 分小 packet**：2k–8k 顶点或 8–32 探针一个 packet，使用 GPU timestamp 测量，连续超预算则自动减半 packet；放弃固定 65k/256 的假设。
3. **取消/失败可恢复**：输出写临时文件，成功后原子替换；取消/失败保留旧 manifest 和旧数据可读。
4. **阶段 checkpoint/manifest**：记录每单元输入 hash、参数、设备/驱动、耗时、峰值内存；支持 `resume` / `incremental`。
5. **统一 `ProgressSink`**：编辑器走 `ProgressTracker`，CLI 走 stdout / JSON 进度文件；核心不依赖 Editor 类型。

建议新增 `BakeSceneSnapshot`、`BakeUnits`、`BakeManifest` 等与 `LightBaker` 同目录（`source/rendering/baking/`）。

### 6.3 编辑器内烘焙入口

#### 入口位置

1. **组件面板**：`source/editor/widgets/Properties.cpp` 新增 `ShowLightProbeVolume()`：
   - `Bake This Volume`：只烘当前 `LightProbeVolume`；
   - 显示上次烘焙时间、质量、hash、是否 stale；
   - 显示探针数估算与 atlas 占用（1296 B/探针 + 56 B SH），超预算提示。
2. **世界级菜单/工具栏**：`source/editor/widgets/MenuBar.cpp`：
   - `Lighting → Bake World Lighting…`（或 Tools 菜单）；
   - 选项：烘焙资产 AO / 世界 AO / 探针 / 反射；质量 `Preview`（64 rays）/ `Final`（128 rays、3 bounce）；增量；`Run in Editor` / `Run Headless CLI`。

#### 点击前 preflight

不满足就禁用按钮并显示原因：

- 世界加载/保存中（`World::IsLoadingFromFile() || World::IsPreparing() || World::IsSaving()`）或 `ProgressTracker::IsLoading()`；
- Play 模式：要求先停止 Play，烘焙基于静态编辑态；
- 已有烘焙运行（进程内或外部 CLI 持有锁）；
- 没有静态 Render / `LightProbeVolume`；
- 烘焙 shader 未编译完成（`RHI_Compiler::Shaders().IsIdle()` 为 false 或 pipeline compiling > 0）；
- 估算内存超过 `RHI_Device::MemoryGetAvailableMb()`，提示降低质量/分块/使用 CLI。

烘焙期间锁定编辑器：

- 禁止 World Load/New/Save、进入 Play；
- 禁止修改/删除 `LightProbeVolume`、静态几何与灯光；
- 允许的安全操作只有相机浏览等。

#### 进程内 vs 子进程

- **小场景 / Preview**：`Run in Editor`，在渲染线程每帧插入短 slice（默认 4–8ms GPU 预算），用非阻塞进度条保持编辑器可操作；可选临时降低编辑器渲染分辨率减少 GPU 争用。
- **Final / 大场景**：默认建议 `Run Headless CLI`，编辑器用 `CreateProcess` 拉起同一个 exe：
  ```
  spartan_d3d12.exe --headless --bake-world <world> ^
      --bake-quality=final --bake-stages=all ^
      --bake-progress-file <world>_resources/lighting/bake_progress.json ^
      --bake-log <world>_resources/lighting/bake_last.log
  ```
  编辑器轮询 `bake_progress.json` 显示进度/取消；成功后重新加载烘焙数据；子进程独立运行，device removed/TDR 不会带崩编辑器。
- 注意：子进程读取磁盘上的 world 文件。若编辑器有未保存修改，需提示/要求先保存；**不要偷偷调用 `World::SaveToFile()`**，因为当前 `World::SaveToFileInternal` 会清理 `<world>_resources` 下没有被活组件引用的文件（见 `tools/mcp/spartan_engine/ADVICE_TO_MAINTAINERS.md` 2026-11-15 记录），可能误删资源。

#### 进度 UI

- `source/core/ProgressTracker.h:16` 新增 `ProgressType::Bake`；
- `source/editor/widgets/ProgressDialog.cpp:137` 的可见性判断加入 `ProgressType::Bake`；
- 复用 `ProgressTask::SetStep/SetDetail/SetFraction`；
- 增加取消：组件面板按钮或进度窗 Cancel 调 `LightBaker::Cancel()`；
- 进度按真实单元报告：asset mesh 数、world AO 实例/顶点数、probe 数、cubemap 面数。

#### 烘焙完成后的刷新

- `LightBaker` 成功提交 manifest 后重新加载相关 `LightProbeVolume::LoadBakedData()`；
- 刷新 RHI bindless 描述符/pass 绑定（资源重建可能改变指针）；
- 更新 `GeometryBuffer` 顶点光照流与 `DrawData.vertex_lighting_offset`；
- 标记场景光照 dirty，下一帧使用新数据，无需重启；
- 区分世界 XML 修改与烘焙资源修改，不要把烘焙文件当成世界未保存状态。

### 6.4 Headless CLI 烘焙模式

#### 命令形式与选项

```text
spartan_d3d12.exe --bake-world <world_file> [options]
```

（兼容 `--headless --bake-world ... --no-steam` 写法。）

```text
--bake-world <path>             必填
--bake-stages <list|all>        asset_ao,world_ao,probes,reflections
--bake-quality preview|final
--bake-out <dir>                默认 <world>_resources/lighting
--bake-tile <i/N>               只烘第 i/N 个世界分块
--bake-tile-size <meters>       自动 tile 边长
--bake-volume <uuid>            只烘指定 LightProbeVolume
--bake-asset <hash|path>        只烘指定资产 AO
--bake-probe-slab <first,count>
--bake-vertex-packet <count>
--bake-frame-budget-ms <ms>     CLI 可放宽到 200–500ms，但仍远低于 TDR
--bake-max-memory-mb <mb>
--bake-resume / --bake-incremental / --bake-force
--bake-shard <i/N>              多进程/脚本分片，配合 manifest 合并
--bake-device <index|name>
--bake-progress-file <path>     JSON 进度（编辑器/CI 轮询）
--bake-manifest <path>          默认 <world>_resources/lighting/manifest.json
--bake-log <path>               独立日志，避免共享 log_headless.txt
--bake-timeout <sec>
--bake-dry-run                  只做 preflight/统计/内存估算
--bake-verify                   完成后校验输出完整性和 hash
--quiet / --json
```

#### 启动路径：不要复用完整 `Editor`

现有 `--world` 在 `Editor` 构造后调用 `World::LoadFromFile`（`Editor.cpp:170-185`），`--bake-shaders` 是 `Editor::Tick()` 内特判循环（`Editor.cpp:219-245`），不适合大场景：

- `Editor` 构造会初始化 ImGui、widgets、MCP、MenuBar、缩略图、更新服务等，占内存且可能联网；
- `--bake-shaders` 无退出码，失败只写日志；
- 需要可控的进度/取消/退出码/日志/内存释放。

修改建议：

- `source/core/main.cpp` 在构造 `Editor` 前识别 `--bake-world`，设置 `CrashHandler::SetInteractive(false)`，调用 `spartan::bake::RunCli(args)` 并直接返回退出码；
- 新增 `source/rendering/baking/BakeCli.h/.cpp`：`int spartan::bake::RunCli(const std::vector<std::string>& args);`
- `Engine::IsHeadless()`（`Engine.cpp:363-366`）和 `main.cpp:155` 加入 `--bake-world`；
- `RunCli` 内部初始化最小环境：
  - `Log`（自定义日志路径）；
  - 只读/不写用户设置；
  - 隐藏窗口（复用 `--headless` 路径，后续可做无 swapchain 优化）；
  - `RHI_Device` / `Renderer` / `ResourceCache` / `World` / `ThreadPool`；
  - 跳过 Editor/ImGui/MCP/Steam/Network/IconAtlas/音频/游戏逻辑/Play 模拟；
- 可给 `Engine` 加 `IsBakeCli()` / `InitializeForBake()`，复用必要初始化，避免 `new Editor`。

#### World 异步加载的等待条件（关键）

`World::LoadFromFile()` 是异步的，`World::ProcessPendingLoad()` 中要求：

```cpp
if (Renderer::GetFrameNumber() <= io.pending_frame + 1 || ThreadPool::AreTasksRunning())
    return;
```

所以 CLI 不能只 `World::LoadFromFile()` 后死等 `IsLoadingFromFile()`：`Renderer::GetFrameNumber()` 不增长就永远不会推进。CLI 宿主循环必须：

- 每轮 `Window::PumpEvents()`、`World::ProcessPendingLoad()`；
- 推进 Renderer 帧计数/必要资源上传；
- 等待 `!World::IsLoadingFromFile()`、`!World::IsPreparing()`、`World::GetFilePath()` 匹配、`!ProgressTracker::IsLoading()`；
- 等待模型导入/几何上传完成（`ThreadPool::AreTasksRunning() == false` 或明确的静态 mesh ready 检查）及 `GeometryBuffer::BuildIfDirty()` 等完成；
- 等待 `RHI_Compiler::Shaders().IsIdle()` 且 `RHI_Device::GetPipelineCompilingCount() == 0`；
- 再空转 2–3 帧确认无延迟资源导入。

建议给 `Renderer` 增加 **Bake Mode**（`SetBakeMode/EnterBakeMode`）：

- Bake Mode 的 `ExecuteFrame` 只推进 world-load 所需的 frame tick、GeometryBuffer 上传、bindless 更新；
- 跳过正常渲染/后处理/阴影/探针显示，既推进 `GetFrameNumber()` 又不浪费 GPU；
- CLI 模式下禁用 `RenderThread`（或同步驱动），由 CLI 循环调用 `LightBaker::Tick`，避免 RHI 状态线程竞争。

#### 内存释放与资源准备（8cx 大场景关键）

world 加载后、烘焙开始前：

- 进入 Bake Mode 释放/延迟分配编辑器不需要的 view targets：fog 体积、ocean、clouds、G-buffer、visibility buffer、大 shadow atlas、post 链等；
- 只保留烘焙需要的 GeometryBuffer、材质/纹理 bindless 资源、LightParameters、bake shader/pipeline、离线临时 buffer；
- 关闭 `generated_cache::StartBackgroundMaintenance` 避免竞争；
- 不初始化/不 tick 物理、音频、动画、脚本模拟；
- preflight 估算内存（顶点 AO/BVH/探针/反射）并与 `--bake-max-memory-mb`/`MemoryGetAvailableMb` 对比，超限提前失败或建议减小 tile/质量。

#### 大场景专用策略：Tile / Unit / Resume

- **工作单元**：
  - Asset Vertex AO：按唯一 mesh 资产 hash，一次烘多个世界共享；
  - World Vertex AO：按静态 Render/实例批次，per-instance lighting offset；
  - Probes：按探针 Z slab（如 4–8 层）而非每帧固定 256 个；
  - Multi-bounce：按 ping-pong 轮次 + volume/slab，manifest 记录依赖；
  - Reflection Cubemap：按体积/面/mip。
- **世界分块**：
  - 按世界空间网格/KD tile（`--bake-tile-size`，如 32/64m）划分，块带 margin；
  - 每块独立构建 BVH4 / 探针 slab，避免整世界全局 BVH 和三角形常驻内存；
  - 输出在 commit 阶段合并到全局 SH buffer / distance atlas；
  - 支持单进程循环 tile，或 `--bake-tile i/N` 多进程/分片 + 合并。
- **续跑/增量**：manifest 记录输入 hash，跳过未变单元；失败/取消后下次 resume；跨块接缝靠 margin 保证一致。
- **TDR 安全**：小 packet + GPU timestamp 自适应；默认 CLI 提交 100–300ms 软上限，远低于 Windows 2 秒 TDR；device removed 时保留 checkpoint、返回专门退出码，可用更小 packet resume。

#### 锁、原子提交与退出码

- `<world>_resources/lighting/bake.lock`：PID、开始时间、设备、心跳；Windows 用 `OpenProcess` 检测 PID 存活，心跳超时兜底；编辑器/CLI 启动都检查，冲突快速退出；
- 输出写 `*.tmp.<pid>`，成功后 `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` 原子替换；manifest 最后替换作为提交点；
- 读取方只认 manifest 完整引用的版本；
- 退出码建议：

| 退出码 | 含义 |
|---|---|
| 0 | 成功并提交 manifest |
| 2 | 参数错误 / world 路径不存在 |
| 3 | world 加载失败或超时 |
| 4 | GPU/驱动能力不满足或 shader 编译失败 |
| 5 | 用户取消 / Ctrl+C / 超时 |
| 6 | 设备移除 / TDR / 驱动错误 |
| 7 | 内存预算超限 |
| 8 | 写盘/原子提交/校验失败 |

#### 进度、日志与信号

- `--bake-progress-file` 每 packet/step 原子写 JSON：`state/stage/tile/unit/fraction/elapsed_ms/eta_ms/gpu_packet_ms/peak_mem_mb`；
- stdout 打印简洁阶段行并 flush；
- `--bake-log` 覆盖当前 headless 共享日志 `logs/log_headless.txt`（`Log.cpp:82`），否则并行 CLI 会互相覆盖；
- Ctrl+C / 控制台关闭事件设置取消标志，在 packet 边界退出并保留旧 manifest 与 checkpoint；
- 编辑器拉起 CLI 子进程后轮询进度 JSON，取消时写 cancel 文件或终止进程，失败时显示日志尾部。

### 6.5 原方案“3–8 秒”估算的修订

- 删除固定“每帧 65,536 顶点 / 256 探针、15–35ms”承诺，改为由实测确定的 packet 大小和调度预算；
- 8cx 本地 GPU 烘焙定位为：
  - 快速迭代/局部重烘/Preview 与增量更新；
  - Headless CLI 作为大场景批处理/CI/无界面模式；
  - **最终高质量全量烘焙仍建议优先在 PC/离线工具完成**（PC 上可使用 DXR 或同类 Compute BVH 实现，输出格式与编辑器/CLI 一致）；8cx 只消费烘焙结果。
- 如果保留本地 GPU 烘焙为正式功能，先做 BVH4 遍历 microbenchmark 测出 64–128 rays/顶点真实耗时，再确定预估时间。

---

## 7. 建议执行顺序与跨模块依赖

### 阶段 0：平台与基线（必须先做）
- ARM64 构建链/依赖/二进制验证；`Simd.h`、`Intrinsics.h`、`Definitions.cpp`、`Profiler.cpp`、FTZ 修改；
- 厂商 SDK 宏/stub/链接清理；
- D3D12 着色器目标按能力降到 6_2；RT/mesh/xess/dlss 能力门控；
- Legacy Barriers 粗粒度 fallback + D3D12 debug layer 验证；
- 现有非 RT/非 MS 回退路径在 8cx 上跑通；
- 内存快赢：`shadow_atlas` 2048（256→16 MiB）、visible_triangles 预算与 overflow 遥测、frame resource 槽位裁剪/懒分配、Toaster 下调 grass 容量、lazy fog/ocean/clouds + dummy 绑定；
- 建立帧预算/GPU pass profiling 基线。

### 阶段 1：非 MS Visibility Buffer
- 独立 VS 路径 PS 变体；补齐 impostor 非 MS 间接参数；
- `use_visibility_buffer` 分 MS/非 MS required shader 列表；
- visible_triangles 容量动态/监控；
- 与经典 depth prepass + gbuffer 做 A/B 性能/画面对比。

### 阶段 2：顶点光照 + 探针运行时 + 烘焙
- 先解决 G-buffer BentNormal 存储与 Surface::Build 合成（模块三 ↔ 模块五依赖）；
- 顶点光照 sidecar：页面细化/焊接/optimizeVertexFetch/缓存版本/per-instance world AO/蒙皮网格策略/绑定；
- 探针体运行时改用共享全局 SH buffer + distance atlas（或 bindless 方案），先做硬件三线性/4 邻域/半分辨率廉价版，实测后再决定完整 8 探针 Chebyshev；
- 模块六：实现 Bake Core + 编辑器按钮 + `--bake-world` CLI；模型/数据格式以离线/PC 烘焙为主，8cx 本地预览/增量/CLI 可选；
- 探针动态光照（昼夜/动态灯）拆分与重烘策略。

### 阶段 3：可选优化
- 静态阴影缓存：只对固定点光/聚光，方向光需世界锚定级联后再评估；处理 fog/reflection 的 shadow_atlas 绑定、GPU shadow cull 分流、D16 验证；
- GPU 蒙皮：仅简单背景角色，复杂角色保留 CPU/混合；
- Post Uber：groupshared tile 做 tonemap+CAS，不指望消除 Bloom 金字塔；
- `subdivide_large_triangles` 仅按需细分接收体；
- `ActionCamera` 移出低配化方案独立推进。

---

## 8. 关键事实修正速查表

| 项目 | 原方案说法 | 修正 / 依据 |
|---|---|---|
| 着色器目标 | 只说“需改 SM 6.2” | `RHI_Shader.cpp:488-503` 硬编码 `*_6_8`，`D3D12_BlitGraphics.cpp:135-137` 硬编码 `6_6`；需动态 profile |
| `ID3D12Device10` | 仅 Enhanced Barriers 支持时非空 | 接口版本与硬件特性无关；Agility SDK runtime 可提供 Device10 而 barriers=false |
| FL 12_1 | “ID3D12Device4 是 FL 12_1 必有” | 引擎用 FL 12_0 创建（`D3D12_Device.cpp:792`）；Device4 不绑定 FL 12.1 |
| `CreateCommittedResource3` | 只列 Buffer/Texture/CommandList:1120 | 还漏 `CommandList.cpp:4143`、`Device.cpp:2042` 及 AccelerationStructure 4 处 |
| Device4 下调 | 直接可用 | `GetCopyableFootprints1` 需 Device8，`CreateStateObject`/DXR 需 Device5 |
| WaveActiveBallot | 全被截断为 uint32 | `instance_cull.hlsl` 已按 32/64 分支并用完整 `uint4`；`common_vertex_processing.hlsl` 用 `uint4[]` 支持到 128 |
| MeshletBounds 预留 | 省 11.5 KiB，净省 5.5 KiB | 24B×480=11.25 KiB；+6 KiB 光照，净省约 5.25 KiB；32 slot 需加断言/Decode 校验 |
| G-Buffer | 可写入顶点 AO/BentNormal | 当前 normal/material 32 位全满，无 BentNormal 通道；`Surface::Build` 的 BN 只来自 SSAO |
| RT 缓冲节省 | 约 700 MiB | 所列 GeometryInfo/RadianceCache/Restir* 合计约 33 MiB；RT 纹理大多已按条件/1×1 分配 |
| 阴影 atlas | 只新增 CVar | 当前 8192² D32F = **256 MiB**，是最该先缩小的单项 |
| Fog 体积内存 | 108 MiB | 按 128×72×128 与当前格式约 **117 MiB** |
| 草地内存 | 161 MiB | 96 MiB BladeState + 65 MiB instances = 约 161 MiB（正确，但 Toaster 有草时需降容量而非只省无草场景） |
| `gbuffer_velocity` | RGBA16F→RG16F 无损省 4B/px | 丢失 `.z`（运动模糊 mask）与 `.w`（previous depth/foliage coverage），破坏 TAAU/运动模糊，收益仅约 7.4 MiB/720p |
| 跳过 Reflection Apply | RT/SSR 关闭即可跳过 | 水面/玻璃折射与雾绑定仍在 `reflections_apply.hlsl` / Pass 中 |
| 跳过 Fog | 只省体积雾带宽 | `Pass_Fog`+Composite 包含 baseline 大气散射，且被 reflections 等 pass 采样；需廉价解析回退 |
| GPU 蒙皮 | `FlushSkinningBatch` 直接替换 | 布料/眼球/发丝/胡须/IK/BLAS/拾取/边界均依赖 CPU `m_skinned_vertices`；`gpu_influence_offset` 目前未使用 |
| 静态阴影缓存 | 默认 Stationary，每帧只画动态 | 方向光级联跟随相机（`Light.cpp:835-857`）；fog 体积也采样 shadow_atlas；需世界锚定/仅局部光/脏标记/双 cull 路径 |
| 探针资源 | 每体积持有 buffer/texture + `sh_buffer_offset/atlas_rect` | 两种模型矛盾；D3D12 bindless buffer 仅 16 槽；需统一全局拼接或明确 bindless 方案 |
| 探针运行时 | 每像素 8×9 SH + 32 taps 可接受 | 720p60 逻辑读取约 24+7 GB/s，且每像素 32 体积循环/ALU 重；需硬件三线性/3D 纹理/4 权/体积索引/半分辨率 |
| 本地烘焙速度 | 每帧 65,536 顶点/256 探针，3–8 秒 | 无吞吐依据；单 packet 可能超 TDR；需小 packet 自适应 + 实测；全量烘焙优先 PC/离线 |
| Headless 日志 | 复用 --headless | `Log.cpp:82` 固定 `logs/log_headless.txt`，并行 CLI 会覆盖；需 `--bake-log` |
| World 保存 | CLI 烘焙后可直接保存 | `World::SaveToFileInternal` 会清理未引用资源，烘焙输出需保护且烘焙流程不应调用 SaveToFile |

---

## 9. 最终建议

1. **先执行阶段 0/1**：平台基线、SM 6.2、Legacy Barriers、非 MS Visibility Buffer、阴影 atlas/显存快赢；拿到 8cx 上 540p/720p 的真实 frame time 后再决定后续投入。
2. **模块三先解决 G-Buffer BentNormal 通道、LOD/缓存、per-instance world AO 和蒙皮策略**，否则模块五/六的“顶点 AO/BentNormal”没有正确落地路径。
3. **模块五先做廉价探针版本并实测**，避免完整 8 探针 DDGI 在 720p60 上吃掉全部预算；动态光照与静态烘焙要解耦。
4. **模块六按本文第 6 节重构**：统一 `Bake Core`；编辑器提供组件级/世界级烘焙按钮、preflight、进度、取消、原子提交和子进程 CLI 选项；Headless CLI 提供 `--bake-world`、最小启动、释放渲染目标、tile/shard/resume、小 packet、进度 JSON、独立日志和明确退出码。
5. **本地 8cx 烘焙定位为预览/增量/CLI 批处理能力，不把“3–8 秒全量烘焙”作为目标承诺**；最终高质量全量资产优先离线/PC 烘焙，8cx 运行时只消费烘焙产物。
