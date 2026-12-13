# TSAA 实施记录

更新日期：2026-12-10。状态：33/34 项完成，仅 6.5 Metal 待实机。本轮 TSAA Review 修复、三后端复验与无编译器 Shipping 打包重验见文末；2026-12-08 正式长压保留为此前构建的证据。默认仍为 None；拟提交说明与完整文件清单见 [commit-plan.md](commit-plan.md)。未 commit、未 archive。

## 本次落地

- 在现有 Aurora.Pipeline.Static 内增加 SceneTsaaSettings、SceneTsaaRenderer；没有新增 target、模块入口或目录搬迁。
- Environment 的唯一 metadata owner 注册模式、权重、方差、锐化与调试设置，沿用通用反射面板。加载错误保留原对象；TSAA 要求 HDR，旧数据缺字段默认为 None。
- 每 View 保存 accepted color/linear-depth、相机、jitter 相位与对象/pose 快照。每 sequence+View 独立候选，只在 OnFrameSubmitted 发布；失败、无工作帧、禁用、销毁通过 coordinator 通知取消或清理。
- 每图重新 import 持久图像，通过已有 tracking borrower 与 GPU 退休约束复用 backing。总图像预算 512 MiB、快照预算 64 MiB、最多 64 个 View、每 View 16384 个对象。pose 按保守重复计费估算；不是驱动显存实测。
- Halton(2,3) 八相位；稳定相机保留给拾取与选择，raster 使用独立 jittered projection。motion technique 显式提供 previous world/双 palette；内置 lit/unlit/basic_lit 添加 motion technique。
- HDR 当前重建、最近表面 motion、expected previous linear depth、四 tap 历史校验、YCoCg variance clipping、运动/亮度/reactive 权重；history 未曝光、未锐化，显示支路可锐化或诊断。
- 扩展声明 Unknown/Stable/Reactive；粒子按实际 alpha/additive coverage 写响应；天气采用保守响应。选中物体 outline 使用额外非 jitter depth。
- RDG 增加单采样 R32_FLOAT 的附件、标量采样、copy range 和能力校验，作为线性深度历史；Vulkan/DX12 继续真实查询支持情况。

## 启用

在 Environment 的通用反射设置中保持 HDR 开启，将 `tsaa.mode` 从 None 改为 TSAA。验收参数为 `historyWeight=0.9`、`varianceGamma=1`、`sharpen=0`；固定场景通过既定门槛，不代表覆盖所有内容的最优参数。

直接调用 renderer 时，在每个目标 View 的 SceneViewInput 中传入：

```cpp
SceneViewSettings settings;
settings.hdr = 1;
settings.tsaa.mode = SceneTsaaMode::TSAA;
packet.extensions.push_back(SceneViewInput(Name("aurora.scene"), output, settings));
```

切镜通过 `ViewDesc.temporalReset` 递增；对象 teleport/不连续变形通过 `RenderDrawProperties.temporalReset` 递增。自定义材质须显式提供与 opaque 覆盖一致的 `motion` technique；缺失时整 View 当前帧禁用历史贡献，不推断静态运动。

## 已知限制与未验收项

- 已接入显式正向/reverse-Z 的 clear、compare、扩展与线性深度约定，并验证 Windows 三种原生路径；八种旋转/镜像的实际 GPU 图像序列已通过独立 mapping decorator 验证；真实 native surface/acquire probe 仅覆盖 Vulkan 两模式，详见第四轮。
- 固定离屏输出已收紧为一像素 XY guard band；原生窗口 prepare 早于 acquire，仍保守保留 XY 覆盖，近远面继续剔除。原生窗口的剔除成本尚未完全收紧。
- reactive 使用 RGBA8_UNORM；各 provider 写二值 0/1，以 ONE+ONE 饱和加法合并，等价于二值 max。不能把此规则推广成任意连续响应的精确 max。
- 未提供介质 motion。物理天气保守拒绝整个 View 的历史，解析雾/天空也降低受影响覆盖的历史贡献；该保守行为与当前帧质量已通过 Windows 天气专项，不代表实现了介质时域重建。
- 当前 P=1；已通过原生合成比例及非法比率验收，未增加动态 pre-exposure 功能。自动曝光属于另一 change，未改动其产物。
- 调试模式已有 motion、motion validity、reactive、history weight、View reset 原因、jitter phase 和逐像素拒绝原因；异步原生统计已通过专项验收，默认关闭。
- Alpha-test/WPO/自定义变形需要覆盖匹配的自定义 motion program；本次内置 motion 仅覆盖内置实体刚体与蒙皮路径。蒙皮运动、遮挡显露、near-plane、独立八种输出映射和透视/正交天空已通过 Windows 原生验证。
- Metal 只有 shader 编译检查，没有实机验证。固定 HDR 图像门槛和三后端正式长期压力已通过；移动高光时序仍有退化指标。三后端主性能、native XY 与逻辑资源高水位已验收，最终主性能的 4K TSAA（无 outline）GPU total median 为 16.9495–17.5002 ms，不代表满足产品帧时目标。性能基准使用显式 512 MiB transient 预算，不宣称默认 256 MiB 覆盖 4K 全路径。

## 首批验证记录

环境：Windows、VS 2022、Debug，NVIDIA GeForce RTX 3080。Vulkan dynamic/render-pass 与 DX12 均启用现有测试 fixture 的验证配置；未运行 Metal 实机。

实际构建通过：Aurora.Pipeline.Static、Aurora.Core.Static、Aurora.RHI.Static、Aurora.Assets.Static、Aurora.Adaptor.Static、Aurora.Metadata、Aurora.Render、Particle.Render.Static/Particle.Render、Weather.Render.Static、SandboxModule，以及下表测试目标。沿用原 cmake-build-debug cache；源码归属检查通过，未新增 target。

| 检查 | 结果 | 范围 |
| --- | --- | --- |
| Aurora.PipelineTest 聚焦集合 | 28 passed | 4 项设置/jitter、18 项 SceneViewSettings、3 目标 packaged 静态/蒙皮程序、3 目标 TSAA 程序 |
| 最终 motion / TSAA shader 复查 | 各 3 passed | 最终源文件 SPIR-V、MSL、DXIL 编译；shader 编译不等于 Metal 实机验收 |
| Aurora.AdaptorTest | 121 passed | 全套 adaptor；包括旧 JSON 缺字段、原始 END/256/UINT64_MAX 拒绝且保留旧值、TSAA round-trip、冻结 payload |
| Aurora.RHITest 聚焦集合 | 13 passed | FrameResourceUses / FrameFormatFeatures；R32 四字节范围、标量采样、filter 能力与 MSAA 拒绝 |
| Aurora.Renderer.GpuSubmissionTest `*Tsaa*` | 3 passed | Vulkan dynamic、Vulkan render-pass、DX12；首帧零贡献、accepted 后积累、失败禁用不污染历史、曝光变化、16 包连续排队、多 View、销毁、cut/resize/实例 reset、缺 motion 与 None |
| Weather.NativeTest `*Tsaa*:*PackagedEnvironmentCompiles*` | 9 passed | 3 目标天气 shader（含 FSReactive）；3 后端空场景/天气响应；3 后端 additive sprite 实际覆盖与 mask 清零 |
| Particle.RenderTest / Weather.RenderTest | 9 / 8 passed | 现有数据与资源冻结回归 |
| SandboxProjectTest 聚焦集合 | 8 passed | 内置材质含 motion 的 codec；通用反射编辑 TSAA、undo/redo、保存与重新加载 |
| CMake source ownership | 26 passed | `python python/tests/test_cmake_source_ownership.py` |
| 导出头 / OpenSpec / diff | passed | shader_headers --check、openspec validate --strict、git diff --check |

日志存于工作区的 `cmake-build-debug/tsaa-verification/`（构建目录，不纳入变更）。主要文件为 `tsaa-build-final.log`、`tsaa-build-modules.log`、`tsaa-native-tests.log`、`tsaa-weather-native-tests.log`、`tsaa-adaptor-tests.log`、`tsaa-rhi-tests.log`、`tsaa-editor-tests.log`。已有三方缺失 PDB 的链接 warning 未阻止构建。

复现主要检查：

```powershell
cmake --build cmake-build-debug --config Debug --parallel --target Aurora.Renderer.GpuSubmissionTest Aurora.AdaptorTest Aurora.RHITest Aurora.PipelineTest Particle.RenderTest Weather.RenderTest Weather.NativeTest SandboxProjectTest
output/bin/Debug/Aurora.Renderer.GpuSubmissionTest.exe --gtest_filter=*Tsaa*
output/bin/Debug/Weather.NativeTest.exe --gtest_filter=*Tsaa*:*PackagedEnvironmentCompiles*
output/bin/Debug/Aurora.AdaptorTest.exe
output/bin/Debug/Aurora.RHITest.exe --gtest_filter=FrameFormatFeatures.*:FrameResourceUses.*
output/bin/Debug/SandboxProjectTest.exe --gtest_filter=RepositoryCreationTest.*:WorldEditorState.EnvironmentReflectedEditUndoAndReopenPreserveInputs
openspec validate add-aurora-tsaa --strict
```

首批构建与测试分阶段执行，避免测试进程占用 dxcompiler.dll 影响 post-build 拷贝。首批连续排队用例使用默认在途配置；最大在途的后续证据见下文。没有保存高样本 reference 序列，也没有性能结论。


## 第二轮实现与验证（2026-12-06）

本轮补齐显式 reverse-Z、固定输出的一像素剔除余量、正交背景的平移/旋转策略、reset/phase 诊断，以及静态和蒙皮 motion 的显式 cook 变体。沿用现有 target 和模块边界。

`ViewDesc.depthMode` 必须与调用方的未抖动 projection 一致；切换深度模式会使历史失效。需要深度但未声明反向支持的扩展显式失败。颜色和稳定 overlay 的比较方向只转换一次，motion 使用 EQUAL，阴影仍使用自己的投影约定。

