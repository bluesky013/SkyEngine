# TSAA 最终改动与拟提交清单

更新日期：2026-12-10。基于 HEAD `bc38e2257d5ef55b59ec68825fcd3476515c3f1a`；**33/34 项完成，6.5 Metal 实机验收待环境**。本轮 TSAA Review 修复与三后端全链路复验已完成；未暂存、commit 或 archive。

## 拟提交

一次提交 **113 个文件：79 个修改、34 个新增**，包含实现、测试及同一 change 的 OpenSpec 产物。当前不归档，不生成 archive 或更新主 spec；提交执行须用户明确确认。

```text
[feat]: add native-resolution TSAA to Aurora

Add opt-in HDR TSAA with jitter, rigid/skinned motion and reactive coverage.
Keep bounded per-view history consistent with accepted submissions and GPU retirement.
Integrate reflected settings, stable overlays, R32 history and shader products.

Include regression coverage and the add-aurora-tsaa specs and acceptance records.
Keep Metal hardware acceptance pending.
```

## Review 范围

- **功能**：原生分辨率 HDR TSAA、八相位 jitter、刚体/蒙皮 motion、linear-depth history、YCoCg clipping、reactive 权重与诊断；默认 None。
- **生命周期**：完整 View/Scene/context 身份，Accepted 原子发布；候选失败、取消、reset、销毁和 shutdown 依照真实 CPU/GPU 借用退休，N+1 及 aggregate 预算有界。
- **集成与修复**：反射/持久化/撤销、稳定拾取与 outline/UI、Particle/Weather 响应、只读计量顺序、R32/复制能力；共享附件保护、motion 元数据、设置 payload 和严格验收链路修复。

本轮相对 12 月 8 日清单的代码精简只有以下六个文件；shader 公式、生命周期状态机、预算及协议门槛保持原行为。

| 文件 | 本轮精简 |
| --- | --- |
| `engine/aurora/pipeline/src/SceneTsaaRenderer.{h,cpp}` | 单调用域的 11 参数 Fullscreen 成员收回 Resolve 内；局部函数仅传 4 个变化参数，四条支路共用绑定和错误处理；实现私有 include 移到 cpp |
| `engine/aurora/pipeline/test/SceneTsaaLifecycleTest.cpp` | 显式 include 三个实际使用的私有声明头 |
| `engine/aurora/pipeline/src/SceneRenderFeature.cpp` | 五处 feature/output 匹配共用纯谓词，保留各次遍历及 Build→Measure 顺序 |
| `engine/aurora/core/src/renderer/RendererRuntime.cpp` | 合并两次 prepare 输入遍历，保留两个数组各自的顺序和重复值 |
| `python/tests/tsaa_acceptance.py` | 统一配置检查，PrivateBytes 中位增长只复算一次；诊断文字及两道门槛不变 |

六文件净减 24 行；没有新增通用框架、target、目录或生产源码编译 owner。四份 proposal/design/delta specs 从 **64,839 → 44,561 UTF-8 B（减少 31.3%）**；14 个 Requirement 标题、47 个 Scenario 正文逐字保留。最终决定归入主设计，诊断编码/统计 ABI 在 spec 单处维护；历史验收记录保留。

`RendererRuntimeTest.cpp` 本轮未动，79 个既有测试函数及相对顺序与 HEAD 一致，TSAA change 新增 12 个。其默认 diff 被匹配算法放大，review 可使用 `git diff --histogram`，无须移动测试压缩差异。

## 验收与边界

