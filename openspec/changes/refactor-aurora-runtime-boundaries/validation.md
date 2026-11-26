# Aurora 边界收敛验证

日期：2026-11-26。工作区：`D:/Code/Engine/SkyEngine2`。

## 实现范围

| 层 | 本轮结果 |
| --- | --- |
| Core | 保留通用 renderer 接口与实现，生产源码无改动；检查无 Framework/Pipeline/Adaptor/Runtime 反向依赖。 |
| Pipeline | 接收原 `RegisterScenePass`，新增 `SceneMaterialContract`；材质集合及骨骼 palette 校验复用原私有 shader 声明。 |
| Adaptor | RendererHost 只管理 renderer 生命周期；SceneAssetSource 消费公开契约，移除 Pipeline shader 私有 include 路径；AuroraModule 作为 Launcher host，不再继承 IModule。 |
| Runtime | Aurora.Render wrapper 保留唯一模块入口与运行时 metadata owner，通过 host 转发生命周期。既有 Aurora.Metadata 资产注册边界不变。 |

未新增生产 target，未搬迁目录。Content/Animation 与 Audio 的既有未提交实现仍分别归其 changes；本次没有重新计入这些实现。Sample 与自动曝光继续排除。

## 构建与配置

保持现有 Visual Studio 17 2022、`3RD_PATH=D:/Code/Engine/sky_3rd/Win32`，`SKY_MODULE_PACKAGING=dynamic`、`SKY_BUILD_ANIMATION=ON`、`SKY_BUILD_AUDIO=OFF`。构建前关闭 SandboxEditor，重新配置以纳入新的 Pipeline 源文件，然后集中构建以下 14 个目标，全部成功：

```text
Aurora.Renderer.ContractTest Aurora.CoreTest Aurora.PipelineTest
Aurora.AdaptorTest Aurora.CookTest Aurora.Renderer.ModuleTest
Aurora.Renderer.StaticModuleTest Aurora.Renderer.GpuSubmissionTest
Weather.RenderTest Weather.NativeTest AssetTool
SandboxModule SandboxEditor EditorRenderTest
```

真实 Core/Pipeline/Assets/Adaptor/Metadata/Render、后端模块和宿主通过依赖图一并构建。StaticModuleTest 是现有 tagged 静态模块入口契约测试，不能等同于全引擎静态构建。

证据：`cmake-build-debug/aurora-boundaries/configure.log`、`build.log`，以及主构建目录 `source-ownership.txt`。

## 常规 C++ 回归

| 测试程序 | 通过 | 跳过 |
| --- | ---: | ---: |
| Aurora.CoreTest | 140 | 0 |
| Aurora.PipelineTest | 71 | 0 |
| Aurora.AdaptorTest | 116 | 0 |
| Aurora.CookTest | 66 | 0 |
| Aurora.Renderer.ModuleTest | 12 | 2 |
| Aurora.Renderer.StaticModuleTest | 12 | 2 |
| Weather.RenderTest | 8 | 0 |
| EditorRenderTest | 50 | 0 |
| 合计 | 475 | 4 |

另外，独立 `Aurora.Renderer.ContractTest` 编译并运行成功。新增六项 Pipeline 测试覆盖注册错误的原子性、两个注册入口、权威材质集合以及静态/骨骼 palette 的接受范围；原有生命周期、资源撤销与退休、资产适配测试一并通过。

证据：`cmake-build-debug/aurora-boundaries/cpu-results.json` 及各测试的 `.log` / `.xml`。第一次汇总脚本误将无 gtest XML 的独立接口契约程序当成缺失结果，导致脚本返回 1；九个测试进程实际退出码均为 0。已修正汇总器并从原 XML/退出码重新汇总，没有为此重跑全量测试。

## Python 与 OpenSpec

```text
PYTHONUTF8=1 python -m unittest python.tests.test_aurora_configuration
    python.tests.test_cmake_source_ownership python.tests.test_module_configuration -v
openspec validate refactor-aurora-runtime-boundaries --strict
```

35 项 Python 测试通过：Aurora 4、源码归属 26、模块配置 5。Aurora 配置测试覆盖真实 CMake 的 dynamic/static × shipping/develop-test 四种组合，核对链接、私有 include、模块标识和精确源码 owner。OpenSpec 严格校验通过。

首次受限环境下 CMake 编译器探测失败；随后在可用 Windows 编译环境执行上述完整批次通过（136.988 秒），没有修改主构建配置。

## GPU 与发布路径

Aurora GPU 回归 30/30 通过：7 项生产场景/物理光照检查与 3 项 Launcher host 原生生命周期检查，分别运行 Vulkan dynamic rendering、Vulkan render pass、DX12。覆盖白炉能量边界、物理单位/距离平方衰减/材质参数、DFG、环境输入、动态天空探针、HDR 与排队帧隔离，以及关闭/重启/资源退休。

Weather GPU 集中回归 16/16 通过：场景注册质量拒绝 1 项，加上天空线性 HDR、云散射与地面反照控制、已知亮度曝光校准、Filmic/Reinhard 的 sRGB 单次编码、高度雾背景合成各 3 个后端模式。两组 GPU 共 46 项，无跳过或失败。