RESET 的 RGB 位色码：黑=兼容，红=首次使用/重新启用，绿=cut/reset，黄=scene/output，蓝=extent，品红=projection/depth mode，青=output mapping，白=format/单位。该模式表示 View 兼容性；局部 invalid、Unknown/reactive 和深度拒绝仍要结合 motion validity/reactive/history-weight 查看。JITTER_PHASE 在 tone map 前输出 `phase/7` 灰度，不表示像素的线性输出值。

| 检查 | 结果 | 证据范围 |
| --- | --- | --- |
| 受影响真实库/模块与测试构建 | passed | 包括 Aurora.Render、Particle.Render、Weather.Render.Static、SandboxModule、ShaderCookTool；没有新增 target |
| Aurora.PipelineTest 聚焦集合 | 28 passed | 配置、jitter、SceneViewSettings、三个 shader 目标的 TSAA/motion/selection 程序 |
| PreparedSceneTest | 21 passed | 离屏边缘保留而远处/背后剔除；原生窗口 acquire 前保守 XY；depth mode END/越界不覆盖旧 View |
| Aurora.AdaptorTest `*Tsaa*` | 2 passed | 最后合法调试枚举 round-trip；mode/debug 的 END、256、UINT64_MAX 原始 JSON 拒绝和事务性 |
| Aurora.Renderer.GpuSubmissionTest `*Tsaa*` | 6 passed | Windows 三后端；在途上限配置 8、16 包排队、失败相位保留、8 相位静止、XY 刚体/相机运动、正交/透视正向与反向、cut/resize、多 View、实例 reset 全相位、None 无 TSAA profile interval |
| 双 View 锐化隔离（包含于上述原生用例） | passed | 同相位运行 16 帧，锐化开关产生不同显示图；随后 history-weight 全图逐字节相同 |
| HDR 解析参考（包含于上述原生用例） | passed | 0、0.25、3e38 的零方差稳定累积；NaN、正负 Inf 的 history weight=0、显示黑色，恢复有限输入后可重新累积；FP32 history |
| Weather.NativeTest 分批集合 | 15 passed | 三目标 shader 与原有覆盖/清零、正交背景用例共 12 passed；reverse-Z 的粒子/天空响应和 mask 清零 3 passed |
| 真实 shipping cook / ShaderDistribution | 1 passed | Vulkan/DX12 共 208 项 requirements；TSAA 全入口及 motion SKINNED=0/1 均从迁移后的无源码产品解析，编译器为空 |
| 无源码原生宿主 | 8 passed | 4 cases × Vulkan/DX12；TSAA 首帧零贡献、后续累积；另一个 TSAA case 在 Vulkan 使用 render-pass，DX12 中不改变配置 |
| Uniform 聚焦回归 | 5 passed | 参数组、上传预算、错误资源、完整 CPU/target schema；失败诊断现在给出 block 名称、大小与字段数 |

真实 cook 使用 `python python/tests/run_shader_package_tests.py --target vulkan --target d3d12`。首次运行的 native 阶段暴露测试夹具复制 opaque variants 的错误；修正夹具后复用同一份已 cook 产品，只更新 stripped-host 的测试 executable 和 runtime DLL，运行相同 `RendererModule.ShippedProducts*WithoutCompiler` 过滤器，Vulkan/DX12 全通过。产品解析测试的输入无 `.slang`/`.slangh`，宿主无编译器；没有用开发期编译替代 products 验证。

最终证据位于 `cmake-build-debug/tsaa-verification/round2-*.log`：`round2-native-passed.log`、`round2-products-native.log`、`round2-products.log`、`round2-prepare.log`、`round2-adaptor.log`、`round2-pipeline.log`、`round2-uniform.log`、`round2-weather-reverse-passed.log`。早期失败日志保留用于区分被发现并修正的问题，不能当作最后结果。

仍未完成：全部候选取消/Indeterminate/池满/乱序与长期压力；复杂蒙皮、遮挡显露、透视天空与旋转 surface 的专项图像序列；移动雨雪/透明与物理天气质量；histogram 前置依赖、overlay/拾取/UI 的完整回归；异步统计；高样本 reference、ghosting/清晰度门槛和 1080p/1440p/4K GPU median/p95/显存实测。Metal 只有 shader 编译证据，仍未实机验收。没有提交或归档。


复现本轮关键检查：

```powershell
output/bin/Debug/Aurora.Renderer.ResourceTest.exe --gtest_filter=PreparedSceneTest.*
output/bin/Debug/Aurora.Renderer.GpuSubmissionTest.exe --gtest_filter=*Tsaa*
output/bin/Debug/Weather.NativeTest.exe --gtest_filter=*Tsaa*:*PackagedEnvironmentCompiles*
output/bin/Debug/Aurora.AdaptorTest.exe --gtest_filter=*Tsaa*
python python/tests/run_shader_package_tests.py --target vulkan --target d3d12
python python/shader_headers.py --config engine/aurora/resources.json --check
python python/shader_headers.py --config engine/weather/resources.json --context-config engine/aurora/resources.json --check
openspec validate add-aurora-tsaa --strict
```

天气首次从 inactive 切到 active 需要开发期 shader 预热；新增用例对此单次等待使用 60 秒上限，其余逐帧检查保持原有上限。上述测试没有提供帧率或 warm GPU 性能结论。

导出头检查（Aurora / Weather）、严格 OpenSpec 校验与 `git diff --check` 均通过。8 在途是配置上限；本轮未断言 GPU 实际同时驻留 8 帧，也未给出池满或显存峰值结论。

## 第三轮：P0 生命周期可靠性（2026-12-06）

本轮完成任务 2.2–2.5，change 为 20/34。保留现有目录和 target；没有 commit 或 archive。

实现修正：

- history 池增加完整 ViewId 的 `inflightFrames + 1` 上限。Reset 不再漏计仍被候选、图或 GPU 借用的 backing；同 owner/context/extent/format 且全部 borrower 已退休时才复用，否则执行有界分配或明确失败。
- `Prepare` 比较完整 FrameContextIdentity；surface revision 变化也使历史失效。pending None 边界后的候选保守从当前帧开始，失败 None 不修改 accepted，重复 Disable 不覆盖已构建候选。
- Indeterminate 通知 discarded 并停止后续提交。terminal Shutdown 先 Cancel，再 TryCollect 收齐编码任务，释放未提交 recording 后通知 discarded/回收 lease，最后等待 GPU 和 feature 退休。收齐得到的实际帧错误保留，普通清理错误不降级已有 DEVICE_LOST。

| 检查 | 结果 | 证据范围 |
| --- | --- | --- |
| 配置与实际库/模块构建 | passed | 沿用 cache；Aurora.Core.Static、Aurora.Pipeline.Static、Aurora.Adaptor.Static、Aurora.Render 及相关测试程序，无新增 target |
| Aurora.PipelineTest 聚焦集合 | 16 passed | 新增 12 项生命周期测试 + 4 项原有设置/jitter 测试 |
| 候选/兼容矩阵（上述 12 项内） | passed | 同父候选、反序发布、失败不推进、重复 View/Disable、None 交错、多 View 销毁；13 类签名变化首帧 reset、accepted 后恢复 |
| 容量边界（上述 12 项内） | passed | 单 View N+1；RGBA16/32 各自 512 MiB 边界；64 MiB pose；64 View/16384 object；第一个/第二个 image 创建失败不消费候选；持有期间不复用、释放后同 backing 复用 |
| 原生 TSAA 回归 | 6 passed | 三后端增强历史/相位失败恢复与 HDR/nonfinite；真实 Build、无 writer export 导致的 Compile、custom encode、Rejected/Indeterminate；零尺寸恢复和重复 scene settings 后相位接续 |
| 原生 GPU 生命周期 gate | 6 passed | 三后端 writer/reader GPU 阻塞与复用、Shutdown 等待；真实编码 worker 阻塞期间注入 completion failure，验证 Cancel、收齐、discard 一次、不 submit、最终退休 |
| 既有 Runtime 失败恢复 | 12 passed | 三后端 Prepare/Build/encode 失败与 device-loss 后 renderer 重建 |
| 原生后端契约 | 27 passed | Vulkan 两模式与 DX12 编码任务乱序、取消/teardown 收齐、Rejected/Indeterminate、minimized/busy/acquire 失败 |
| Aurora.Renderer.StateTest | 3 passed | Scene/View/output 世代、独立退休及显式重新绑定 |
| CMake source ownership | 26 passed | 生产源码编译 owner 检查 |
| OpenSpec / diff / 格式 | passed | 严格校验、git diff --check；新增 Pipeline 源码与测试 clang-format 检查通过，未发现原生验证日志中的 validation error |

证据按层区分：池容量单测调用生产分配策略，但用 mock image 避免以大分配冒充显存测量；原生 gate 使用真实 persistent image、timeline wait 和 completion。writer 与 reader 都提交后先释放 writer，确认 image 仍被 reader 借用；释放 reader 后 borrower 消失，下一 writer 不增加 allocation。测试 custom encoder 的 pose pin 验证通用图 payload 所有权，生产 TSAA 的 CPU pose 仅保留在 accepted/pending 快照，上传后的 GPU buffer 按图退休。

当前 Runtime 一次收齐一个编码帧；同父候选和反序发布是 TSAA 管理器契约测试，后端乱序测试是同一帧的编码任务收齐，不是跨 packet 并行提交。Acquire/零尺寸等验证由真实 scheduler 测试与 TSAA 的跳过/相位测试共同覆盖。旋转 surface 的图像质量、动态 pre-exposure、长期压力与显存峰值仍归后续专项。