| 证据批次 | 结果与适用范围 |
| --- | --- |
| 2026-12-10 构建 | `Aurora.PipelineTest`、`Aurora.AdaptorTest`、`Aurora.Renderer.ResourceTest`、`Aurora.Renderer.GpuSubmissionTest`、`Weather.NativeTest`、`Particle.RenderTest`、`SandboxProjectTest`、`Aurora.Render`、`Particle.Render`、`SandboxModule` 全部通过 |
| 2026-12-10 CPU/单测 | Pipeline 71/71（含三目标 shader 与死槽位回收）；Adaptor 2/2；PreparedScene 21/21；Particle 9/9；Sandbox 1/1 |
| 2026-12-10 原生回归 | `TsaaResolveNativeTest` 42/42（含 4 组新增边界/掠射/高对比/天空轮廓回归）；`RendererRuntimeTest.*Tsaa*` 26/26（4 skip）；`Weather.NativeTest` 30/30；transient 预算 3/3 |
| 2026-12-10 画质与性能 | Quality 三后端各 6/6 gates PASS（`static edge RMSE` 0.0976、`camera_pan temporal residual` 0.1239 优于 `None` 0.1341）；Performance 三后端独占采集 PASS（4K TSAA total 1.85–2.68 ms，显式 512 MiB transient） |
| 2026-12-10 Shipping 打包 | `run_shader_package_tests.py --target vulkan --target d3d12` 通过（实 cook 含 8 变体 `Motion.slang`；`ShaderDistribution` 1/1 + Vulkan/DX12 无编译器原生宿主各 4/4） |
| 2026-12-10 文档检查 | `openspec validate add-aurora-tsaa --strict`、shader 导出头检查、113 文件清单一致性与 `git diff --check` 通过 |
| 历史长压与 Native XY | 12 月 7–8 日 Native XY 对照与 protocol v2 正式 30 分钟长压保留在 [implementation.md](implementation.md)、[acceptance.md](acceptance.md)；本轮未重跑，不将其描述为新构建实跑 |

历史正式长压为 Vulkan dynamic **1807.09 s / 21,248 帧 / 0.621094 MiB**、Vulkan render-pass **1807.94 s / 21,120 帧 / 0.722656 MiB**、DX12 **1805.49 s / 15,616 帧 / 6.1875 MiB**；零运行失败与 validation ERROR，预算通过。保留 Vulkan OBS 版本 warning 与 DX12 ID 820 clear 优化 warning。

保留 Metal 未验收、物理天气整 View current-only、WPO/任意变形需 motion provider、P=1 等边界。4K 性能基准使用显式 512 MiB transient 预算，不宣称默认 256 MiB 覆盖 4K 全路径或满足未设定的产品帧时目标。

依赖元数据预检报告 8 项 stale/missing、0 项 output-missing（`simplify-dependencies.log`）；本轮沿用既有 VS 2022/3RD_PATH 缓存，实际构建通过。没有更换三方版本；该预检不记为通过。原始日志、图像、二进制和本轮对照基线留在本地 `cmake-build-debug/tsaa-verification/`，不加入 Git 清单。

## 完整拟提交文件清单

路径相对仓库根目录；`M` 为已有文件修改，`A` 为当前未跟踪、拟新增文件，不表示已经暂存。清单包含本文件自身。

| 分组 | 修改 | 新增 | 合计 | 内容 |
| --- | ---: | ---: | ---: | --- |
| 基础材质 | 3 | 0 | 3 | 内置材质的显式 motion technique |
| Aurora adaptor | 6 | 0 | 6 | TSAA 配置、持久化反射、World 提取与回归 |
| Aurora shader 与资源清单 | 3 | 9 | 12 | motion/resolve shader、权威声明镜像与资源部署 |
| Aurora core | 25 | 2 | 27 | 冻结快照、accepted/丢弃/退休、图服务、统计与原生测试 |
| Aurora pipeline | 7 | 12 | 19 | TSAA 设置、历史池、重建/运动、稳定 outline 及数值/生命周期测试 |
| Aurora RHI | 21 | 0 | 21 | R32、格式/类型检查、预算传递、DX12 直接复制与实际 validation |
| Particle | 5 | 0 | 5 | 透明粒子 reactive 覆盖和 reverse-Z |
| Weather | 8 | 0 | 8 | 天气 reactive、reverse-Z 与原生质量测试 |
| Sandbox | 1 | 0 | 1 | 反射编辑、撤销及持久化回归 |
| 验收工具 | 0 | 2 | 2 | 固定协议、质量/性能/长压独立分析与负例测试 |
| OpenSpec | 0 | 9 | 9 | 同一 change 的方案、delta specs、待办、实施、验收与本清单 |
| **合计** | **79** | **34** | **113** | 实现、测试与同一 change 产物 |

### 基础材质（3）

```text
M assets/materials/basic_lit.mat
M assets/materials/lit.mat
M assets/materials/unlit.mat
```

### Aurora adaptor（6）

```text
M engine/aurora/adaptor/include/aurora/adaptor/components/AuroraComponentData.h
M engine/aurora/adaptor/include/aurora/adaptor/components/EnvironmentComponent.h
M engine/aurora/adaptor/src/assets/AuroraAssetReflection.cpp
M engine/aurora/adaptor/src/AuroraReflection.cpp
M engine/aurora/adaptor/src/renderer/RenderSceneBridge.cpp
M engine/aurora/adaptor/test/RenderSceneBridgeTest.cpp
```