发布路径 9/9 通过、无跳过：1 项 Core distribution，动态与 tagged 静态模块入口在 Vulkan/DX12 上分别运行场景渲染和 compute/fullscreen 两项测试。使用本轮新构建的程序/模块，复制到独立目录，不带 ShaderCompiler/Slang 或 shader 源码；shader 未改动，复用已 cook 的 `shader-package-test/relocated/shaders`。常规回归中跳过的 4 项发布专用用例已在这里覆盖两个后端。

合计 530 次 gtest 测试通过（475 常规 + 46 GPU + 9 发布路径），另外独立接口契约程序通过。证据位于 `cmake-build-debug/aurora-boundaries/gpu-results.json`、`shipping-results.json`、`aurora-gpu.log/.xml`、`weather-gpu.log/.xml` 及各 `shipping-*.log/.xml`。

## 本轮文件范围

以本轮开始的工作区快照为基准，代码与构建 16 个文件、Python 回归 1 个文件、OpenSpec 7 个文件；不把原先未提交的其他 changes 算作本轮新增工作。完整清单与 hash 复核位于 `cmake-build-debug/aurora-boundaries/final-audit.json`。

```text
engine/aurora/adaptor/CMakeLists.txt
engine/aurora/adaptor/include/aurora/adaptor/AuroraModule.h
engine/aurora/adaptor/include/aurora/adaptor/renderer/RendererHost.h
engine/aurora/adaptor/src/AuroraModule.cpp
engine/aurora/adaptor/src/renderer/RendererHost.cpp
engine/aurora/adaptor/src/renderer/SceneAssetSource.cpp
engine/aurora/adaptor/test/RendererHostTest.cpp
engine/aurora/core/test/renderer/RendererModuleTest.cpp
engine/aurora/pipeline/include/aurora/pipeline/SceneMaterialContract.h
engine/aurora/pipeline/include/aurora/pipeline/SceneRenderFeature.h
engine/aurora/pipeline/src/SceneMaterialContract.cpp
engine/aurora/pipeline/src/SceneRenderFeature.cpp
engine/aurora/pipeline/test/SceneMaterialContractTest.cpp
engine/aurora/pipeline/test/ScenePassRegistrationTest.cpp
engine/aurora/runtime/src/AuroraRegistry.cpp
engine/sandbox/render/src/EditorRendererWindows.cpp
python/tests/test_aurora_configuration.py
openspec/changes/refactor-aurora-runtime-boundaries/
    .openspec.yaml proposal.md design.md tasks.md validation.md
    specs/aurora-renderer/spec.md specs/aurora-pipeline/spec.md
```

## 源码与环境边界

任务开始时保存了工作区文件 SHA256。复核确认 `RegisterScenePass` 迁移前后去除空白的内容完全一致；678 个受保护文件保持原样，包含 Core 生产源码、RHI、shader、Weather、Animation 和 Audio。排除项 hash 与既有清单一致，暂存区为空。

三方版本预检 `python python/third_party.py -p Win32 -o D:/Code/Engine/sky_3rd --check` 未通过：miniaudio/recast/enet/slang 的记录与当前 pin 不同；vulkan_headers/nanosvg/openssl/cpython 缺少 build_metadata 记录。工具报告 8 项 missing/stale、0 项 output-missing。实际构建与测试使用本机现有依赖，不能据此宣称已在完整锁定版本的三方环境验收；本次未升级三方库或修改其元数据。详见 `cmake-build-debug/aurora-boundaries/third-party.log`。

Windows 外的原生后端未运行。本轮不提交、不归档。

## 提交前复核补验 — 2026-11-26

RefProj 的初始 60/600 completed frames 截图只有天空。只读诊断确认真实 World 的 Mesh/Material UUID 保持有效，两个 Mesh、两个 Material 产品均能加载，合计 54 个 part；实际异步材质编译约 52.4 秒完成。编辑器默认异步编译，场景桥在资源 pending 时跳过提交，而截图门槛仅计 GPU 完成帧数，不代表场景资产就绪。

延长预热后，日志约在第 2872 次 submission 开始出现天空 IBL pass；第 9000 帧的原生 readback 显示完整灰色场景、橙色物体和阴影。图片为 `cmake-build-debug/subsystem-submit-fixes-20261126/refproj-warmed-vulkan.png`（1345×466），进程正常退出。截图来自本轮 Animation 会话清理修复重编之前的诊断程序；本轮没有修改 renderer、shader 或物理光照。5 个 GPU profile samples 仅用于有界退出，不构成性能结论。

因此缺模型归因为截图早于异步资源就绪，没有为此修改光照或渲染逻辑。已在 ignored RefProj 验证工程说明中记录预热/截图条件；正式提交不包含该工程、Sample 或截图。此图不能替代 Animation 手工编辑验收或 Audio 实际设备听音。

全部 review 修复结束后集中补验：异步 Aurora 材质来源 5 项、EditorRender 50 项与 Animation/Audio 32 项，共 87 项原生测试通过，无跳过；配置/源码归属/模块/打包 Python 测试 44 项通过。相关真实模块与 SandboxModule、SandboxEditor、AssetTool 构建成功；主 cache 恢复 Audio OFF、Animation ON、dynamic。新证据位于 `cmake-build-debug/subsystem-submit-fixes-20261126/`，统计不与前述历史回归重复相加。