验证日志位于 `cmake-build-debug/tsaa-verification/`：`p0-configure.log`、`p0-build.log`、`p0-final-build.log`、`p0-gate-build.log`、`p0-pipeline.log`、`p0-state.log`、`p0-ownership.log`、`p0-backend.log`、`p0-final-native.log`、`p0-gate-native.log`。原生验证分批通过：`p0-final-native.log` 中 TSAA 6 项与既有 Runtime 12 项通过；gate 6 项以最后的 `p0-gate-native.log` 全通过为准。早期 gate 失败源于 Custom callback 在 coordinator 同步执行、DX12 有 CustomPass 时整图串行；最终取消用例使用无 CustomPass 的真实 raster worker gate，未放宽超时或修改生产并行策略。

复现本轮核心验证：

```powershell
cmake -S . -B cmake-build-debug
cmake --build cmake-build-debug --config Debug --parallel --target Aurora.PipelineTest Aurora.Renderer.GpuSubmissionTest Aurora.Renderer.StateTest Aurora.Render
output/bin/Debug/Aurora.PipelineTest.exe --gtest_filter=SceneTsaaLifecycleTest.*:SceneTsaaTest.*
output/bin/Debug/Aurora.Renderer.GpuSubmissionTest.exe --gtest_filter=*Tsaa*:*PersistentImageAndPoseBorrowersOutliveWriterUntilReaderCompletes*:*TerminalCompletionFailureCancelsEncodingBeforeDiscardAndRetirement*:*FeaturePreparationFailureNeverRecordsAndStillRetires*:*B13FeatureBuildFailureDiscardsTheFrameThenRetires*:*EncodingFailureDiscardsOnlyTheFrameAndFollowingFrameCanRender*:*DeviceLossDrainsAcceptedPacketsAndAllowsAReplacementRenderer*
python python/tests/test_cmake_source_ownership.py
openspec validate add-aurora-tsaa --strict
```

本轮没有修改 shader 或重新 cook，第二轮 shipping 产品验证记录仍保留。后续待办为基线/诊断、运动/场景/编辑器专项、质量/性能/长期压力，以及 Metal 实机验收；本轮结果不替代这些工作。

## 第四轮：诊断与专项验证（2026-12-07，进行中）

本节记录新增实现、测试入口及分批原生证据。3.2、3.4、4.4、5.4–5.6 已验证，tasks.md 更新为 26/34，剩余 8 项。天空、透明/天气专项仍在复验；画质参考的测量域问题已确认，质量、性能和长期结果不能提前视为通过。先前记录保留，最终状态以本节末尾追加证据及 acceptance.md 为准。未 commit、未 archive。

### 实现变更

- 新增 `SceneTsaaDebug::REJECTION_REASON=7`，0–6 的既有值不变；`SceneTsaaRejectReason` 的 0–8 编码由 C++ 权威常量导出给 shader。有限当前输入、无历史、未知响应、无效 motion、越界、无效 history、深度不匹配与 reactive 的硬拒绝共享同一 resolve 路径，显示与统计不另写一套判断。颜色、优先级与 `ACCEPTED` 的边界见 design 第 10 节。
- `SceneTsaaSettings.statistics` 默认 false，接入现有 metadata/序列化及冻结设置；开启后追加 `scene.tsaa.statistics` 图内 pass，输出 reason、最终 history weight、motion validity 的原始 RGBA8 编码。统计不经过 tone map，也不写入 history。
- 增加 renderer 通用 `CollectImageStatistics` 和 `FrameCompleted.imageStatistics`。请求按 feature+完整 ViewId 唯一，冻结 extent 与 named uint64 值；accepted 后随真实 submission 保活，GPU 成功完成后才 Map 并计算 256 桶红通道直方图和四通道总和。失败、取消、Rejected/Indeterminate 或无工作帧不产生统计；Map 失败显式报告。
- 统计 readback 有 64 MiB/帧、64 请求/帧、16 metadata 项/请求的上限，并与 viewport readback 共用 runtime 帧预算。静态审查发现 Import 成功、Copy 因 pass 容量不足失败时可能留下未计费 buffer，已改为复用 `FrameGraphBuilder::CheckPassCapacity`，在分配/import 前预检。`TakeImageStatistics` 使用显式 swap 清空，不依赖 moved-from vector 的状态。
- `MeasureSceneColor` 在同一 View 的所有 scene contributor 完成后、TSAA resolve/锐化/曝光之前调用；仅实际 HDR 路径调用。只读 wrapper 对 color、depth、temporal response 的 Raster/Fullscreen、Copy、Compute、Custom 写入统一拒绝。测量输出由扩展自行声明，未增加 Histogram 算法、适应状态或自动曝光产品功能。
- `TsaaParams.exposure.xy` 分别指定 Pcurrent/Pprevious，shader 在读取 history 时应用一次比率，随后进行亮度比较、clipping/blend；非法 P/溢出比率硬拒绝。生产 Scene 路径仍固定 P=1，新增比例变化只用于显式合成输入和契约验收，不宣称已实现动态 pre-exposure。
- 增加 init-only `RendererInitInfo.transientPoolBytes`，默认 256 MiB、合法范围 `(0,4 GiB]`。provider 拒绝 0/超界值，经 Runtime 的 Instance descriptor、`CreateDevice(DeviceInit)` 与 `Device::Init` 传入三个后端 OnInit 的既有 transient pool。Instance/Device 也检查边界，未新增运行期 setter、target、编译 owner 或池回收策略。预算是包括在途 borrower 的逻辑 buffer/texel 字节，不是物理驻留；与 TSAA persistent history 的 512 MiB 和对象/pose 快照 64 MiB 独立。Performance fixture 显式设 512 MiB transient 并记录配置，Quality/LongStress 保持默认 256 MiB。

统计附带的 `historyBytes/historySlots/snapshotBytes` 是构图时整个 Scene feature 池/版本集合的逻辑值，`phase/resetReason` 属于当前 View 候选；不同 View 的 aggregate 值不能相加当作显存。`historyBudgetBytes/snapshotBudgetBytes` 同帧冻结用于比较。统计增加图像、copy 和 completion 后 CPU 扫描成本，正式 GPU 计时段关闭它，仅在计时前后单独采样。

### 新增验证入口与已确认小项

| 范围 | 已加入的用例或采集入口 | 当前状态 |
| --- | --- | --- |
| 统计构图 | `FrameGraphComposition.ImageStatistics*`：identity/格式/extent/metadata/重复请求、溢出预算；pass 容量耗尽后重复请求不残留 buffer、sealed 拒绝、Reset 后恢复及有效图分析 | **3/3 passed**，见 `p1-statistics-contract.log` |
| transient pool 配置 | `TsaaAcceptance.TransientBudgetConfigurationAndSessionRestart`：provider 的 0/4 GiB+1/UINT64_MAX 拒绝；255 字节预算拒绝 256 字节图像后仍可完成 64 字节 clear；新 session 的 256 字节池与 4 GiB 上界完成 256 字节 clear；恢复默认后在分配前拒绝超过 256 MiB 的图像并继续完成小图 | **Windows 三后端 3/3 passed**，见 `p1-resolve-quality.log`；仅此预算小项，不代表 Quality 或同批全部用例通过 |
| Resolve 数值与原因 | `TsaaResolveNativeTest`：P 比率 1、1/4、4 及等价不同 P 输入；无效当前/history/motion/P、四 tap 深度、reactive/unknown 的精确 bins；固定当前 HDR 测量顺序、非法 meter 写拒绝及后续相位恢复、非 HDR 不调用 | **15/15 passed**（Resolve/Meter）及后继精确原因/depth 消费 **6/6 passed**，见下文集中记录 |
| 真实蒙皮与兼容性 | `RendererRuntimeTest.TsaaSkinnedAcceptedPaletteAndIncompatibleSurfaceCoverage`：真实 SKINNED 双骨骼 palette；View 跳过时采用 accepted pose；缺 previous、teleport、instance/skin/mesh/material/LOD 变化及缺 motion 回退 | **Windows 三后端 3/3 passed**，见 `p1-editor-skin-v3.log/.xml`；不宣称支持任意 CPU/WPO 变形 |
| 遮挡与坐标 | `TsaaDisocclusionPreviousDepthNearPlaneAndHistoryFootprint`、`TsaaMotionUsesAllSurfaceRotationsAndMirrorsAtAcquiredExtent`、`TsaaNativeAcquireExtentChangeSkipsFrozenFrameAndSeedsNewMapping`：显露/遮挡、previous-camera depth、near-plane、UV/tap 越界、八种映射与实际 acquire extent 变化 | 遮挡 **3/3**、独立八映射 **3/3**、signed previous-depth 跨相机平面 **3/3 passed**；native acquire 为 **Vulkan 2/2 passed、DX12 probe skip**，范围见下文 |
| 编辑器隔离 | `TsaaOccludedOutlineAndUiRemainOutsideAcceptedHistory` 与 `EditorHostNativeTest.TsaaPickingTokensAndGizmoGeometryStayUnjittered`：遮挡 outline、双 View history 对照、UI alpha、八相位 gizmo 点集/handle 与 picking snapshot/token 稳定 | outline/UI **3/3**、原生编辑器 **3/3 passed**；编辑器最终证据分布于 `p1-editor-v2` 和 `p1-editor-skin-v3` |
| 天气与透明 | Weather 原生用例新增移动 alpha/premultiplied/additive sprite、雨雪 atlas、解析天空/雾、连续风和 lighting-cache 变化、透视方向天空；保存同帧 None 对照与 ROI | **27/27 passed**；atlas RenderFrame 不替代 weather solver，稳定方向天空测试扩展不代表生产天气已变为 stable |
| 质量/性能/压力 | `TsaaAcceptance.Quality/Performance/LongStress`、`python/tests/tsaa_acceptance.py` 与 [acceptance.md](acceptance.md) 固定协议 | 质量三后端原门槛全部通过；性能复验与正式长压仍进行中，分项证据见后文 |