### Aurora shader 与资源清单（12）

```text
A engine/aurora/assets/shaders/aurora/materials/Motion.slang
A engine/aurora/assets/shaders/aurora/materials/Motion.slang.json
A engine/aurora/assets/shaders/aurora/pipeline/MotionBatch.slangh
A engine/aurora/assets/shaders/aurora/pipeline/MotionPass.slangh
A engine/aurora/assets/shaders/aurora/pipeline/PreviousSkin.slangh
A engine/aurora/assets/shaders/aurora/pipeline/SceneTsaaConstants.slangh
M engine/aurora/assets/shaders/aurora/pipeline/SelectionMask.slang
M engine/aurora/assets/shaders/aurora/pipeline/SelectionMaskPass.slangh
A engine/aurora/assets/shaders/aurora/pipeline/Tsaa.slang
A engine/aurora/assets/shaders/aurora/pipeline/Tsaa.slang.json
A engine/aurora/assets/shaders/aurora/pipeline/TsaaPass.slangh
M engine/aurora/resources.json
```

### Aurora core（27）

```text
M engine/aurora/core/include/aurora/renderer/IRenderFeature.h
M engine/aurora/core/include/aurora/renderer/PreparedFrameTypes.h
M engine/aurora/core/include/aurora/renderer/RenderCommands.h
M engine/aurora/core/include/aurora/renderer/RendererTypes.h
M engine/aurora/core/src/renderer/graph/FrameComposer.cpp
M engine/aurora/core/src/renderer/graph/FrameComposer.h
M engine/aurora/core/src/renderer/graph/FrameFeatureRegistry.cpp
M engine/aurora/core/src/renderer/graph/FrameFeatureRegistry.h
M engine/aurora/core/src/renderer/graph/FrameGraphBuilder.cpp
M engine/aurora/core/src/renderer/graph/FrameGraphBuilder.h
M engine/aurora/core/src/renderer/prepare/PreparedScene.cpp
M engine/aurora/core/src/renderer/prepare/PreparedScene.h
M engine/aurora/core/src/renderer/RendererProvider.cpp
M engine/aurora/core/src/renderer/RendererRuntime.cpp
M engine/aurora/core/src/renderer/scene/CpuSceneStore.cpp
M engine/aurora/core/src/renderer/scene/FrozenCpuFrame.h
M engine/aurora/core/test/FrameGraphCompositionTest.cpp
M engine/aurora/core/test/renderer/CMakeLists.txt
M engine/aurora/core/test/renderer/D3D12FrameCompilerTest.cpp
M engine/aurora/core/test/renderer/EditorHostNativeTest.cpp
M engine/aurora/core/test/renderer/PreparedSceneTest.cpp
M engine/aurora/core/test/renderer/RendererModuleTest.cpp
M engine/aurora/core/test/renderer/RendererRuntimeTest.cpp
A engine/aurora/core/test/renderer/TsaaAcceptanceTest.cpp
A engine/aurora/core/test/renderer/TsaaResolveNativeTest.cpp
M engine/aurora/core/test/renderer/VulkanDeviceConfigTest.cpp
M engine/aurora/core/test/ShaderDistributionTest.cpp
```

### Aurora pipeline（19）

```text
M engine/aurora/pipeline/include/aurora/pipeline/SceneRenderFeature.h
A engine/aurora/pipeline/include/aurora/pipeline/SceneTsaa.h
A engine/aurora/pipeline/include/aurora/pipeline/SceneTsaaConstants.h
A engine/aurora/pipeline/shaders/MotionBatch.h
A engine/aurora/pipeline/shaders/MotionPass.h
A engine/aurora/pipeline/shaders/PreviousSkin.h
M engine/aurora/pipeline/shaders/SelectionMaskPass.h
A engine/aurora/pipeline/shaders/TsaaPass.h
M engine/aurora/pipeline/src/SceneHighlightRenderer.cpp
M engine/aurora/pipeline/src/SceneHighlightRenderer.h
A engine/aurora/pipeline/src/SceneMaterialBindings.h
M engine/aurora/pipeline/src/SceneRenderFeature.cpp
A engine/aurora/pipeline/src/SceneTsaa.cpp
A engine/aurora/pipeline/src/SceneTsaaRenderer.cpp
A engine/aurora/pipeline/src/SceneTsaaRenderer.h
A engine/aurora/pipeline/test/SceneTsaaLifecycleTest.cpp
A engine/aurora/pipeline/test/SceneTsaaTest.cpp
M engine/aurora/pipeline/test/SceneViewSettingsTest.cpp
M engine/aurora/pipeline/test/SharedPassHeadersTest.cpp
```

