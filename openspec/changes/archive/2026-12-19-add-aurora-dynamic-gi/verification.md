# 动态 GI 验证摘要

GPU A/B 实测日期：2026-12-04；文档收敛日期：2026-12-05；结构整理复验日期：2026-12-06。当前设计见 [design.md](design.md)，各次验证对应的源码/程序/fixture/shader 哈希、阶段 A/B 和置信区间见 [results.json](results.json)。旧性能数据仍绑定当时源码，不作为整理后重新测量的结果。

## 验收结论

功能与效果通过：Vulkan/DX12 的 32 对修复前后 Sponza 图像逐像素一致，56 次 Sponza 原生运行全部通过；体素更新和 GPU copy 工作量一致。

性能结论有保留：100 个非零更新/copy 阶段中 98 项通过、2 项不确定；24 组净 GI 差分中 16 组通过、8 组不确定，没有检出明确超阈值回归，不能宣称所有项均已确认无回归。两项更新阶段的不确定结果均为 DX12 VCT-Probe 单 mesh 移动：relight 0.339456 → 0.357376 ms，filter 0.018432 → 0.020480 ms。

本次保留的数值只支持 RTX 3080、该 Sponza 场景和相应测试条件。其它 GPU、Metal/mobile 实机未验收；冷启动/新拓扑同步 CPU 工作、薄墙漏光和缓存刷新延迟仍是限制。

## 结构整理复验（2026-12-06）

本轮仅整理 Pipeline 的 GPU 分配入口、VCT 纹理输出与采样绑定归属，并清理直接 include；算法、提交状态转换、target 和目录保持不变。`SceneVctRenderer` 返回辐射纹理，`SceneGiRenderer` 统一绑定到缓存或 Lit。

Release Pipeline、测试与真实 Aurora.Render 模块构建通过；Pipeline 92 项、资源 46 项和 Vulkan/DX12 原生 GI 24 项通过（另有 1 个可选 CPU benchmark 跳过）。原生覆盖关闭 GI、设置回滚、提交/编码失败恢复、尺度等价、大坐标增量/全量以及预算释放重试。

build 侧 Sponza 两个后端运行通过，与整理前修复版本的 32 对图像逐字节一致；3598 条几何上传与 1130 条 VCT 更新记录相同。Graph/RHI/shader 的 264 个文件不变，格式与 OpenSpec 严格检查通过。本轮没有重新做受控 GPU 性能 A/B，以下性能结论保留原有版本和不确定性。详细日志与图像留在忽略的 build 输出，当前哈希和摘要记入 `results.json.cleanup_verification`。

## P2 修复构建与回归（2026-12-04）

| 检查 | 结果 |
| --- | --- |
| Release Pipeline/Core、原生测试与真实 Aurora.Render 模块 | 修复前/后控制版本及恢复后的最终版本构建通过 |
| Debug Pipeline.Static / PipelineTest / ResourceTest | 构建通过；针对性 Pipeline 10 项、资源 46 项通过 |
| Release PipelineTest | 92 通过；1 个可选 Sponza CPU benchmark 跳过 |
| Release ResourceTest | 46 通过 |
| P2 及既有 Vulkan/DX12 原生 GI 回归 | 22 通过，源码哈希与 Sponza 测试版本一致 |
| 本地尺度不同、世界几何相同 | 126 组图像比较，最大 8-bit 通道误差 0 |
| 大坐标增量/全量 | 24 组比较，最大误差 0；旧实现失败 8 组、最大误差 69 |
| Sponza A/B | 48 次性能运行、8 次功能运行通过；32 对截图误差 0 |
| 编译 owner 检查 | 26 通过 |
| Graph/RHI/shader 边界 | 三个 P2 修复及 A/B 期间 264 个文件逐字节不变 |