固定质量入口保存 320×180 None/TSAA 及同帧 1280×720 None 的空间 reference、逐帧统计与清单。旧 protocol=1 在显示域下采样，已确认不适合比较 HDR 重建；protocol=2 改为真实 HDR 图像先做 GPU 4×4 平均，再使用生产 tone map，原始失败证据和数值门槛均保留。性能入口覆盖 1080p/1440p/4K、None/TSAA 与 outline 对照、warm median/p95，采集实际逻辑池值及 DXGI 当前进程内存；这些字段不能冒充 TSAA 独占物理驻留峰值。长期入口至少 1800 秒才有正式资格，短运行只能标记 harness/smoke；逐 GPU 完成推进的压力入口也不替代第三轮的并发 writer/reader gate。完整固定门槛、命令和产物含义以 acceptance.md 为准，结果由统一执行者追加。

预算证据来自 `cmake-build-debug/tsaa-verification/p1-resolve-quality.log` 中 `Windows/TsaaAcceptance.TransientBudgetConfigurationAndSessionRestart/0`、`/1`、`/2`，分别为 Vulkan dynamic、Vulkan render-pass、DX12；复现过滤器为 `--gtest_filter=Windows/TsaaAcceptance.TransientBudgetConfigurationAndSessionRestart/*`。测试通过 renderer 实际创建的 device 和原生 frame context 编译/提交 clear，确认配置传到真实 pool；默认边界用例的 8192×8193 RGBA8 图像在逻辑字节检查时拒绝，不实际分配该大图。该证据不包含 Metal 原生运行、4K 性能或显存峰值结论，也不改变 tasks.md 的勾选状态。

首次集中编译已暴露两处新增测试类型问题：`IndexType` 同时存在于 sky 与 aurora 命名空间，以及 `Vector2` 没有供 vector 比较使用的 `operator==`。已分别限定 `sky::aurora::IndexType::U16`，并改为逐点 x/y 比较；修正后实际构建与对应原生用例均已通过，见下文最终证据。范围格式化和 `git diff --check` 仍独立记录，不把静态检查当作原生测试通过。

尚待结论：天空/透明/天气的剩余原生断言、三目标 shader/schema/cook 重验、真实 HDR reference 与固定质量门槛、真实性能与长期结果、Metal 实机。当前物理天气仍保守整 View reactive、没有介质 motion；自定义 alpha-test/WPO/CPU 变形仍需覆盖匹配 motion provider，缺失时保守拒绝。此前记录中的“逐像素原因/异步统计尚未实现”由本节更新为“代码及 Windows 集中原生验证已完成”，不回写或覆盖先前批次证据。


### 第四轮集中验证进展（2026-12-07）

- 现有 Debug 全目标构建通过（`p1-build-all.log`），包含 SandboxModule/SandboxEditor、Aurora/Weather/Particle 的真实库与模块；没有新增 target。CMake source ownership 26 项通过（`p1-source-ownership.log`）。
- 通用统计构图 3/3、配置反射/序列化 2/2 通过（`p1-statistics-contract.log`、`p1-reflection.log`）。早期 Pipeline 聚焦 19/19 包含数值/生命周期与三 shader 目标；其后 shader 错误路径修正仍需最后一次 MSL/cook 重验。
- `p1-resolve-quality.log` 的 15 个 Resolve/Meter 原生用例全部通过（每模板覆盖 Vulkan dynamic、render-pass、DX12），包括四组 P 比率、真实当前 HDR 计量、对 color/depth/reactive 的写入拒绝与恢复、非 HDR 不计量；同批三个 Quality 采集失败是测试 JOINTS 使用不支持的 U_RGBA32，已改为 U_RGBA8 后重新采集。
- `p1-quality-motion-v2.log` 的精确原因和 FSDepth 后继消费共 6/6 通过：22 种输入包括比例下溢/溢出、reactive NaN/±Inf；非有限 reactive 的深度 seed 为 -1，后续 Resolve 不接受。shader 同时修正 previous signed depth 先插值、片元再 abs；跨相机平面回归修正测试上传对齐后已在 `p1-editor-skin-v3` 通过 3/3。独立八种映射期望表 3/3 通过。
- `p1-scene-editor.log` 中遮挡显露 3/3、outline/UI history 隔离 3/3、真实 Vulkan acquire extent 变化 2/2 通过；后者 DX12 参数明确 skip，仅是 Vulkan surface/acquire probe，不把它算作 DX12 同场景实测。
- 编辑器首次 60 秒等待失败已保留。独占复验 `/0` 通过（`p1-editor-v2.log/.xml`）：首次实际 GPU 完成 63.774809 秒、976×631、八相位及拾取/gizmo 检查完成；15 次拾取最大 795.8089 ms。首帧路径存在同步材质编译与进程级 Slang 编译锁；这是首帧实际测量，不是 warm 性能。其余两条后端已在 `p1-editor-skin-v3.log/.xml` 通过，具体测量见下表。
- 天气 v1 保留地平线硬边跨当前重建核的差异和未解析云噪声导致的无风动失败。修正仰视/步长/空间尺度后的 physical-wind-cache `/0` 通过（`p1-weather-wind-v2.log`），原 ROI 与 max≤4/MAE≤2 不变，实际 max=1、MAE=0.0976562 byte、历史权重均为 0；其余天气专项仍待复验。
- 三后端 Quality-v2 原生采集均完成，但旧 reference 是 tone map 后 box，与 TSAA 的 HDR 重建顺序不同，不能用该失配 oracle 判定最终质量。原图、指标和失败保留在 `acceptance-v2`。固定二值细线 ROI 的独立诊断显示：1/4 覆盖原 reference=89，按已知 HDR 先平均应为约176.09，TSAA=177；域修正可解释43.24%残差平方和，背景侧宽亮 fringe 仍是实际问题。正在实现真实 GPU HDR 4×4 box 后调用生产 tone map 的 reference；场景与质量门槛保持不变，推导图不替代真实参考。

此时仍未完成最终画质、性能、长期压力及 shader cook 重验。Metal 无可用实机，按用户要求保留待验收。临时失败日志与部分中止的旧版 Weather 运行不计为通过。


### 第四轮坐标、蒙皮与编辑器最终证据（2026-12-07）

本批将 3.2、3.4、5.5 标为完成，合计 **26/34，剩余 8 项**。`p1-editor-skin-v3.log/.xml` 为 **8/8 passed**：编辑器 Vulkan render-pass / DX12 两项、真实蒙皮三项、signed previous-depth near-plane 三项；编辑器 Vulkan dynamic 另见已通过的 `p1-editor-v2.log/.xml`。未修改质量门槛，未 commit/archive。

| 原生编辑器路径 | 首次实际 GPU 完成 | 完成 extent | 拾取样本 | 拾取 p50 / p95 / max |
| --- | --- | --- | --- | --- |
| Vulkan dynamic | 63.774809 s | 976×631 | 15 | 262.8193 / 795.8089 / 795.8089 ms |
| Vulkan render-pass | 62.557716 s | 976×631 | 15 | 264.1406 / 788.3829 / 788.3829 ms |
| DX12 | 61.887199 s | 976×631 | 15 | 15.8684 / 63.6436 / 63.6436 ms |

编辑器先确认 GPU 完成的统计与实际 viewport extent 一致，再检查八个已完成相位中的 picking scene/camera/layout token、逐点 gizmo 坐标/handle 和真实选择结果。首帧独立采用有界 180 秒窗口，后续逐步等待仍为 10 秒；原 60 秒失败日志保留。fixture 采用同步材质源，Lit 的 opaque/shadow 各有四组 SHADOWS/IBL 组合，TSAA 另编译五个程序，Slang 编译由进程级锁串行；这是冷启动耗时的调用链依据，不是各编译阶段的计时，也不是 warm GPU 性能结论。

蒙皮最终版本使用真实 `SKINNED`、两个骨骼及 `U_RGBA8` joints。局部骨移动用独立八项 jitter X 表、表面 tap 与插值、Reinhard/sRGB 解析值约束像素（±1 byte），保留 XY 运动和静止断言。mesh/material 切换先等确切版本 RESIDENT；销毁后等待确切 EntityDestroyed，重新供给可能被 catalog 回收的资源后再创建新 generation，确认 INVALID_MOTION 和恢复。缺 motion 用例先以 composite 中心确认白色 opaque 覆盖，随后断言全 64×48 UNKNOWN_RESPONSE 及 history weight=0；不把稳定背景当成失效覆盖，也不宣称任意 CPU/WPO 变形已具备 motion。

跨 previous 相机平面的三角形用真实 Motion raster 验证 signed Z 插值后再 abs：选定可见片元的旧相机深度与历史相符、history weight 保留，拒绝原因显示 ACCEPTED，新增显露区域仍存在 INVALID_MOTION。旧夹具 42 字节上传不满足四字节对齐，现尾部补至 44 字节而 index range 保持 6 字节；失败日志保留，不能把该上传失败当作 shader 结果。

坐标证据来自 `p1-quality-motion-v2.log/.xml` 的八映射用例 **3/3 passed**。期望为八项显式 XY 位移表，未调用生产 `ViewportMapping::ToImage` 计算 oracle；实际 GPU 图同时验证 Vulkan/DX12 的 native flip、旋转/镜像与 resize 后相位。`p1-scene-editor.log` 中真实 native acquire extent probe **Vulkan 两模式 2/2 passed**，DX12 参数明确 skip。decorator 的八映射图像证据与 native acquire probe 分别成立，不宣称已测八种真实旋转显示设备。