### Aurora RHI（21）

```text
M engine/aurora/rhi/dx12/include/D3D12Instance.h
M engine/aurora/rhi/dx12/src/D3D12Device.cpp
M engine/aurora/rhi/dx12/src/D3D12Instance.cpp
M engine/aurora/rhi/dx12/src/rdg/D3D12DeviceFrameContext.cpp
M engine/aurora/rhi/dx12/src/rdg/D3D12FrameCompiler.cpp
M engine/aurora/rhi/dx12/src/rdg/D3D12FrameCompiler.h
M engine/aurora/rhi/interface/include/aurora/rhi/Device.h
M engine/aurora/rhi/interface/include/aurora/rhi/Instance.h
M engine/aurora/rhi/interface/src/Device.cpp
M engine/aurora/rhi/interface/src/Instance.cpp
M engine/aurora/rhi/interface/src/rdg/FrameBindings.cpp
M engine/aurora/rhi/interface/src/rdg/FrameGraphAnalysis.cpp
M engine/aurora/rhi/interface/src/ShaderParameters.cpp
M engine/aurora/rhi/metal/include/MetalInstance.h
M engine/aurora/rhi/metal/src/MetalDevice.mm
M engine/aurora/rhi/metal/src/MetalInstance.mm
M engine/aurora/rhi/test/FrameGraphAnalysisTest.cpp
M engine/aurora/rhi/vulkan/include/VulkanInstance.h
M engine/aurora/rhi/vulkan/src/rdg/VulkanGraphResources.cpp
M engine/aurora/rhi/vulkan/src/VulkanDevice.cpp
M engine/aurora/rhi/vulkan/src/VulkanInstance.cpp
```

### Particle（5）

```text
M engine/particle/adaptor/render/include/particle/render/ParticleRenderFeature.h
M engine/particle/adaptor/render/shaders/particle/ParticleSprite.slang
M engine/particle/adaptor/render/shaders/particle/ParticleSprite.slang.json
M engine/particle/adaptor/render/src/ParticleRenderFeature.cpp
M engine/particle/resources.json
```

### Weather（8）

```text
M engine/weather/assets/shaders/weather/Environment.slang
M engine/weather/assets/shaders/weather/Environment.slang.json
M engine/weather/assets/shaders/weather/EnvironmentPass.slangh
M engine/weather/render/decl/EnvironmentPass.h
M engine/weather/render/include/weather/render/EnvironmentRenderFeature.h
M engine/weather/render/native_test/EnvironmentNativeTest.cpp
M engine/weather/render/src/EnvironmentRenderFeature.cpp
M engine/weather/resources.json
```

### Sandbox（1）

```text
M engine/sandbox/test/WorldEditorStateTest.cpp
```

### 验收工具（2）

```text
A python/tests/test_tsaa_acceptance.py
A python/tests/tsaa_acceptance.py
```

### OpenSpec（9）

```text
A openspec/changes/add-aurora-tsaa/.openspec.yaml
A openspec/changes/add-aurora-tsaa/acceptance.md
A openspec/changes/add-aurora-tsaa/commit-plan.md
A openspec/changes/add-aurora-tsaa/design.md
A openspec/changes/add-aurora-tsaa/implementation.md
A openspec/changes/add-aurora-tsaa/proposal.md
A openspec/changes/add-aurora-tsaa/specs/aurora-pipeline/spec.md
A openspec/changes/add-aurora-tsaa/specs/aurora-renderer/spec.md
A openspec/changes/add-aurora-tsaa/tasks.md
```

## 明确不纳入

以下为其他工作，共 10 个未跟踪文件，保持原样：

- `openspec/changes/add-aurora-auto-exposure/`：5 个文件。
- `openspec/changes/add-core-vdb-grid/`：5 个文件。

工作区没有已暂存改动；本清单不是批量暂存授权。没有新建或切换分支，没有 commit，没有 archive。