关键用例位于 [SceneGiTest](../../../engine/aurora/pipeline/test/SceneGiTest.cpp)、[SceneGiGeometryTest](../../../engine/aurora/pipeline/test/SceneGiGeometryTest.cpp)、[SceneGeometryResolverTest](../../../engine/aurora/core/test/renderer/SceneGeometryResolverTest.cpp) 和 [RendererRuntimeTest](../../../engine/aurora/core/test/renderer/RendererRuntimeTest.cpp)：

- **设置回滚**：关闭、布局/方法/分辨率变更失败后恢复旧设置，与跳过失败帧对照，128 帧图像相同。旧 Probe/VCT-Probe 实现失败；直接 VCT 为兼容性覆盖。Vulkan 注入 Submit 拒绝，DX12 注入编码失败，不声称覆盖 DX12 原生 Submit 拒绝。
- **大坐标**：±100000、XYZ、32/64 分辨率；使用非黑反弹光验证移动/移除的增量结果与全量相等。保留不同局部单位、非均匀尺度和十进制尺度回归。
- **预算恢复**：mesh/material 保留失败后，仍有旧快照时重试继续失败；最后 owner 释放后显式重发同版本成功。旧 frozen 结果不变，不重复解码或替换已 resident GPU 资源；旧实现能被用例检出。
- **其它契约**：GI 关闭/重启、灯光/遮挡物变化、视图隔离、不支持材质失败恢复、mesh 替换、上传拒绝重试、强制全量对照和 Lit 活跃资源绑定。

## Sponza GPU A/B

本地工程为 `cmake-build-debug/tests/sponza-gi`。Release、RTX 3080/617.42、1280×720；完整 262241 个 Sponza 三角形加 2 个遮挡物三角形，统一不透明 Lit 材质，固定相机/曝光，非原贴图材质验收。Probe 网格 20×11×10，64 rays/probe、128 probes/frame；VCT 64³、4 cones。

两边仅有三个 P2 涉及的六个生产文件不同，测试夹具、shader、fixture 和共享后端 DLL 相同。每个后端/方法采用 A/B/B/A、256 预热帧，每种变化 48 对 ON/停用采样/OFF 单帧，轮换六种状态顺序。每个状态使用相同初始化，冷建不计入稳态。仅停用采样与 OFF 图像相同，ON 必须有区别。

默认电源策略首轮出现低功耗切换，原始数据保留但不混入最终比较。补测仅给两个临时 exe 应用级高性能偏好，完成后删除并核验；未锁频、超频或更改全局策略。筛选相同显存频率、核心共同频带 ±2.5%、温度中位数差 ≤5°C 且无观测功耗/温度限频的同序号 AB/BA 对；至少每版本 12 对、两个运行。以重复运行中位数等权汇总，2000 次联合六对 block bootstrap。Δ 的 95% 上界不超过 `max(基线 5%, 0.02 ms)` 才判通过。

计时口径：

- `upload/repack/voxelize/relight/filter/trace/cache/irradiance/visibility` 为实际 GPU pass/copy 区间；copy 含同步，不是纯 PCIe 时间。
- `sampling_delta_ms = opaque(ON) − opaque(停用采样)`，估计 Lit 内 GI 查询/合成，不能当成锥循环内部独立时间戳。
- `components_ms` 加总该采样差分和更新/copy；`net_gi_ms = total(ON) − total(OFF)`，不是 ON 整帧时间或 CPU 等待时间。不同阶段的中位数不能直接相加得到合计中位数。

下表为纯 GI 净开销，单位 ms，修复前 → 修复后。小移动是遮挡物平移 0.3；单 mesh 移动是 Sponza 一个实例平移 0.05。`*` 为不确定项，完整各阶段数据和真实单帧例子保存在 `results.json`。