原生窗口 prepare 的保守 XY 成本以已有 `PreparedSceneTest.TemporalNativeOutputKeepsScreenCoverageUntilAcquire` 固定 fixture 记录（`round2-prepare.log`）：两个 X=20 的候选中普通路径保留 0，temporal native 路径保留 1 个深度有效候选，背后候选仍被剔除；另一 View 无额外 draw。即此 fixture **多保留 1 个 CPU prepared candidate**。该差值不是窗口 GPU 提交数量、GPU 毫秒或显存实测；窗口剔除优化及真实性能仍留在 7.2。

遮挡显露与 outline/UI 隔离各 **3/3 passed**（`p1-scene-editor.log`）：双 View 同相位对照、可见/遮挡 outline、UI alpha 变化及移除后的逐字节 history-weight 一致，结合编辑器测试完成 5.5。3.5 仍等待透视/正交天空专项，1.1/7.1 仍等待真实 HDR reference 与当前重建核验证；本批不推进这些任务。

### HDR 参考修正与当前重建核（2026-12-07）

原 protocol=1 在 tone map/sRGB 之后对显示字节做平均，与 TSAA 在 HDR 中重建的测量域不同。protocol=2 改为高分辨当前 HDR 在 GPU 精确做 4×4 box，再使用生产 tone map；场景、ROI、采样数和质量门槛保持不变。`acceptance-hdr-baseline` 保存原 1.5 核的三后端原始图、统计、分析、源 shader 与二进制 SHA256。三个采集 GTest 通过，但三个 Python 质量分析均为 **5/6 门槛通过，遮挡显露失败**，不能将采集成功当作质量通过。

Vulkan dynamic 的原核 static edge RMSE 为 TSAA 0.166675 / None 0.180768，camera edge 为 0.162785 / 0.176912，camera temporal residual 为 0.103964 / 0.134121；其余后端仅有微小浮点差异。三个后端的 disocclusion MAE 都为 **0.0677014，超过 0.06**，None 为 0.0554567。固定显露 ROI 的绝对误差 90.48% 来自过亮，零覆盖背景占误差 77.58%；结合静态细线背景亮边，定位为当前重建的空间展宽，不能归因为旧遮挡颜色拖尾。门槛全表见 `acceptance-hdr-baseline/quality-gates.csv`。

原 1.5 核在零 jitter 时每轴权重为 `[0.2,0.6,0.2]`，引入额外低通，而且非零 jitter 时不保持一阶矩。真实 FP32 resolve 输出的常量测试通过，线性渐变和脉冲测试失败（`p1-hdr-baseline.log/.xml`）；最大观测线性误差约 0.009412，零 jitter 的单位化脉冲二阶矩为 0.4 而非 0。生产代码只将当前颜色权重改为单位支撑 tent，完整 3×3 的 variance、reactive、有限性与最近表面检查及全部 history 策略保持原值。

修正后的常量、线性渐变和脉冲响应在 Vulkan dynamic、render-pass、DX12 **9/9 passed**（`p1-unit-kernel-{0,1,2}.log/.xml`），覆盖零 jitter 与八个 Halton 相位、边界常量和 HDR 脉冲，绝对 FP32 容差 1e-5。该批使用既有测试二进制及显式同步、SHA256 一致的最终 shader 资产；随后仍统一构建其他实现变更。完整图像复采位于 `acceptance-hdr-final`，须由同协议 Python 分析单独判定，不由这九个数学测试替代。

最终三个 Quality 采集和三个独立 Python 分析均通过，每个后端六项锁定数值门槛全部满足，cut 首帧 history weight 总和为 0。每后端 192 张 None 和 192 张真实 HDR reference 与 baseline 逐字节相同，共 **1152 张配对控制图未变**。Vulkan dynamic 的结果如下；其他后端的逐项实数见 `acceptance-hdr-final/quality-gate-comparison.csv`。

| 指标 | None | 原 1.5 核 | 最终单位核 | 原门槛 |
| --- | ---: | ---: | ---: | ---: |
| static edge RMSE | 0.180768 | 0.166675 | 0.106661 | 0.175651 |
| camera edge RMSE | 0.176912 | 0.162785 | 0.103704 | 0.189679 |
| camera temporal residual | 0.134121 | 0.103964 | 0.141664 | 0.144748 |
| rigid edge RMSE | 0.180222 | 0.166433 | 0.106496 | 0.215098 |
| skinned edge RMSE | 0.180617 | 0.165948 | 0.106217 | 0.215553 |
| disocclusion MAE | 0.055457 | 0.067701 | 0.032504 | 0.060000 |

空间展宽与显露误差明显下降，但不能概括为所有时域指标改善：camera temporal residual 比 None 高约 5.62%，仍满足原门槛，距离门槛约 2.13%；移动金属 ROI 的 temporal residual 为 0.004433，None 为 0.002785，原核为 0.003711。移动高光仍是后续质量优化方向，未新增或放宽门槛。最终 SPIR-V / DXIL / MSL shader 编译 **3/3 passed**（`p1-final-shader-targets.log/.xml`）；MSL 编译仍不替代 Metal 实机。

### 天气、透明与天空最终验证（2026-12-07）

`p1-weather-final-{0,1,2}.log/.xml` 每个后端 **9/9 passed，共 27/27**。覆盖既有空场景/reactive、粒子覆盖、reverse-Z、正交平移/旋转，以及新增移动 additive/alpha/premultiplied、雨雪 atlas、解析天空/雾、物理风动/cache 和透视方向天空。新增断言还验证 None 画面的已知颜色、确实发生的变化，以及未覆盖区域恢复有效历史，避免颜色贡献丢失时仅凭两路同黑通过。

已从 294 张原始 PPM 独立复算全部 300 条 CSV 指标，结果一致。三后端相同，以下误差以 **0–255 字节**计；原门槛为 max≤4、MAE≤2，须拒绝的 history-weight 诊断值≤1，实际均为 0。

| 专项 | 最大通道差 | 最大 ROI MAE |
| --- | ---: | ---: |
| additive / alpha / premultiplied | 1 / 1 / 1 | 0.277778 / 0.157407 / 0.361111 |
| rain-snow atlas | 1 | 0.666667 |
| analytic sky/fog | 0 | 0 |
| physical wind/cache | 1 | 0.0820312 |
| perspective directional sky | 1 | 0.0406901 |

风的连续三步分别改变 999/850/574 个 None 像素；固定时间后 density 与 lighting 修改各改变 1024 个像素，排除风动画掩盖 cache 输入未消费。方向天空全图非黑，平移仅 2 个 ROI 像素有 1 字节差，小旋转改变 1024 个 ROI 像素；旧视锥外区域拒绝历史。数据、源图 SHA256、逐行复算和限制在 `acceptance-final-validation/weather-summary.{csv,json}`。

这些测试验收保守响应，不声称物理天气有介质 motion；物理天气仍整 View current-only。雨雪输入为确定性粒子 RenderFrame，并非 weather solver 集成；方向天空为声明 STABLE 的测试扩展，生产 weather sky 仍 reactive。天气参考是同帧 None，不是空间超采样参考。

### 资源高水位与 DX12 4K 回读修复（2026-12-07）

在 `SceneTsaaRenderer` 实例的每个实际增长点计量 history bytes/完整 slots/snapshot bytes 高水位；释放、discard、Reset 与随后失败的候选不回滚峰值，新实例才从零开始。包括 color 已分配而 depth 失败的临时字节，完整 slot 则须两者都成功。此为逻辑计量，不是驱动分配对齐、独占 VRAM 或累计分配量。新三项生命周期统计回归连同原十二项及四项配置/数值测试 **19/19 passed**（`p1-highwater-tests.log/.xml`）。

主性能首轮两 Vulkan 路径通过，DX12 在第 1420 sequence 的 4K TSAA 统计探针失败，原始 `p1-performance.log/.xml` 保留。原因是 DX12 对所有图像复制都无条件使用默认 **16 MiB scratch**：4K RGBA8 需要 **33,177,600 bytes（31.640625 MiB）**，而目标 offset=0、rowPitch=15360 本已满足原生对齐。此预算独立于 512 MiB transient pool；增加 transient 预算不能修复该失败。

DX12 现对合法 native offset/pitch 直接执行 buffer↔texture copy；非对齐请求继续原 scratch 重排，并补 requested/used/budget 错误信息。明确检查 native pitch 的整数范围和 buffer 足迹，保持原 row-padding、partial mip/layer、状态与所有权约束。新五项与旧两项原生回归 **7/7 passed**（`p1-direct-copy-tests-v2.log/.xml`），包含零 scratch 的完整 4K 双向图案、非零 offset/padded pitch/partial 区域全字节 guard、非对齐回退、OOM 同 lease 回滚恢复及 4 GiB stride 拒绝。首轮唯一失败为测试把公开 Compile 层的 COMPILE_FAILED 与上下文诊断误认为另一错误形式，实际无提交、旧输出不变与恢复均成功；修正测试契约后通过，未改生产错误码。

修复后 DX12 主性能完整采集及独立分析通过（`p1-performance-dx12-v2.log/.xml`、`acceptance-dx12-direct/dx12/performance`）；原失败目录不覆盖。三后端 1080p/1440p/4K 四模式结果、逻辑高水位与实际进程内存见 acceptance.md 及 `acceptance-final-validation/performance-three-backend-summary.{csv,json}`。C++ 为 Debug，shader optimization 未显式指定、采用部署 Slang/backend 默认；不能把较高 GPU 成本简单归因于 Debug。此处通过指证据完整和预算满足，不代表有未声明的帧时间目标已经达标。

### 原生窗口 XY 成本最终验证（2026-12-07）

`p1-native-xy-v2.log/.xml` 三后端 **3/3 passed**，当时的独立 `--kind native-xy` 分析通过；后续审查发现 DX12 的进程级 debug layer 未可靠关闭，因此 v2 DX12 性能证据作废，Vulkan 两路径仍有效。固定 1080p 原生窗口包含 1 个可见及 1024 个 XY 屏外、深度有效物体，测试专用 off/on/on/off 四段各预热 32 帧、测量 120 帧；实际 prepared、opaque commands/instances、motion commands/instances 均为 off=1、on=1025。生产保守策略没有改变。各段结束另取同 phase=0 的 native tone-map 镜像，12 张图均非空、尺寸正确且逐字节相同；这些非性能证据仍有效。

| 后端 | GPU total median 增量 | p95 增量 |
| --- | ---: | ---: |
| Vulkan dynamic | 0.158560 ms | 0.211330 ms |
| Vulkan render-pass | 0.228990 ms | 0.212410 ms |
| DX12 v2（性能证据作废，待重采） | 0.123900 ms | 0.122880 ms |

原始 1440 行 GPU 样本、实际计数、汇总、图像及独立分析保存于 `acceptance-native-xy-final/<backend>/native-xy`。此为固定场景、逐帧等待完成的 GPU timestamp 成本，不是 CPU prepare 延迟、稳态吞吐或 Present 延迟。初次 v1 因 SceneFeature 内部验证需要合法 conservative 标记而失败；v2 仅在测试 wrapper 的 consumer payload 副本归一化该标记，原始 CPU prepare A/B 输入及其他数据不变，未放宽生产校验。

DX12 的 SetUp 先启用 debug layer 后重新创建 validation=false 设备，无法撤销进程级开关。夹具已改为首个设备创建即禁用，并在计时前要求 `QueryInterface(ID3D12InfoQueue)` 返回 `E_NOINTERFACE`，结果写入 metadata；分析器缺此证据即拒绝 DX12。主分辨率性能 fixture 原本就在首次创建前关闭 validation，不受该问题影响。7.2 等待 fresh process 独占重采，不用 v2 作最终 DX12 成本结论。

### 最新 shader 产品验收（2026-12-07）

`python python/tests/run_shader_package_tests.py --target vulkan --target d3d12` 完整执行通过，日志为 `p1-final-shader-package.log`。使用当前源文件真实 cook，再从迁移后的无 `.slang`/`.slangh` 产品目录解析，宿主剥离编译器；`ShaderDistribution` **1/1 passed**，两个后端各四项原生消费者共 **8/8 passed**，没有 skip。覆盖普通 scene、compute/fullscreen、TSAA 首帧/历史及 Vulkan render-pass。该批与三个正式长压进程并行，为正确性验证，不提供计时性能结论。

最终单位重建核与当前生产实现再次运行数值/依赖/旧场景回归，`p1-final-resolve-runtime-{0,1,2}.log/.xml` 各 **8/8 passed，共 24/24**。包括 pre-exposure 比例、精确拒绝原因、非有限响应不可 seed history、计量读取 TSAA 前全部贡献、禁止写计量输入及拒绝恢复、Non-HDR None/HDR 切换，以及 accepted history/cut/resize/missing motion 和 HDR 常量/NaN/Inf。先前九项当前重建数学测试已单独通过，本批未重复。三后端并行且与长压重叠，结果仅用于正确性回归。

### 正式长期稳定性（2026-12-07）

`p1-long-final-{0,1,2}.log/.xml` 三项原生长压全部通过，`acceptance-long-final/<backend>/stress` 经最终分析器 `--kind stress --require-long` **3/3 passed**。三进程并行，期间执行真实产品 cook/宿主验证与 24 项非计时回归；这批不是独占性能测量。请求时长为 1800 秒，结束时完成当前 128 帧周期，实际结果如下。

| 后端 | 实际时长 | 完成压力帧 | 统计周期 | PrivateBytes 中位增长 |
| --- | ---: | ---: | ---: | ---: |
| Vulkan dynamic | 1800.61 s | 20864 | 163 | 0.246094 MiB |
| Vulkan render-pass | 1805.14 s | 20736 | 162 | 0.945313 MiB |
| DX12 | 1805.61 s | 15488 | 121 | 约 1.49219 MiB |

三个后端均零失败、正常 stopped，submitted=completed=压力帧数+一次初始化。每周期两个 View 完整且最后一帧包含于统计；历史逻辑高水位均为 **17,971,200 bytes / 4 slots**，快照 **45,728 bytes**，transient 峰值 **32,256,556 bytes**，query 为 Vulkan **624 bytes**、DX12 **1248 bytes**。全部低于固定预算，PrivateBytes 增长远小于 64 MiB 门槛。源 shader、运行二进制/后端 DLL SHA256 和并行负载范围存于 `run-manifest.json`；精确 CSV 与分析结果保留。

入口按帧等待真实 GPU 完成，证明持续 toggle/resize、双 View 复用与资源有界；不以 inflight=2 配置冒充两帧同时在途。N+1 与真实 writer/reader 并发退休另由 P0 原生 gate 证据承担。7.3 完成，6.5 Metal 保留待实机。

### DX12 独立性能重采与收尾（2026-12-07）

`p1-final-validation-build.log` 增量构建通过，覆盖 Aurora.DX12、Aurora.Renderer.GpuSubmissionTest、Aurora.Render、Particle.Render、SandboxModule、SandboxEditor。所有其他原生验证与构建退出后，用全新进程仅运行 DX12 native XY；`p1-native-xy-dx12-final.log/.xml` **1/1 passed**，`acceptance-native-xy-dx12-final/dx12/native-xy` 的最终分析器 **PASS**。

实际 native device 查询 `ID3D12InfoQueue` 返回 **E_NOINTERFACE（-2147467262）**，480 行 ABBA 样本、五项实际 draw/instance 计数、extent 与 phase=0 的四张非空且逐字节相同图像均通过。GPU total off/on median 为 **3.383300 / 3.502080 ms**，p95 为 **4.891650 / 5.035010 ms**；从 CSV 独立重算的分位数差为 **0.118780 / 0.143360 ms**（原生 summary 的 median 差为 0.118784 ms，4 ns 差异来自十进制序列化精度）。opaque median 增量 **0.020480 ms**、motion **0.079872 ms**。旧 v2 DX12 不参与最终成本结论，其原数据保留。

7.2 据此完成，总计 **33/34 项**，仅 Metal 实机待环境。最终 spec 同步明确默认 256 MiB、合法 `(0,4 GiB]` 的 transient 初始化配置，以及 history/snapshot 实际高水位、失败候选和 Reset 后保留峰值的契约；对应实现与原生/生命周期验证已经完成。后续优化重点为移动高光时序、4K GPU 成本和原生窗口保守 XY 工作量，物理天气仍无介质 motion；未自动启用 TSAA，未 commit/archive。

### 全量改动 Review 与修复（2026-12-07）

本轮审阅覆盖当前 TSAA 的生命周期/prepare/提交与退休、motion/resolve/shader 产品、共享扩展与天气/粒子、RHI/复制/能力声明、反射/编辑器、构建归属及验收工具。并行检查后交叉复核。以下问题已定位并修复；最终构建与验证结果记录于后续段落。

| 级别 | 触发与影响 | 修复与回归 |
| --- | --- | --- |
| P1 | 同一包将存活 View 移到新 Scene 并销毁旧 Scene，Runtime 先 Build 再 Retire；旧实现按 View 清理连带删除新 Scene 候选，历史反复重置。 | 按完整 SceneId 删除 accepted/pending 版本，保留新 Scene 版本和发布序号；CPU 覆盖候选/已接受两种顺序，三后端原生用例验证 reset 后 phase 1/2 正常累积。 |
| P1 | 后续响应贡献者可用 CLEAR/DONT_CARE 清除已有 mask，或通过 resolve/copy/直接 WRITE 绕过附件保留约束，造成无效历史被复用。 | 所有共享 color/depth/reactive 保留入口统一检查；Build 保留 LOAD/STORE 和合法 READ_WRITE，拒绝覆盖式 resolve/copy/WRITE；Meter 仍只读。原生回归覆盖重叠响应并集、21 种非法操作及每次拒绝后的恢复。 |
| P2 | motion pass 继承 material blend/writeMask，可能没有写全 motion、前深度或 validity。 | motion 元数据强制关闭 blend 并写全通道；opaque 自身混合或缺少可匹配 depth/motion 时保守 current-only，验证 accepted pose 和兼容性失效。 |
| P2 | 每个 opaque draw 线性查找 motion draw，匹配成本 O(N²)，且重复身份含糊。 | 建立完整 Scene/Entity index+generation 的有序索引，匹配 O(N log N)，重复身份显式失败；覆盖重排与重复输入。 |
| P2 | SceneViewInput 整块复制带 bool 的 TSAA 设置，尾部填充字节使同语义输入的 payload 不确定；全量 Adaptor 四项完整字节断言暴露此问题。 | 私有输入采用明确的 32 位 wire 字段和显式转换/校验，保留公开 bool 与反射类型；保留原字节比较，补填充字节污染及非法输入回归。 |
| P2 | Compute 的 R32/D32 binding 未像 Raster 一样验证 float1 reflection，可接受错误组件数或标量类型。 | Compute 增加标量类型与组件校验；正反组合共 24 种覆盖。 |
| P2 | Metal 对新增 R32F 无条件声明线性过滤，可能超过真实设备能力。 | 与 RGBA32F 一样依据 supports32BitFloatFiltering 返回能力；本轮仅源码审阅，仍待 Metal 实机编译和验收。 |
| P2 | 验收工具只信 summary，可让非有限/缺失/负计数或被低报的资源峰值绕过预算门槛。 | 从逐周期样本重算 transient/query/内存峰值和增长，验证固定配置；原生性能夹具检查有限时间及必需 pass 标签，增加 6 项分析器回归。 |

未新增模块、target 或目录搬迁，Aurora/Particle/Weather 归属与依赖方向保持原契约。未改 shader 公式或放宽质量门槛。当前 PC GPU 成本仍按已有固定场景报告，不把验证通过解释为帧时间优化完成。