| 后端 / 方法 | 静态 | 小移动 | 单 mesh 移动 | 灯光 |
| --- | ---: | ---: | ---: | ---: |
| Vulkan / Probe | 1.1665 → 1.1648 | 1.1760 → 1.1554 | 1.1523 → 1.1498 | 1.1696 → 1.1544 |
| Vulkan / VCT | 3.0559 → 3.0537 | 3.4400 → 3.4421 | 5.0451 → 5.3687 * | 3.3748 → 3.3728 |
| Vulkan / VCT-Probe | 1.0065 → 1.0058 | 1.3839 → 1.3794 | 3.2062 → 2.9815 | 1.3096 → 1.3120 |
| DX12 / Probe | 1.3660 → 1.3770 * | 1.3709 → 1.3821 | 1.3527 → 1.3578 | 1.3796 → 1.3581 |
| DX12 / VCT | 3.4424 → 3.6575 * | 4.0433 → 4.1782 * | 6.0739 → 5.7687 | 4.1900 → 4.2836 * |
| DX12 / VCT-Probe | 1.1540 → 1.1666 * | 1.5980 → 1.6125 | 3.3106 → 3.4982 * | 1.5334 → 1.5777 * |

静态/灯光变化上传 0 字节；刚体移动仅上传 32 字节、两次 copy，无 GPU 搬移。真正 mesh 换版本仅重建 16496 个三角形的一个 mesh，上传 1296736 字节，GPU 复用 18806592 字节，并与冷重建逐像素对照。上传计时只包含 GI packed geometry，原始 vertex/index 的通用加载不计入。独立带 validation 的 mesh copy 例子保存在 JSON，不用于上述性能回归判定。

## 使用与复跑

在既有 Environment 的 Dynamic Diffuse GI 反射设置中启用，配置 volume origin/spacing/count，使有效区域覆盖接收面和反弹面；用 INDIRECT_ONLY 查看间接光。默认 8×4×8 probes、spacing 2、64 rays/probe、64 probes/frame、maxDistance 32、normalBias 0.15、historyWeight 0.9、strength 1。VCT-Probe 的完整刷新需要预算周期，Sponza 为最多 18 个成功接纳帧。

使用现有 `cmake-build-debug` 配置，按仓库规则关闭编辑器后构建相关目标：

```powershell
cmake --build cmake-build-debug --config Release --parallel --target Aurora.PipelineTest Aurora.Renderer.ResourceTest Aurora.Renderer.GpuSubmissionTest Aurora.Render
./output/bin/Release/Aurora.PipelineTest.exe
./output/bin/Release/Aurora.Renderer.ResourceTest.exe
```

原生用例参数 `/0` 为 Vulkan dynamic rendering，`/2` 为 DX12。重点过滤 `*RejectedSettingsRollbackPreservesAcceptedHistory/*`、`*VctLargeOriginIncrementalMatchesFullRebuild/*`、`*SceneGeometrySameVersionCpuRetryAfterBudgetRelease/*`、`*EquivalentWorldGeometryAcrossLocalScales/*` 和 `*VctIncrementalMatchesFullRebuildAndRecoversAfterRejectedFrames/*`。

本机 Sponza 工程保留 `benchmark_vct.py`（含 `--mesh-only`）、`profile_gi.py` 和 `compare_gi_ab.py`；显式指定前后 executable/shader-root，全部 A/B 命令与工具版本哈希保存在历史记录。普通单版本复跑：

```powershell
python cmake-build-debug/tests/sponza-gi/benchmark_vct.py --rhi vulkan --config Release --label review --validation
python cmake-build-debug/tests/sponza-gi/profile_gi.py --rhi vulkan --config Release --method vct --pairs 48 --warmup 256 --label review
```

## 证据保留策略

OpenSpec 只保留当前 proposal/design/specs/tasks、本摘要和 `results.json`。历轮日志、截图、逐帧数据、补丁、脚本包与旧报告完整保存在本地忽略目录 `cmake-build-debug/gi-review-history/2026-12-05/add-aurora-dynamic-gi`，移动前后 388 个文件 SHA-256 全部相同；其清单为同级 `pre-cleanup-manifest.json`。Sponza 工程及现有 captures 也保留在 build。

这些原始产物不随提交分发；JSON 保留关键结果、判定口径、代码与原始数据包哈希，便于核对。历史快照用于追溯，不再作为当前设计入口。未执行 commit 或 OpenSpec archive。