最终生产构建 `review-final-build.log` 退出 0，覆盖 Pipeline/RHI/Core/Adaptor、Renderer GPU/Module test、Aurora.Render/DX12/Vulkan、Weather.NativeTest、Particle.Render、SandboxModule/SandboxEditor/SandboxProjectTest。验证路径均在 `cmake-build-debug/tsaa-verification/`：

| 验证 | 结果 | 证据 |
| --- | --- | --- |
| Pipeline 全量及三目标 shader | 120 passed；唯一 skip 为未启用的既有 SceneGiGeometry.SponzaBenchmark | `review-final-pipeline.log/.xml` |
| Adaptor 全量 | 121/121 passed；此前四项 byte 比较全部恢复 | `review-final-adaptor.log/.xml` |
| RHI 全量 | 194/194 passed | `review-final-rhi.log/.xml` |
| 图组合/配置/事件 | 25/25 passed | `review-final-core.log/.xml` |
| PreparedScene | 21/21 passed | `review-final-prepare-resource.log/.xml` |
| 编辑器默认项目/反射编辑/撤销/重开 | 8/8 passed | `review-final-editor.log/.xml` |
| 分析器回归 | 6/6 passed | `review-final-analyzer-tests.log` |
| CMake 源码归属及真实编译 probe | 26/26 passed | `review-source-ownership-native.log` |
| 无源码产品、无编译器宿主 | ShaderDistribution 1 + 原生消费者 8，全部 passed | `review-final-shipping.log` |

产品复验使用本轮最终重建的消费者/模块和前轮真实 cook 的未变 shader 产品；本轮未再次 cook，未将消费测试冒充新产品生成。完整 Pipeline 另外重新编译 SPIR-V/DXIL/MSL shader，其中 MSL 编译仍不代替 Metal 原生验收。初次 PreparedScene 误选 GPU target 得到 0 tests 的日志不计为验证，已改用实际 ResourceTest 的 21 项；初次沙箱 CMake compiler probe 的环境失败同样保留，最终 native 26 项才作为有效结果。

最终原生 runtime/quality 在 `review-final-native-{0,1,2}.log/.xml`，其中 Runtime **26 项 passed**、Quality **3 项 passed**。此通配筛选包含未启用的 native XY 性能项（三个 skip）及仅适用 Vulkan 的 native acquire 探针（DX12 skip），不将这些计为通过。本轮新增附件反例最初因测试 compute shader 缺 `.slang.json` 在 Prepare 阶段失败，尚未走到待验证的保护逻辑；已补入口注册及显式失败检查，没有弱化生产或测试断言。只重建 GPU 测试 target 后，`review-final-resolve-{0,1,2}.log/.xml` 每后端 **10/10 passed，共 30/30**，包括全部 21 种非法操作、覆盖并集及每次失败后的恢复。旧失败及 fail-fast 跳过的日志保留，最终 Resolve 结果替代它们；有效 Runtime/Quality/Resolve 共 **59 项**。

最终 `acceptance-review-final/<backend>/quality` 三后端六项门槛全部通过，相对首轮 review 的 1,728 张图逐字节相同，聚合指标与高水位一致。`review-final-weather-{0,1,2}.log/.xml` **27/27 passed**；三个后端共 294 张 PPM、21 份 CSV 与前轮最终天气证据哈希相同，300 行固定门槛通过。本轮天气独立核对为文件哈希与 CSV 门槛，没有重复从像素复算 ROI；之前的像素复算证据与原始文件一致性共同保留。比较文件为 `acceptance-review-final/{quality,weather}-comparison.json`。

所有构建、其他 native/cook 与 CPU 图像分析退出后，在一个全新进程顺序执行三后端主性能；`review-final-performance.log/.xml` **3/3 passed**，总时长 440.420 秒。`acceptance-review-performance/<backend>/performance/analysis.json` 三份独立分析均 PASS，覆盖每后端 1,440 个总帧样本、三分辨率四模式、必需 pass、有限时间与固定资源预算。运行源/二进制 SHA256 与隔离范围记录于 `review-performance-manifest.json`；详细结果和限制追加于 acceptance.md，旧数据没有覆盖。Native XY 和正式长压没有本轮重跑，旧有效证据与 CPU 复分析边界保留。

最终有效 XML 汇总为 `review-verification-summary.json`，排除早期失败、0-test 误选和被后续替代的 Resolve 结果。OpenSpec strict 与 `git diff --check` 通过；仅保留预先确认的 6.5 Metal 原生验收。未 commit、未 archive。

### 修复后 30 分钟补验：验收链路加严（2026-12-08）

按用户要求补跑修复后的三个 Windows 后端。启动前后复核发现旧 stress 分析器未锁定完整配置与实际 resize 尺寸，`validation=enabled` 也只是请求标记，缺少原生验证结果。首轮试跑主动中断并保留为 `acceptance-review-long/trial-status.json` 的 INELIGIBLE_ABORTED，不计入 30 分钟验收；修改前 fixture/分析器备份位于其 `protocol-before-fix/`。

长压专用协议升级为 **v2**。分析器锁定配置、native adapter 身份、双 View、完整 128 帧周期与实际 resize 公式；强制读取完整 `native.log`/`native.xml`，核对恰有对应后端的一个已完成且未跳过的 LongStress 用例，并审计初始化到进程退出的原生错误。原始 CSV、summary、XML 和完整日志共同验收，旧 protocol 1 数据保留历史结果，不冒充新的完整证据。

Vulkan 增加两个具体后端只读查询，验证实际启用的 Khronos layer 与生产 debug messenger，再由完整日志核对 ERROR。DX12 用 `ID3D12InfoQueue1` 和 IGNORE_FILTERS callback，在首个 packet 前审计已有初始化消息，随后以原子计数覆盖 workload 和 renderer shutdown。每类最多保存 16 种消息描述；Stopped 后注销并收齐回调，再读取最终计数和写 summary。[官方 callback 规范](https://microsoft.github.io/DirectX-Specs/d3d/MessageCallback.html) 明确注销等待在途回调结束。

DX12 两次短测分别暴露了采集夹具的过滤误判与存储容量限制。实际 storage filter 只拒绝 INFO（severity=3），retrieval filter 为空；被过滤总数不能解释为丢失错误。存储队列达到 1024 条后会丢弃消息，故不通过增大容量或忽略错误解决，而改用经验证的独立实时 callback。新增原生自测把 queue limit 设为 4，以四线程注入 960 条诊断，并让 filter 拒绝全部诊断，仍精确得到 640 个 ERROR/CORRUPTION、320 个 WARNING，且注销后计数冻结。注入实例与正式 LongStress 完全独立。

`review-long-callback-test.log/.xml` **2/2 passed**；`review-long-analyzer-tests.log` **18/18 passed**。两条 Vulkan smoke（`acceptance-review-long-smoke`）和最终 DX12 smoke（`acceptance-review-long-smoke-v3`）均完成 128 帧及停止收齐，独立分析 PASS，但 `long_stress_eligible=false`，不计作正式长压。早期 DX12 失败短测完整保留。

DX12 smoke 为零 validation ERROR/CORRUPTION、零 capture failure；1412 条 warning 均属于 ID 820，存储 discarded=388，但 callback 计数完整。该 warning 源于既有 `D3D12Image` 固定优化清除提示 `(0,0,0,1)` 与 TSAA motion/reactive 所需的全零清除不同；实际 pass 的清除值仍原样执行。[官方说明](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createcommittedresource) 允许不同清除值，影响的是效率；通用优化还需协调 transient backing 的同帧共享与跨帧复用，不在本次长压中改动或过滤该性能提示。两个 Vulkan smoke 各有一条 OBS hook 层 API 版本 warning，也原样保留。正式长压使用新目录 `acceptance-review-long-v2`，最终结果如下。

### 修复后正式长压结果（2026-12-08）

`review-long-v2-{0,1,2}.log/.xml` 三个独立进程均退出 0，各恰有 1 项 LongStress 通过，无 skip/failure/error。三个进程并行运行，期间没有启动额外 build、cook 或 GPU 测试；这是稳定性证据，不用于 GPU 性能排名。每项完整原始日志/XML 已复制到对应 `<backend>/stress/native.log/native.xml`，加严分析器 `--kind stress --require-long` **3/3 PASS**，没有放宽门槛或修改原始统计。

| 后端 | 实际工作负载时长 s | 压力帧 / 完成 sequence | 完整周期 / 双 View 行 | PrivateBytes 中位增长 B（MiB） |
| --- | ---: | ---: | ---: | ---: |
| Vulkan dynamic | 1807.09 | 21,248 / 21,249 | 166 / 332 | 651,264（0.621094） |
| Vulkan render-pass | 1807.94 | 21,120 / 21,121 | 165 / 330 | 757,760（0.722656） |
| DX12 | 1805.49 | 15,616 / 15,617 | 122 / 244 | 6,488,064（6.1875） |

总计 57,984 个压力帧，三个后端均零运行失败、submitted=completed、stopped=true，最后一个完整周期已包含于 CSV。内存增长由原始样本按实际 elapsed 的第二与第四时间四分位的最近秩中位数独立复算，三者均低于固定 67,108,864 字节门槛；DX12 summary 的科学计数法舍入没有代替精确 CSV 值。

三者历史逻辑高水位均为 **17,971,200 bytes / 4 slots**，快照 **45,728 bytes**，transient 峰值 **32,256,556 bytes**；query 为 Vulkan **624 bytes**、DX12 **1248 bytes**。配置、实际 resize、双 View/sequence、峰值与停止收齐全部通过。Vulkan 两份完整日志的 validation ERROR 均为 0，各保留一条 OBS 层 API 版本 warning；DX12 callback 的 ERROR/CORRUPTION=0、capture failures=0，完整计数 171,776 条 ID 820 warning。其 storage discarded=170,752 是存储队列诊断，不表示独立 callback 漏采，也不作为无 warning 的证据。

`run-manifest.json` 记录起始版本、配置、源码与二进制 SHA256；`source-integrity.json` 核验运行前后 **108/108 项未变**，`process-exits.json` 保留三个退出码。详细复算、原生日志哈希、warning 与合并结果见 acceptance.md 及该运行目录。旧试跑、失败 smoke 和此前 protocol 1 证据均保留。本次完成修复后的正式 30 分钟补验，不宣称 2 小时扩展或任意长期无泄漏；6.5 Metal 继续待实机。未 commit、未 archive。

### 代码/spec 精简与聚焦复验（2026-12-09）

本轮以保持行为的局部重构降低重复：Resolve 的四条 fullscreen 支路改用同步局部函数，只传四个变化参数，删除原十一参数成员及头文件中的实现依赖；生命周期测试显式包含实际使用的声明。场景扩展的五处 feature/output 匹配共用纯谓词；prepare 两次输入收集合为一遍，各数组顺序与重复值不变；分析器共用配置检查，并只复算一次 PrivateBytes 中位增长。六个代码/工具文件净减 24 行，没有新增框架、target、目录或编译 owner。

交叉 review 核对了绑定/Apply 顺序、错误返回、profile 标签、短路判断、借用与 lambda 不逃逸；生命周期状态机、预算、shader 公式与验收门槛未变，21 份 shader/声明文件与本轮基线字节相同。`RendererRuntimeTest.cpp` 未修改；相对 HEAD 的 79 个既有测试函数与相对顺序完全不变，新增 12 个属于此前 TSAA change。默认 diff 匹配放大的噪声可用 `--histogram` 查看（+2455/-4），无需重排代码。

四份 proposal/design/delta specs 从 64,839 减至 44,561 UTF-8 字节（31.3%）；design 从 266 减至 169 行。已实现决定合入主章节，删除过时开放问题，诊断编码、调色板和统计 ABI 在 spec 单处维护；14 个 Requirement 标题与 47 个 Scenario 正文逐字保留。正文复核补回背景/几何类别不匹配对应 DEPTH_MISMATCH 的原契约，并澄清非有限 response 的英文表述。任务编号、Metal 待验收和分轮历史证据保留。

下列日志/XML 均位于 `cmake-build-debug/tsaa-verification/`，基线副本为 `simplify-20261209-before/`，本轮原生画质为 `acceptance-simplify/`。

| 本轮验证 | 结果 | 证据 |
| --- | --- | --- |
| 实际构建 | Pipeline/Core 静态库、Aurora.Render、Pipeline/GPU/Resource 测试和 Weather.NativeTest 通过 | `simplify-build.log` |
| Pipeline 全量/三目标 shader | 120 passed；1 个既有 Sponza benchmark skip | `simplify-pipeline.log/.xml` |
| PreparedScene | 21/21 passed | `simplify-prepare.log/.xml` |
| Windows 原生 runtime/resolve/quality/borrower/terminal | 65 passed；DX12 不适用的 acquire 探针 1 skip | `simplify-native.log/.xml` |
| 新画质与对照 | 三路径各 6/6 gates PASS；1,728 张 None/TSAA/reference 图与上一轮逐字节相同 | `simplify-quality-*.log`、`acceptance-simplify/quality-comparison.json` |
| 天气/粒子扩展定向回归 | 9/9 passed；空场景响应、移动 sprite 模式、解析天空/雾各覆盖三路径；150 张图和 12 份 CSV 与此前对应产物相同 | `simplify-weather.log/.xml`、`acceptance-simplify/weather-comparison.json` |
| Python 回归与新旧结果等价 | 18/18 passed；quality/performance/stress/native-xy × 三路径，共 12 组完整结果一致 | `simplify-analyzer-tests.log`、`simplify-analyzer-equivalence.json` |
| spec/清单检查 | OpenSpec strict、14/47 契约对照、113 文件清单与 diff 检查通过 | `simplify-openspec.log`、`simplify-spec-audit.json` |

质量复分析会重新生成派生 `metrics.csv`；原始图像和采样不变。本轮不进行性能计时或新的 30 分钟长压；前一轮正式数据继续保留为 2026-12-08 证据，分析器等价复核不冒充新构建实跑。原生正确性检查部分并行，不能从本轮用例时长得出性能结论。Metal 6.5 仍需实机。

依赖预检 `simplify-dependencies.log` 返回失败：miniaudio/recast/enet/slang 元数据版本 stale，vulkan_headers/nanosvg/openssl/cpython 缺 build_metadata，合计 8 项、output-missing=0。本轮沿用现有 VS 2022 与 3RD_PATH，实际库、模块及测试构建通过；没有改 pin 或重建无关依赖，不把预检记为通过。源码编译组织未改，前轮 26 项 owner 检查保留为历史证据。未暂存、未 commit、未 archive。

### TSAA Review 修复与全链路复验（2026-12-10）

本轮围绕 TSAA Review 发现的打包、算法、性能与生命周期问题落地以下修复，未新增 target、模块或目录搬迁：

- **Shipping 变体与 NaN 防护**：`engine/aurora/resources.json` 将 `Motion.slang` cook 变体补齐至全部 8 组（`SKINNED={0,1} × SHADOWS={0,1} × IBL={0,1}`）；`Motion.slang` 补齐 `!isfinite(input.previousDepth)` 检查。
- **`Tsaa.slang` 算法与热点优化**：循环外预提 `zRow`/`wRow` 并直接用原始硬件深度比较找最近表面，缓存 3×3 `gCurrent`/`gDepth` 加载；改用像素空间连续 `[0, extent-1]` bounds 与尾像素 clamp 消除右/底边及非 POT 首行误报 `OUT_OF_BOUNDS`；引入轴向 minmod 深度斜率容差兼顾掠射平面与轮廓拒绝；以物理尺度 tone-map 有界对比置信度 `[0.25, 1.0]` + Karis 亮度加权混合抑制 HDR 高光闪烁；前景几何像素忽略邻域天空 reactive（保留完整 3×3 粒子 reactive 覆盖）。
- **池回收与联动修复**：`SceneTsaaRenderer` 新增 `ReclaimDeadStorage()`（在 Begin/Disable/Submit/Discard/ViewDestroyed/SceneDestroyed 主动回收无借用死槽位）、补齐 `!statistics` 判空并优先从 `view.Inverse()` 派生 `cameraPosition`；`SceneRenderFeature` 的 `scene.tsaa.overlay.depth` 优先走轻量 depth-only `"shadow"` technique；`SceneHighlightRenderer` 清理 `retainedBindings.storage`；`ParticleRenderFeature` 仅切换 TSAA 时不再重编 `spriteShader`/清 `spriteSampler`；`RenderSceneBridge::Same` 补齐 `temporalReset`。

| 本轮验证（2026-12-10） | 结果 | 范围 |
| --- | --- | --- |
| 实际构建 | passed | `Aurora.PipelineTest`、`Aurora.AdaptorTest`、`Aurora.Renderer.ResourceTest`、`Aurora.Renderer.GpuSubmissionTest`、`Weather.NativeTest`、`Particle.RenderTest`、`SandboxProjectTest`、`Aurora.Render`、`Particle.Render`、`SandboxModule` |
| `Aurora.PipelineTest`（`*Tsaa*:*SceneViewSettings*:*SharedPassHeaders*`） | 71/71 passed | 含新增 `DestroyedOrDisabledViewReclaimsPoolStorageWhileAnotherViewReuses` 与三目标 shader 编译 |
| `Aurora.AdaptorTest` / `PreparedSceneTest` / `Particle.RenderTest` / `SandboxProjectTest` | 2 / 21 / 9 / 1 passed | 反射、bridge、剔除契约、粒子冻结与编辑器撤销/重开 |
| `TsaaResolveNativeTest`（三后端） | 42/42 passed | 含新增 4 组原生回归（8×1080 非 POT 边界、掠射斜坡、高对比权重下界、前景轮廓屏蔽天空 reactive） |
| `RendererRuntimeTest.*Tsaa*`（三后端） | 26/26 passed（4 skip） | 含更新的静止边界权重与相机平移屏外拒绝断言；skip 为未启用的 native XY 与 DX12 acquire 探针 |
| `Weather.NativeTest`（`*Tsaa*:*PackagedEnvironmentCompiles*`） | 30/30 passed | 三目标编译 + 三后端全部天气/粒子/雨雪/天空原生回归 |
| `TsaaAcceptance.TransientBudgetConfigurationAndSessionRestart` | 3/3 passed | 三后端 transient pool 预算边界 |
| `TsaaAcceptance.Quality` + `tsaa_acceptance.py --kind quality` | 三后端 6/6 gates PASS | `static edge RMSE` 0.0976、`camera_pan temporal residual` 0.1239（优于 `None` 0.1341），详见 acceptance.md |
| `TsaaAcceptance.Performance` + `tsaa_acceptance.py --kind performance` | 三后端 PASS | 1080p/1440p/4K 四模式独占采集，4K TSAA total 1.85–2.68 ms，详见 acceptance.md |
| Shipping 无编译器打包（`run_shader_package_tests.py --target vulkan --target d3d12`） | passed | 实 cook 含 8 变体 `Motion.slang`；`ShaderDistribution` 1/1 + Vulkan/DX12 `ShippedProducts*WithoutCompiler` 各 4/4 |
| OpenSpec / 导出头 / diff 检查 | passed | `openspec validate add-aurora-tsaa --strict`、`git diff --check` |

本轮未重跑 2026-12-08 的 30 分钟长压及 Native XY，历史证据边界保留；6.5 Metal 仍待实机。未暂存、未 commit、未 archive。
