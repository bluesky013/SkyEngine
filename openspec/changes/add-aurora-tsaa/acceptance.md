# TSAA acceptance protocol v2

当前状态（2026-12-10）：本轮 TSAA Review 修复后的三后端 Quality / Performance 复验见文末（`post-review-fix`）。Native XY 与 2026-12-08 正式 1800 秒长压记录保留为此前构建的证据，6.5 Metal 实机验收继续保留。最终改动与拟提交清单见 [commit-plan.md](commit-plan.md)，完整验证清单见 [implementation.md](implementation.md)；未 commit、未 archive。

场景、样本与判据在首轮采集前锁定；质量协议修订 2 仅纠正空间 reference 的平均域，不改变输入场景、ROI、数值门槛或被测算法。质量使用 protocol=2，性能仍为 protocol=1；旧压力产物为 protocol=1，修复后正式长压使用独立的 stress protocol=2，补齐真实 validation、原始日志/XML、配置和 resize 校验。各轮记录保留当时结果，最新长压见文末“Review 修复后正式 30 分钟结果”。验收依据实际产物，不仅是测试入口存在；失败需保留原始图与数值，修改算法后用同一协议重跑，不按已观察结果放宽门槛。

## 固定场景与 reference

`TsaaAcceptance.Quality` 使用 320×180、固定正交相机、生产 Unlit/Lit/Motion、RGBA16F history、Reinhard tone map、exposure=0、sharpen=0。几何包含倾斜细线、roughness=0.06 的金属平面与固定点光、独立刚体、两骨骼蒙皮条带、前景遮挡板。所有标识和动画由固定整数帧驱动，无随机输入或真实时钟动画。

三个独立 View 同时消费同一 Scene：View 0 为 320×180 None、View 1 为 320×180 TSAA、View 2 为 1280×720 None。测试专用 scene extension 在高分辨 `MeasureSceneColor` 回调读取所有场景贡献者之后、TSAA/曝光/显示变换之前的真实 HDR 图像，按 `int2(低分辨 SV_Position)×4+[0..3]²` 精确 Load 并平均 16 个 texel 到低分辨 RGBA32_SFLOAT。然后复用生产 `ToneMap.slang` / `ToneMapPass`，使用相同 Reinhard、exposure=0 和 sRGB 显示编码，写独立 320×180 RGBA8_UNORM viewport 3。viewport 3 没有 Scene View，避免二次场景渲染覆盖参考图；CPU 只保存其原始 readback，不再 downsample 显示字节。

独立测试输出 feature 的 payload 声明 viewport 3，使现有 `NeedsOutput` 获取它；`BuildFrame` 只请求 Export，内容由最终图编译验证，不依赖 Meter 回调置位或跨回调保留 GraphImageHandle。当前 Runtime 先完成全部输出 import，再执行各 View 的 BuildView，最后执行 BuildFrame。reference extension 只关联 View 2，声明 STABLE/不要求 depth，不改变 None/TSAA 两路。每个采集帧核对 HDR box 和生产 tone-map 两个实际 GPU profile 标签，以及三个最终 readback 的 320×180 extent。

这仍是有限 4×4 空间采样参考，不声称是路径追踪或 UE 等价结果。reference 不使用 TSAA 输出或被测算法生成。None/TSAA/reference 使用同一帧相机、姿态、材质、光照。分析器要求 protocol=2 和明确 HDR 域、scale、源 View/目标 viewport、显示参数，不接受旧显示域 box 数据冒充新协议。

镜头顺序固定为 static、camera_pan、rigid、skinned、disocclusion、cut；每镜头先 16 帧稳定，再记录 32 帧，cut 单独记录跳变第一帧。相机平移为每帧 0.125 个目标像素；刚体为每帧 2 像素；遮挡板为每帧 4 像素。蒙皮保持世界和资源 generation 不变，只更新两个骨骼矩阵。weather/transparent 专项由原生天气测试写入同目录 `weather` 子目录，不能用这里的静态场景代替。

## 采集前质量门槛

所有误差在 [0,1] RGB 显示域测量，忽略 alpha。保存逐帧 RMSE、MAE、与 reference 残差的一阶时域差值（temporal residual），以及 None/TSAA/reference PPM。边缘 mask 来自 reference 中任一 RGB 通道与右/下邻居相差至少 8/255 的像素，再向周围扩张一像素；边缘 RMSE 使用整个场景的这个 mask。时域指标是相邻帧 `(image-reference)` 残差差值在当前 mask 上的 RMS。少于 64 个边缘像素或没有足够颜色对比的帧判为采集无效，不能以空场景通过。

金属内区使用 `[193,302)×[13,87)` 的固定像素 ROI。遮挡显露 ROI 按遮挡板每帧向右 4 像素的确定性世界位置计算旧/新左边界，排除两个边界像素，纵向使用 `[4,168)`；不根据已观察到的误差挑选 ROI。

| 场景 | 锁定门槛 |
|---|---|
| static 细线 | TSAA 平均边缘 RMSE ≤ None × 0.95 + 1/255 |
| camera_pan | TSAA 平均边缘 RMSE ≤ None × 1.05 + 1/255；残差时域变化 ≤ None × 1.05 + 1/255 |
| rigid / skinned | TSAA 平均边缘 RMSE ≤ None × 1.15 + 2/255；记录运动拖尾，不以锐化掩盖误差 |
| disocclusion | 新显露 ROI 的平均绝对误差 ≤ 0.06，且 ≤ None + 0.03 |
| cut 第一帧 | 不允许旧图 contributing；同帧异步 statistics 的 8-bit history weight 总和严格为 0，因所有样本非负，这也证明诊断最大值 ≤ 1/255；显示图仍保存用于检查 |
| weather / transparent | 实际 coverage 硬拒绝的 HISTORY_WEIGHT ≤ 1/255；与同帧 None 对照的显露区 MAE ≤ 2/255；无空间 reference 时明确标注 |

金属区域独立记录高光 RMSE/时域残差。正交固定镜头与窄高光只是有限验收场景，不替代透视天空、复杂 BRDF 或全部动态变形。天气当前整 View reactive 会使历史退化为 current-only，必须随结果报告。

`quality/statistics.csv` 逐帧保存 rejection reason 0–8 直方图、history weight/motion 通道总和、phase、resetReason、historyBytes/historySlots/snapshotBytes 及各自预算。新增计量同时保存 historyBytesHighWater/historySlotsHighWater/snapshotBytesHighWater。直方图总数必须等于实际像素数，所有统计均来自该 sequence 的 GPU 完成事件，不能用 CPU 预期值替代。已经完成的 protocol=2 质量基线允许原七项 metadata，分析器将缺失高水位记为 unavailable/null，保留其图像质量资格；性能和压力采集必须具备新高水位，不能回填旧数据。

天气专项位于 `weather/{moving-sprite-0,moving-sprite-1,moving-sprite-2,rain-snow-atlas,analytic-sky-fog,physical-wind-cache,perspective-direction-sky}`，使用同帧第二 View 的 None 对照，**没有** supersampled reference。雨雪用固定 atlas 和粒子 RenderFrame 运动，不等同 weather solver 集成；透视方向天空是声明 STABLE 的测试扩展，生产 weather sky 仍 reactive。显露/稳定 ROI 额外要求最大通道差 ≤4/255、MAE ≤2/255。

## 性能

`TsaaAcceptance.Performance` 仅在 `SKY_TSAA_PERFORMANCE=1` 时执行。固定同一场景，分别 1920×1080、2560×1440、3840×2160；四种模式 `none/tsaa/none_outline/tsaa_outline` 各预热 32 帧、采样 120 帧。outline 固定选择刚体 entity 3，调用生产 `SceneHighlightInput`。此入口显式将 `RendererInitInfo.transientPoolBytes` 设为 **512 MiB**，记录在 configuration.txt；其他入口和生产默认仍为 256 MiB。4K 基础 HDR/depth/motion/reactive 的逻辑纹理字节已约 253.125 MiB，诊断和 outline 会增加 backing，不能把更大 benchmark 预算隐瞒为默认配置也不能声称默认 256 MiB 已覆盖 4K 全路径。计时样本无 readback/statistics、无 shader 编译/资产上传，validation 关闭；所有时间来自 `FrameCompleted.gpuProfile`，分别记录 totalMilliseconds、每个 pass 的 median/p95、TSAA−None 与加 outline 的增量。覆盖 `scene.tsaa.motion/resolve/depth/reactive.clear/overlay.depth` 和 `scene.highlight.mask/outline` 的实际时间。`totalMilliseconds` 是后端 timestamp 观察到的 GPU 区间，不是 CPU 帧延迟或稳态吞吐。

预热后和计时段后各运行一帧独立采样（TSAA 模式开启 statistics），把当前 historyBytes/historySlots/snapshotBytes 和实测 historyBytesHighWater/historySlotsHighWater/snapshotBytesHighWater 写入 `statistics.csv` / `memory.csv`。高水位在 renderer 的每次实际增长点更新，即使正式计时段关闭 GPU statistics 也继续计量；color 成功而 depth 失败的临时逻辑图像字节、已组装后失败的候选快照也保留。slot 仅计完整 color/depth 对。释放、discard、Reset/context 变化不清零，新建 renderer 对象才从零开始。因此计时后的高水位覆盖未采样帧，区别于仅对 before/after 当前值取 max，也不是理论 N+1 字节估算。

分析器分别报告 `sampled_logical_pool_peaks`、`measured_logical_high_water`、`sampled_process_memory_peaks`，要求高水位不小于当前值、不超过逻辑预算且随 sequence 不回退；`memory.csv` 的逻辑字段必须匹配同 sequence 的 completion statistics。此值是整个 renderer 生命周期高水位，包含预热、诊断帧和之前模式，**不是各模式独占峰值或累计分配量**；各模式保留 before/after 值以便解释何时增长。缺少高水位或明确计量 scope 的性能/压力采集判为证据不全。

同时 `memory.csv` 保存 `IDXGIAdapter3::QueryVideoMemoryInfo` 对 LOCAL/NON_LOCAL 的 `CurrentUsage` 和进程 PrivateBytes。这些仍只是 before/after **采样到的当前进程用量**，包含 renderer、资源、driver 与诊断缓存，**不是 TSAA 独占物理驻留显存**。逻辑高水位不包括原生对齐、driver cache 或 residency；实际 GPU 活跃期间物理显存瞬时峰值不能由两个完成后采样点推断。

adapter 身份必须来自 fixture 所拥有的实际 renderer native device。DX12 读取 `ID3D12Device::GetAdapterLuid()`，直接获取该 backend 保存的 IDXGIAdapter，核对 LUID 并要求单 node；Vulkan 通过选中的 VkPhysicalDevice 查询 `VkPhysicalDeviceIDProperties`，要求 `deviceLUIDValid` 且 `deviceNodeMask` 恰有一 bit，再按该 LUID 调 `EnumAdapterByLuid`，内存查询 node index 为该 bit 的索引。来源、LUID high/low 和 node index 同时保存于 configuration.txt 和 analysis.json。无法建立该身份或查询失败即测试失败，名称仅作显示。该方法依据 [Khronos deviceLUID/nodeMask 契约](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceIDProperties.html)、[DXGI EnumAdapterByLuid](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgifactory4-enumadapterbyluid) 和 [QueryVideoMemoryInfo node 契约](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiadapter3-queryvideomemoryinfo)。

None 没有 TSAA statistics pass，`memory.csv` 中当前值及高水位六个逻辑池字段留空并明确标注 unavailable；不能填 0，因为此前使用过的空闲历史可能仍在缓存。None 的 DXGI/PrivateBytes 仍有真实采样。历史 color+depth 逻辑预算 512 MiB、对象/pose 64 MiB，与原生分配/对齐/cache 不同。记录后端、设备字符串、测试配置、timestamp 样本数、transientPoolBytes/queryBytes 峰值；GPU/驱动版本由统一执行者采集补齐。

此协议先建立真实性能基线，不事先虚构毫秒门槛。性能数据和与预算相符的边界证据齐备后才可验收 7.2；单纯跑通 4K 不代表性能达标。

预算初始化链为 RendererInitInfo → Instance::Descriptor::device → Device::Init → 三后端 device 的 transient pool；配置必须在 `(0,4 GiB]`，超界显式拒绝，没有运行期 setter 或改变现有回收策略。`TsaaAcceptance.TransientBudgetConfigurationAndSessionRestart` 验证 provider 的 0/4 GiB+1/UINT64_MAX 拒绝，255 字节池拒绝 256 字节图像且可继续成功执行 64 字节 clear，新 session 的 256 字节池和 4 GiB 上界可成功完成同一 256 字节 GPU clear，最后默认 session 拒绝单个超过 256 MiB 的图像并继续成功完成小图。该测试直接使用 renderer 所建 device 的原生 frame context，确认参数已传入真实后端。

## Native XY 保守剔除对照

`RendererRuntimeTest.TsaaNativeConservativeXyPerformance` 是独立 opt-in 原生窗口对照，设置 `SKY_TSAA_NATIVE_XY_PERFORMANCE=1` 后执行。固定实际 acquired extent 1920×1080，1 个可见物体和 1024 个 XY 之外但深度合法的物体，以 off/on/on/off（ABBA）四段覆盖测试专用 `conservativeRasterVisibility` 开关。每段预热 32 帧后测 120 帧，总计 480 个 GPU 样本；计时关闭 validation、统计和图像回读。不改变生产默认的 conservative XY 策略。

DX12 必须使用未启用过 debug layer 的独立进程。夹具首次创建 device 即禁用 validation，并要求实际 device 的 `QueryInterface(ID3D12InfoQueue)` 返回 `E_NOINTERFACE`；configuration 保存 `validation_probe=ID3D12InfoQueue` 和 `validation_probe_hresult=-2147467262`。分析器强制核对这两项，不能仅依据声明的 validation=false 接受计时结果。

`native-xy/samples.csv` 每行保存 segment、开关、sample、sequence、实际 acquired width/height、prepared_draws，以及图构造得到的 opaque/motion commands/instances 四项实际计数，再记录 opaque/motion/total GPU 毫秒和 transient/query 字节。固定输入下 off 的五项计数均为 1，on 均为 1025；不是根据预期实体数填入实际计数。`summary.csv` 保存各段 120 样本、off/on 各 240 样本、on−off 的 median/p95；分析器从原始 GPU 样本重算并核对，CSV 十进制序列化比较容差为同 metric 最大原始值的 2e-5（至少 1e-6 ms），不作为性能达标阈值。

每段计时后单独采集相同 phase=0 的真实 native tone-map 输出镜像 `segmentN-phase0.rgba`，不经过 CPU 颜色变换。分析器从配置读取 width/height，要求每文件恰为 width×height×4 字节，中心 R>100、左上 R=0，四份逐字节相同，并核对 phase、实际 acquired extent 和同帧绘制计数。该证据用于排除空场景或开关改变可见图像，不证明所有 jitter 相位/所有场景等价。`--kind native-xy` 单独检查 480 行 ABBA 顺序、每段 0–119 样本、递增且唯一的完成 sequence、尺寸与实际计数、21 行分段/模式/delta 汇总、四份原生图像；输出真实成本差异，没有预设“开关必须更快”的虚构门槛。记录的是等待每帧完成条件下的 GPU timestamp 区间，不能称吞吐率或 presentation 延迟。

## 长期压力

`TsaaAcceptance.LongStress` 仅在 `SKY_TSAA_STRESS_SECONDS` 显式设置时执行，正式长期验收要求 ≥1800 秒（推荐 7200 秒）。不足 1800 秒只能标记 harness/smoke，不得验收 7.3。两个独立 View，固定周期交替 TSAA/None、320×180/640×360/960×540 resize、camera cut 与物体动画，使用真实 GPU 完成后持续推进。请求时长是下限：到时后继续完成当前 128 帧采样周期，最后一帧必须恰好被周期统计覆盖。配置记录 `stop_policy=complete_128_frame_sample_cycle`，summary 记录实际 elapsed、overshoot_seconds 和 final_sample_frame；超出时间由当前机器完成剩余帧的速度决定，不伪装成恰好请求时长。

每 128 帧开启一次统计并记录 elapsed、completed frames、失败数、进程 PrivateBytes、DXGI LOCAL/NON_LOCAL CurrentUsage、GPU profile transientPoolBytes/queryBytes，以及两个 View 的真实 history/snapshot 当前逻辑池值及生命周期高水位。historyBytesHighWater≤512 MiB、snapshotBytesHighWater≤64 MiB，historySlotsHighWater≤2×(inflight 2+1)，当前值不得超过高水位。最后四分之一相对第二个四分之一的 PrivateBytes 中位数增长必须 ≤64 MiB；transientPoolBytes≤256 MiB、queryBytes≤1 MiB，记录各自峰值。最终 shutdown 必须收到 stopped，所有 sequence 都有唯一完成；无故障注入运行不允许 RendererFailure。

分析器要求 summary.frames>0 且 128 对齐、最后样本 frame 等于 summary.frames、最后两个 View 统计属于最后 submitted sequence，并保留整个采集中的逻辑高水位。因此逻辑峰值覆盖运行末段，而进程 GPU/PrivateBytes 仍只有离散采样。未完成最后一个周期、缺任一 View 或结束后仍有未覆盖提交的产物不得通过长期验收。

每个周期必须恰有 View 0/1 各一条，`(frame,sequence,view)` 唯一，周期完整且有序，sequence 必须等于完成帧数加一次初始化提交；时间戳必须有限且严格递增。history/snapshot 预算锁定为 512 MiB/64 MiB，不接受 CSV 自报更大预算。八类损坏产物（预算抬高、缺失/重复 View 或周期、错 sequence/偏移/顺序及重复时间戳）已验证会被拒绝。

该入口每个 GPU 完成后才提交下一帧，主要验证持续运行中的 toggle/resize/双 View 复用和泄漏，**不证明实际同时驻留 inflight 2 帧**。并发 writer/reader gate 和 N+1 边界由生命周期专项承担。进程级增长用于发现持续泄漏，不等同 TSAA 独占内存。短运行可能尚无 128 帧采样，仅能验证 harness 启动和 shutdown。

## 运行与产物

使用现有 `Aurora.Renderer.GpuSubmissionTest.exe`，参数 0/1/2 分别为 Vulkan dynamic / Vulkan render-pass / DX12。root 统一配置、构建与执行，不新增 target。

```powershell
$env:SKY_TSAA_ACCEPTANCE_DIR = 'D:/Code/Engine/SkyEngine2/cmake-build-debug/tsaa-verification/acceptance-hdr-baseline'
./output/bin/Debug/Aurora.Renderer.GpuSubmissionTest.exe '--gtest_filter=Windows/TsaaAcceptance.Quality/*'
$env:SKY_TSAA_PERFORMANCE = '1'
./output/bin/Debug/Aurora.Renderer.GpuSubmissionTest.exe '--gtest_filter=Windows/TsaaAcceptance.Performance/*'
$env:SKY_TSAA_STRESS_SECONDS = '1800'
./output/bin/Debug/Aurora.Renderer.GpuSubmissionTest.exe '--gtest_filter=Windows/TsaaAcceptance.LongStress/*'
python python/tests/tsaa_acceptance.py "$env:SKY_TSAA_ACCEPTANCE_DIR/vk_dynamic/quality" --kind quality
python python/tests/tsaa_acceptance.py "$env:SKY_TSAA_ACCEPTANCE_DIR/vk_dynamic/performance" --kind performance
python python/tests/tsaa_acceptance.py "$env:SKY_TSAA_ACCEPTANCE_DIR/vk_dynamic/stress" --kind stress --require-long
$env:SKY_TSAA_NATIVE_XY_PERFORMANCE = '1'
./output/bin/Debug/Aurora.Renderer.GpuSubmissionTest.exe '--gtest_filter=Windows/RendererRuntimeTest.TsaaNativeConservativeXyPerformance/*'
python python/tests/tsaa_acceptance.py "$env:SKY_TSAA_ACCEPTANCE_DIR/vk_dynamic/native-xy" --kind native-xy
```

对 vk_renderpass/dx12 同样运行三种分析。质量 GTest 成功只表示采集及原生断言通过；还必须运行 Python 并检查其退出码，分析输出 `metrics.csv` 与 `analysis.json`，门槛失败返回 1。Performance 同样分析所有 120 样本、四种模式、必需 pass 标签和前后内存证据。`--require-long` 拒绝不足 1800 秒的 smoke。

产物目录为 `<root>/<vk_dynamic|vk_renderpass|dx12>/<quality|performance|stress>`。CSV 保存原始帧或 pass 数据，JSON 保存配置、聚合指标与资格。每次执行会覆盖该后端该类别的同名文件；要保留调参前后证据，应为不同运行设置不同 `SKY_TSAA_ACCEPTANCE_DIR`。文件写入失败视为验证失败。Metal 需要实际设备，Windows 结果和 MSL 编译不替代 Metal 验收。

## 结果

以下先保留首轮采集暴露的问题及测量协议修订历史，不代表当前仍未完成。三后端最终 Quality 数据在 `acceptance-hdr-final/<backend>/quality`，原生采集及最终分析器均通过；主性能、Native XY 与正式长期压力结果列于后续各节，完整质量比较和验证总数见 [implementation.md](implementation.md)。Metal 仍需实际设备验收。

- 画质 fixture 的 uint32 joints 顶点属性不在当前原生 raster 支持集合内，导致 Initialize 明确失败，未生成有效 Quality 序列。修正为 U_RGBA8、stride 32、weights offset 16；位置、关节索引、权重、动画、指标和门槛保持原值。
- `p1-resolve-quality.log` 的一次 DX12 初始化出现 5 条同名 RTX 3080 adapter 记录，否定最初“名称唯一”的匹配前提。同名记录数量不能用来推断物理 GPU 数量。采集工具已改用上述真实 native LUID/node 身份，不改变图像或性能指标、门槛。
- Weather `physical-wind-cache` v1 使用 8 步、scale 500，脚印滤波使连续风输入的噪声退化为常量，三个 None 风动画图逐字节一致；水平相机横跨地平线，同帧 current-only 重建在 ROI 内产生 max=75/255、MAE=4.875/255。原始 `acceptance-v1/vk_dynamic/weather/physical-wind-cache/metrics.csv` 同时记录 history weight 全图最大值为 0，不能将该差异诊断为历史残影。专项 fixture 修正为仰视可解析云层、32 步、scale 5000 与连续风位移；16×16 ROI、max≤4/255、MAE≤2/255 原门槛保留，修正后另目录采集，原始 v1 失败图像与 CSV 保留。
- `acceptance-v2` 目录的原 Quality 数据仍使用 protocol=1：高分辨 None 先 tone map/sRGB 编码再对 RGBA8 做 box，而 TSAA 在 HDR 平均后显示变换。非线性顺序不同，不能把这些误差直接解释为正确空间 reference 下的算法优劣。固定二值 unlit 细线 ROI `[125,187)×[30,130)` 的 6200 像素全部可从显示 reference 唯一对应 16 样本覆盖率；按已知 HDR 0.025/3 推导正确域后，32 帧 TSAA RMSE 从 0.232721 降至 0.175337、None 从 0.111596 变为 0.193643。域纠正解释 TSAA 43.24% MSE，但剩余 MSE 的 91.60% 位于零覆盖背景，仍有真实展宽残差。该推导只用于诊断，不是替代采集：原始 PPM/CSV 及 `reference-domain-diagnostic.{json,png}` 全部保留。
- 修订 2 的真实 HDR reference 先以原 1.5 重建核采集到独立 `acceptance-hdr-baseline`，不改变场景/门槛，也不将测量域纠正称为算法质量通过。该历史基线保留展宽和 disocclusion 门槛失败证据；单位 tent 核的最终三后端采集位于 `acceptance-hdr-final`，已按相同 protocol=2 和原门槛通过独立分析，前后残差及质量限制详见 [implementation.md](implementation.md)。

### 主性能采集（2026-12-07）

RTX 3080 上三后端主性能采集及独立 Python 分析均通过。Vulkan dynamic / render-pass 原始数据位于 `acceptance-final-validation/<backend>/performance`；DX12 首轮 4K statistics probe 因 16 MiB copy scratch 无法容纳 31.640625 MiB RGBA8 回读而失败，该失败目录保留。修复后使用满足原生 alignment/pitch 的目标 buffer 直接复制，没有增加预算；完整 DX12 重采位于 `acceptance-dx12-direct/dx12/performance`。合并结果为 `acceptance-final-validation/performance-three-backend-summary.{csv,json}`。以下是 32 帧预热、120 帧样本的 GPU total median / p95，单位 ms；PASS 表示样本和预算证据完整，不表示满足尚未设定的产品帧率目标。

| 后端 | 分辨率 | None | TSAA | None + outline | TSAA + outline |
|---|---|---:|---:|---:|---:|
| Vulkan dynamic | 1080p | 0.758 / 0.789 | 5.023 / 6.514 | 1.394 / 1.405 | 5.778 / 7.430 |
| Vulkan dynamic | 1440p | 1.180 / 2.629 | 10.051 / 10.254 | 2.284 / 3.726 | 11.343 / 11.537 |
| Vulkan dynamic | 4K | 2.368 / 3.814 | 20.587 / 21.899 | 4.768 / 6.214 | 23.285 / 24.611 |
| Vulkan render-pass | 1080p | 0.853 / 2.100 | 5.126 / 6.740 | 1.486 / 2.856 | 5.901 / 7.509 |
| Vulkan render-pass | 1440p | 1.258 / 2.517 | 10.194 / 10.441 | 2.387 / 3.781 | 11.496 / 11.735 |
| Vulkan render-pass | 4K | 2.468 / 3.926 | 20.828 / 22.085 | 4.903 / 6.354 | 23.634 / 24.989 |
| DX12 | 1080p | 0.708 / 2.155 | 4.319 / 5.900 | 1.374 / 2.826 | 5.091 / 6.666 |
| DX12 | 1440p | 1.211 / 2.648 | 7.501 / 9.039 | 2.382 / 3.825 | 8.863 / 10.415 |
| DX12 | 4K | 2.454 / 3.903 | 17.768 / 17.935 | 5.087 / 6.543 | 20.817 / 22.118 |

C++ 构建为 Debug，但不能据此把 GPU 成本归因于 shader 未优化。`CompileHostRaster` 和 `SceneTsaaRenderer::Prepare` → DEVELOPMENT resolver 使用默认 ShaderEnvironment，没有指定 `optimization`；`ShaderCompilerSlang` 仅在该选项存在时设置 Slang Optimization。因此本次 shader 使用已部署 Slang/backend 默认优化行为，未确认成 `-O0` 或 `-O3`。测得 4K TSAA resolve / history-depth median 分别为 Vulkan dynamic 10.923 / 5.148 ms、DX12 7.724 / 3.960 ms，是后续性能工作的实际基线。

三后端均实测整个 renderer 生命周期 history 高水位 199,065,600 字节（189.84375 MiB）、完整 history slots 高水位 2、snapshot 高水位 22,864 字节；最大 transient pool 528,998,956 字节，低于显式 536,870,912 字节预算，余量仅约 7.51 MiB。query 最大字节为 Vulkan 352、DX12 704。此高水位包括所有实际增长，不是只对前后采样值取 max；仍是逻辑字节而非 TSAA 独占物理显存。

| 后端 | 采样 LOCAL 最大字节 | 采样 NON_LOCAL 最大字节 | 采样 PrivateBytes 最大字节 |
|---|---:|---:|---:|
| Vulkan dynamic | 926,777,344 | 58,257,408 | 1,298,243,584 |
| Vulkan render-pass | 932,216,832 | 58,257,408 | 1,361,453,056 |
| DX12 | 964,182,016 | 251,060,224 | 1,574,694,912 |

进程内存值包含资源与诊断缓存，属于离散采样最大值，不证明 GPU 活跃时瞬时物理驻留峰值，也不用于三后端资源归因排名。Native XY 的 ABBA 对照和长期压力资格单独验收，不能由此主性能采集替代。

### Native XY 原生对照（2026-12-07）

最终有效数据为 `acceptance-native-xy-final/{vk_dynamic,vk_renderpass}/native-xy` 和隔离新进程重采的 `acceptance-native-xy-dx12-final/dx12/native-xy`，三个原生用例及最终独立 `--kind native-xy` 分析均 PASS。DX12 新采集记录实际 `validation_probe=ID3D12InfoQueue`、`validation_probe_hresult=-2147467262`（E_NOINTERFACE），确认 device 未启用 debug layer，满足计时协议。

历史 `acceptance-native-xy-final/dx12/native-xy` v2 仍标为 **INVALID-FOR-PERFORMANCE**，不被新结果覆盖。旧 SetUp 在测试重建 device 前启用过 debug layer，此进程状态不会因后续 validation=false 撤销，导致该轮 `validation=disabled` 元数据不可信。其图像和实际绘制计数证据仍有效，旧计时不用于性能验收或后端比较；初版分析器通过不能替代真实 validation 状态核验。

每后端 480 个样本满足 off/on/on/off、每段 32 帧预热和 120 帧测量；实际 acquired extent 全部为 1920×1080。所有样本的 prepared_draws、opaque commands/instances、motion commands/instances 五项计数在 off 时均为 1、on 时均为 1025。测试 wrapper 在 CPU preparation 后统一消费方副本的测试开关，确保该差异来自实际提交的绘制；生产默认策略未改变。

12 张计时外 phase=0 原生 RGBA 证据图均为 8,294,400 字节，中心 R=175、左上 R=0，三后端及全部 ABBA 段逐字节相同（SHA256 `b78c9948970eac97d43bd7bfb682788c1efd22b9a3987cf5fe6b1be27ecca7c7`）。这证明此固定场景中额外 1024 个 XY 外物体增加真实 opaque/motion 绘制，且没有改变该相位的可见图像，不扩展为所有场景或 jitter 相位等价。

| 后端 | total off median / p95 ms | total on median / p95 ms | on−off median / p95 ms | opaque median 增量 ms | motion median 增量 ms |
|---|---:|---:|---:|---:|---:|
| Vulkan dynamic | 4.071650 / 5.591550 | 4.230210 / 5.802880 | 0.158560 / 0.211330 | 0.065728 | 0.097280 |
| Vulkan render-pass | 4.079840 / 5.643620 | 4.308830 / 5.856030 | 0.228990 / 0.212410 | 0.079872 | 0.114688 |
| DX12（隔离新进程，实际 probe 通过） | 3.383300 / 4.891650 | 3.502080 / 5.035010 | 0.118780 / 0.143360 | 0.020480 | 0.079872 |

median/p95 和增量均由 CSV timestamp 样本独立重算；增量是两组分位数相减，不是逐帧配对差的分位数。DX12 原生 summary 的 total median 增量为 0.118784 ms，CSV 十进制精度下独立重算为表中 0.118780 ms，差异在原序列化容差内。opaque/motion 的完整分段分布保留在各自 analysis.json，不能仅用个别 p95 下降推断性能改善。三后端 transient 最大均为 91,238,400 字节，query 最大为 Vulkan 176、DX12 352 字节。该结果只量化固定 1080p 原生窗口的 GPU 成本，不代表吞吐率、presentation 延迟或长期稳定性。

### 正式长期压力（2026-12-07）

`acceptance-long-final/{vk_dynamic,vk_renderpass,dx12}/stress` 三个原生进程均退出 0，最终 `--kind stress --require-long` 独立分析全部 PASS。每后端请求 1800 秒，validation 开启、transient pool 保持默认 256 MiB；完成最后一个 128 帧周期才停止。各周期均恰有 View 0/1 两条同 sequence 统计，`sequence=frame+1`（另含初始化提交）；最终样本覆盖最后提交及全程逻辑高水位，没有缺失或重复周期。全部 samples/summary 的 failures=0，stopped=true，submitted_sequences=completed_sequences。

| 后端 | 实际时长 s | 超出请求 s | 压力帧 / 完成 sequence | 周期样本 / 双 View 统计行 | PrivateBytes 中位数增长 B |
|---|---:|---:|---:|---:|---:|
| Vulkan dynamic | 1800.61 | 0.613843 | 20,864 / 20,865 | 163 / 326 | 258,048 |
| Vulkan render-pass | 1805.14 | 5.142260 | 20,736 / 20,737 | 162 / 324 | 991,232 |
| DX12 | 1805.61 | 5.608220 | 15,488 / 15,489 | 121 / 242 | 1,564,672 |

时长沿用 summary 的显示精度。内存增长按实际 elapsed 的第 2 个时间四分之一与最后四分之一取最近秩中位数，从原始 samples.csv 重算；对应样本数依次为 40/43、39/43、30/32。DX12 summary 的十进制序列化写为 `1.56467e+06`，表中保留原始 CSV 算得的精确字节。全部增长远低于锁定的 67,108,864 字节门槛。

三后端 historyBytesHighWater 均为 17,971,200 字节、historySlotsHighWater=4、snapshotBytesHighWater=45,728 字节，随序列单调且在最后双 View 样本保留；分别低于 512 MiB、6 slots、64 MiB 上限。transient 峰值均为 32,256,556 字节（预算 268,435,456），query 峰值为 Vulkan 624、DX12 1248 字节（上限 1 MiB）。以下进程用量是每 128 帧离散采样最大值，不是 TSAA 独占物理驻留峰值。

| 后端 | 采样 LOCAL 峰值 B | 采样 NON_LOCAL 峰值 B | 采样 PrivateBytes 峰值 B |
|---|---:|---:|---:|
| Vulkan dynamic | 188,710,912 | 68,743,168 | 592,834,560 |
| Vulkan render-pass | 188,710,912 | 68,743,168 | 588,578,816 |
| DX12 | 151,945,216 | 195,211,264 | 734,236,672 |

执行负载必须随结论保留：三个 backend 压力进程同时运行；本地时间 03:04 起还并行执行 package 和非计时回归。这是有竞争负载下的持续 toggle/resize/双 View 复用、预算与停止收齐验收，不是独占 GPU 性能测试，不能用帧数或平均推进速度给后端排名。每个进程仍等待当前 GPU 完成后再提交下一帧，不证明同一 renderer 同时驻留两帧；并发/N+1 由专项 gate 测试承担。本次满足正式 1800 秒门槛，未执行推荐的 7200 秒扩展，不扩大为任意长时间无泄漏保证。

### Review 复验（2026-12-07）

Review 修复后的新 Quality 采集位于 `acceptance-review/{vk_dynamic,vk_renderpass,dx12}/quality`。每后端仍为六场景各 32 个测量帧，保存 None/TSAA/reference 共 576 张原生 PPM；修正后的 `python/tests/tsaa_acceptance.py --kind quality` 独立分析均退出 0，三后端各 **6/6 gates PASS**。各目录已生成 `metrics.csv` 与 `analysis.json`，相对前轮 `acceptance-hdr-final` 的完整指标及图像比较保存为 `acceptance-review/quality-comparison.json`。本节所有产物路径均相对 `cmake-build-debug/tsaa-verification`。

| Gate | Vulkan dynamic / render-pass TSAA | DX12 TSAA | 原协议上限 |
|---|---:|---:|---:|
| static edge RMSE | 0.106661204 | 0.106662641 | 0.175651457 |
| camera_pan edge RMSE | 0.103704146 | 0.103702942 | 0.189679447 |
| camera_pan temporal residual | 0.141663976 | 0.141665732 | 0.144748225 |
| rigid edge RMSE | 0.106495698 | 0.106497137 | 0.215097914 |
| skinned edge RMSE | 0.106217485 | 0.106218917 | 0.215553143 |
| disocclusion revealed MAE | 0.032504384 | 0.032504384 | 0.060000000 |

Vulkan dynamic 与 DX12 各自的 576 张图和全部聚合指标均与前轮完全相同。Vulkan render-pass 仅 `rigid/tsaa` 的 30 张图中合计 74 个 RGB 分量不同，最大绝对差为 **7/255**，不能描述为逐字节一致或仅 1 LSB 差异；其 rigid edge RMSE 从 `0.10649565758846039` 变为 `0.10649569778930887`，增加 `4.020084848344041e-8`。同场景 RMSE、MAE、temporal residual 分别增加 `1.9228089134792903e-8`、`9.928740014181203e-9`、`2.99086613808619e-9`，其余五个 gate 数值不变。这里只报告观测差异，不将其归因于某项修复，也不扩大为任意输入的等价证明。

当前三后端 Quality 统计均测得 historyBytesHighWater=1,382,400 字节、historySlotsHighWater=2、snapshotBytesHighWater=22,864 字节。前轮 Quality analysis 的 measured_logical_high_water 为 null，表示当时无该测量，不能当作零值来计算增长或下降。

`review-native-{0,1,2}.xml` 已按实际 testcase 与 suite 计数核对：每文件 16 项（RendererRuntimeTest 5、TsaaAcceptance 1、TsaaResolveNativeTest 10），三后端合计 **48/48 PASS**，failures/errors/skipped/disabled 均为 0。计数产物为 `review-native-counts.json`；Quality 的六项图像 gate 是上述独立 Python 分析结果，不能只由 XML 成功替代。

分析器 Review 修复后显式拒绝非有限数、缺失或非法无符号计数、错误 transient 预算配置，并将 stress 周期样本的 transient/query 字节与固定预算及 summary 峰值交叉核对；进程采样峰值和 PrivateBytes 增长也从 CSV 重算核对。`python/tests/test_tsaa_acceptance.py` 的六项测试使用明确标注的合成协议 fixture，覆盖有效输入与 NaN、缺字段、缺统计、隐瞒越预算峰值等负例，全部通过；这些 fixture 仅验证分析器，不作为 GPU 验收证据。

在此分析器下，既有 `acceptance-long-final/<backend>/stress` 的三份正式长压数据以 `--require-long` 重新分析全部 PASS，原帧数/时长仍为 Vulkan dynamic 20,864 / 1800.61 s、Vulkan render-pass 20,736 / 1805.14 s、DX12 15,488 / 1805.61 s。**这是旧采集数据的 CPU 复分析，本轮未重新执行三后端 30 分钟压力测试**，不能将原长期结果表述为 Review 修复后 build 的新长期实跑。原始数据、原分析与历史运行负载说明均保留。

既有主性能数据也完成 CPU 复分析：Vulkan 两模式来自 `acceptance-final-validation/<backend>/performance`，DX12 来自 `acceptance-dx12-direct/dx12/performance`，均 PASS；每后端包含 1,440 个 total 样本，transient 峰值均为 528,998,956 字节，满足显式 512 MiB 配置。该结果确认旧数据符合修正后的证据校验，不代表当前最终 build 已重新采集性能；后续新 Performance 数据单独记录。

上述旧长压/性能的新分析输出保存为 `acceptance-review/reanalysis/<backend>/stress-analysis.json` 与 `performance-analysis.json`，没有覆盖旧原始产物。`acceptance-review/reanalysis/summary.json` 记录六份输入/输出的绝对路径、资格、帧数或 total 样本数及失败列表。Metal 仍仅有静态审查与代码修复，以上 Windows 三后端结果不替代 Metal 原生验收。

#### 最后 wire/guard 修复版 Quality 复验

在最后 wire/guard 修复后重新采集的 Quality 数据保存为 `acceptance-review-final/{vk_dynamic,vk_renderpass,dx12}/quality`。三个独立 CPU 分析进程均退出 0，各后端 `analysis.json` 与 `metrics.csv` 已生成，仍为 **6/6 gates PASS**。本轮比较基线为同后端的首轮 `acceptance-review`，完整结果保存在 `acceptance-review-final/quality-comparison.json`。

三后端分别比较 576 张 None/TSAA/reference 图像，全部逐字节相同（合计 1,728 张，变化图像与 RGB 分量均为 0）；全部聚合指标、六项 gate 的值和上限也完全相同，沿用上表数值。三后端 historyBytesHighWater=1,382,400 字节、historySlotsHighWater=2、snapshotBytesHighWater=22,864 字节，同样与首轮 Review 一致。前段记录的 render-pass 74 分量、最大 7/255 差异属于首轮 Review 相对 `acceptance-hdr-final` 的历史比较，本轮 final 相对首轮 Review 没有新增图像差异。

本轮执行的是新 Quality 采集及其独立分析；既有 30 分钟长压的 CPU 复分析边界保持不变，最终 build 的新主性能采集单独记录。CPU 分析与图像比较均已完成退出，再由统一执行者安排独占性能采集。

### Review 最终 build 独占主性能（2026-12-07）

最后修复版的新主性能原始数据保存为 `acceptance-review-performance/{vk_dynamic,vk_renderpass,dx12}/performance`，独立于前述旧采集与 CPU 复分析。统一执行者使用一个全新测试进程，按 Vulkan dynamic、Vulkan render-pass、DX12 顺序运行三个 backend；采样期间未并发启动其它测试、build、cook 或 CPU 分析。全部 native 采集退出后才运行本节独立分析。`review-final-performance.log/.xml` 记录 **3/3 PASS**、0 failures/errors/disabled/skipped，总用时 **440.420 s**；这段用时包含 fixture 初始化等 CPU 工作，不作为 GPU 性能指标。

设备为 RTX 3080，C++ 构建为 Debug。shader 沿用默认 `ShaderCompileDesc` / ShaderEnvironment，未显式指定 `optimization`；因此是当前 Slang/backend 的默认优化行为，不能由 Debug C++ 推断 shader 为 `-O0`，也不宣称已验证 `-O3`。validation 关闭；每个分辨率/模式预热 32 帧、测量 120 帧，计时样本不含 readback/statistics。统计只在计时区间前后各采一次；每后端 12 组、**1,440 个 total 样本**、10,440 行全部 pass timing、24 条进程内存采样与 12 条 TSAA 统计，三后端共 4,320 个计时帧。

修正后的 `python/tests/tsaa_acceptance.py --kind performance` 三次分析全部退出 0，核对必需 pass、唯一完整样本、有限时间戳、当前 native adapter 身份与预算/高水位关联。各后端 `analysis.json` 已生成，合并产物为 `acceptance-review-performance/performance-three-backend-summary.{json,csv}`；JSON 包含采集条件、样本数与资源峰值，CSV 包含全部 261 组 backend/分辨率/模式/pass 的独立聚合。以下为 total GPU timestamp 区间的 median / p95，单位 ms。

| 后端 | 分辨率 | None | TSAA | None + outline | TSAA + outline |
|---|---|---:|---:|---:|---:|
| Vulkan dynamic | 1080p | 0.774624 / 3.873280 | 5.200350 / 11.545400 | 1.458400 / 4.575970 | 8.376320 / 15.104200 |
| Vulkan dynamic | 1440p | 1.205180 / 5.052900 | 10.916700 / 17.492400 | 2.283360 / 2.313220 | 12.590900 / 20.048100 |
| Vulkan dynamic | 4K | 2.375710 / 5.088290 | 17.079300 / 27.485900 | 4.758500 / 10.903900 | 20.012600 / 31.707400 |
| Vulkan render-pass | 1080p | 0.851488 / 3.992670 | 5.162300 / 13.710300 | 1.491140 / 4.597310 | 8.471260 / 14.597200 |
| Vulkan render-pass | 1440p | 1.282050 / 4.407330 | 11.009300 / 21.392000 | 2.407170 / 2.425150 | 12.718300 / 19.718300 |
| Vulkan render-pass | 4K | 2.482340 / 5.648380 | 16.949500 / 29.601100 | 4.918430 / 9.246590 | 19.622600 / 28.825400 |
| DX12 | 1080p | 0.705536 / 3.391490 | 4.356100 / 9.923580 | 1.375230 / 5.016580 | 5.133310 / 12.918800 |
| DX12 | 1440p | 1.208320 / 4.369410 | 9.953280 / 15.742000 | 2.380800 / 7.472130 | 11.514900 / 18.610200 |
| DX12 | 4K | 2.467840 / 7.899140 | 17.500200 / 26.206200 | 5.099520 / 13.500400 | 21.013500 / 32.547800 |

4K、TSAA 且不加 outline 时的关键 pass median / p95 如下；带 outline 的同项结果及其它 pass 保留在汇总中。

| 后端 | motion ms | resolve ms | history-depth ms |
|---|---:|---:|---:|
| Vulkan dynamic | 1.898500 / 4.264990 | 8.346620 / 12.740600 | 4.007940 / 8.538110 |
| Vulkan render-pass | 1.837060 / 4.777980 | 6.734850 / 14.560300 | 3.642370 / 7.592960 |
| DX12 | 2.035710 / 5.232640 | 7.728130 / 11.023400 | 3.926020 / 7.683070 |

本次显式设置 transient pool 为 **536,870,912 字节（512 MiB）**。三后端测得峰值均为 528,998,956 字节，余量约 7.51 MiB；不能据此声称默认 256 MiB 能容纳这组 4K 路径。生命周期 history 高水位均为 199,065,600 字节、完整 slots=2、snapshot 高水位=22,864 字节，分别在独立的 history/snapshot 预算内。query 峰值为 Vulkan 两模式 352 字节、DX12 704 字节。

| 后端 | 采样 LOCAL 峰值 B | 采样 NON_LOCAL 峰值 B | 采样 PrivateBytes 峰值 B |
|---|---:|---:|---:|
| Vulkan dynamic | 926,777,344 | 59,305,984 | 1,310,363,648 |
| Vulkan render-pass | 932,216,832 | 58,781,696 | 1,368,547,328 |
| DX12 | 964,247,552 | 253,157,376 | 1,658,544,128 |

**PASS 只表示本次协议完整且预算检查通过，不表示满足某个产品帧时目标。** 表内保留实测 p95，GPU timestamp 区间不等同 CPU 帧延迟、稳态吞吐或 presentation 延迟。该采集没有对 CPU 查找实现做受控 A/B，因此新旧 GPU 数值的变化不能归因于 CPU 查找优化。进程内存仍包含驱动及诊断缓存，是离散采样用量而非 TSAA 独占物理驻留峰值。旧性能表、失败阶段与长期压力证据继续保留；本轮新性能采集不替代 Review 修复后尚未重跑的 30 分钟长压，也不替代 Metal 原生验收。

### Review 长压协议 v2 与正式运行前验证（2026-12-08）

Review 后的新长压使用专用 `protocol=2`，Quality/Performance 的协议版本不随之改变。旧 `acceptance-long-final` 的 protocol 1 数据及上述 CPU 复分析继续作为历史记录保留，不能用当前 strict v2 分析器冒充新协议复验。首轮 `acceptance-review-long` 在发现真实 validation 证据与协议校验缺口后停止，`trial-status.json` 明确记录 `INELIGIBLE_ABORTED`、`counts_as_acceptance=false`；其原产物和 `protocol-before-fix/` 中的分析器副本保留，不计入正式 30 分钟验收。

v2 同时锁定 configuration 与 summary 版本、实际 backend/device 与 native adapter 身份、validation probe/scope、每 128 帧双 View 采样、inflight=2、逐帧等待 GPU 完成、256 MiB transient 预算和完整周期停止策略。每条周期统计必须满足 `sequence=frame+1`，View 0/1 唯一且齐全；实际 extent 必须为 `(320*scale,180*scale)`，其中 `scale=1+(((frame-1)//8+view)%3)`，不能仅证明尺寸非零。history/snapshot 的当前值与生命周期高水位、6 slots 上限、逐周期 transient/query 用量、进程采样峰值及 PrivateBytes 中位数增长继续独立核对，门槛未放宽。

每个 stress 目录必须含该原生进程完整、未改写的 `native.log` 和 `native.xml`；分析器记录两者 SHA256 与字节数。XML 必须只有对应 backend 的一个 `Windows/TsaaAcceptance.LongStress/N`，已运行并完成，failure/error/skip/disabled 均为零；完整日志必须有匹配的开始、成功结束和单项通过记录，任何 `[ERROR]`、`[FATAL]` 或 Vulkan validation ERROR 都使验收失败。仅有 summary 零值或自报 audit PASS 不足以通过。

Vulkan 使用 `validation_probe=vulkan_layer_and_process_log`、`validation_capture_scope=external_process_log`，核实实例实际启用 `VK_LAYER_KHRONOS_validation` 与 debug messenger，完整日志审计覆盖初始化、工作负载及销毁；缺 layer、debug utilities 或 messenger 的警告会被拒绝。Vulkan summary 仅报告实际 `validation_active=true`，不伪造未由 fixture 计数的 errors/warnings。DX12 使用 `validation_probe=d3d12_info_queue1_callback`、`validation_capture_scope=workload_and_renderer_shutdown`；初始化队列检查后注册 `IGNORE_FILTERS` callback，实时计数直至 renderer 停止并注销收齐 callback。ERROR/CORRUPTION 计入 `validation_errors`；初始化漏采、注册/注销或读取失败计入 `validation_capture_failures`，两者必须为零。`validation_filtered_messages_baseline`、`validation_filtered_messages` 和 `validation_storage_discarded_messages` 保留为 uint64 诊断；callback 注册后的有界存储队列丢弃不等于 callback 漏采，允许非零。完整进程日志审计仍为 DX12 的额外必需证据。

正式运行前，`review-long-callback-test.log/.xml` 中 `FiltersMustPreserveEveryDiagnosticSeverity` 与 `ValidationCallbackSurvivesQueueOverflowAndFiltering/2` **2/2 PASS**，后者实际注入队列容量溢出及过滤，验证 callback 持续采集。`review-long-analyzer-tests.log` 记录 **18 项 Python 单测 PASS**，覆盖固定协议、实际 resize、缺原日志/XML、错误或 skipped XML、错误 backend、原生日志 ERROR、非有限或缺失计数，以及 storage discard 允许非零但 callback error/capture failure 必须失败。fixture 为合成分析器输入，不作为 GPU 验收数据。三份既有 `acceptance-review-performance` 数据的纯函数回归也均 PASS，未重写原产物。

| 原生 smoke | 产物目录（相对 tsaa-verification） | 请求 / 实际工作负载 s | 帧 / 完成 sequence | 原生与独立分析 |
|---|---|---:|---:|---|
| Vulkan dynamic | `acceptance-review-long-smoke/vk_dynamic/stress` | 5 / 19.1556 | 128 / 129 | PASS / PASS |
| Vulkan render-pass | `acceptance-review-long-smoke/vk_renderpass/stress` | 5 / 19.4361 | 128 / 129 | PASS / PASS |
| DX12 callback | `acceptance-review-long-smoke-v3/dx12/stress` | 5 / 22.2087 | 128 / 129 | PASS / PASS |

以上均完成一个 128 帧周期，`long_stress_eligible=false`，仅验证采集/停止/分析协议，不替代 1800 秒门槛与长期内存增长检查。两个 Vulkan smoke 各保留一条 OBS hook layer API 1.3 与应用 1.4 不一致的警告，日志无 ERROR。DX12 smoke callback 实际记录 warnings=1412、errors=0、capture_failures=0，存储丢弃 388 条、filtered baseline/final=40/1893；日志保留 warning ID 820 的有界代表样本。其含义为资源创建时 optimized clear 与实际 clear 不一致，清除结果仍按指定值执行，但可能降低性能；本场景对应既有 fixed optimized clear 的 alpha=1 与实际 clear 差异，未将它误报为零警告，也未为消除提示在正式运行中修改资源契约。此前 DX12 smoke 的 filter 计数误判与原生存储队列容量失败保留为失败阶段，不纳入上述有效 smoke。

新的正式目录为 `acceptance-review-long-v2/{vk_dynamic,vk_renderpass,dx12}/stress`，`run-manifest.json` 记录 2026-12-08 00:07:24.940511 +08:00 启动信息及源码、分析器、实际运行二进制的哈希。三个独立进程并行各请求 1800 秒，期间不启动额外 GPU 测试、build 或 cook；这是有竞争负载的稳定性验证，不能用推进帧数比较后端性能。约 315–320 秒时只读抽查已完成周期：Vulkan 两模式各 28 周期/56 双 View 行，DX12 21 周期/42 行；resize、sequence、周期完整性均正确，采样 failures=0。三者已观察 history/snapshot 高水位分别为 17,971,200/45,728 字节、slots=4，transient 最大 32,256,556 字节，query 最大 624/624/1248 字节，均在固定预算内。该抽查没有调用依赖最终 summary 的验收入口，**正式 30 分钟结果及完整退出/日志/XML 核验仍待运行结束后追加**。Metal 原生验收边界不变。

#### Review 修复后正式 30 分钟结果（protocol 2，2026-12-08）

上述正式 v2 运行现已完成：`process-exits.json` 记录三进程全部 exit 0，`review-long-v2-{0,1,2}.xml` 各含对应 backend 的一个成功 LongStress 用例，合计 **3/3 PASS**，无 failure/error/skip/disabled。每个 stress 目录的 `native.log/native.xml` 与外层完整原始日志/XML 共六份逐字节相同。三次独立执行 `python/tests/tsaa_acceptance.py <backend>/stress --kind stress --require-long` 均退出 0，各 `analysis.json` 为 **PASS、long_stress_eligible=true**。这是 Review 修复后实际新跑的三后端 1800 秒验收，与旧 protocol 1 采集的 CPU 复分析分别保留。

合并结果保存为 `acceptance-review-long-v2/stress-three-backend-summary.{json,csv}`；JSON 包含配置、原始证据与分析输出路径及哈希、validation 审计、周期核对和精确内存统计。`source-integrity.json` 的 **108/108** 个记录均为运行前后 SHA256 相同，覆盖源码、分析器与实际运行二进制。三个独立进程并行，正式采集期间没有追加其它 native/GPU 测试、build 或 cook；期间只做轻量只读周期抽查。这是竞争负载下的稳定性与资源预算验收，帧数和推进速度不作为独占性能排名。

| 后端 | 实际工作负载 s | 周期停止超出 s | 压力帧 / 完成 sequence | 周期样本 / 双 View 行 | 第 2 / 第 4 时间四分之一样本 | PrivateBytes 中位数增长 B |
|---|---:|---:|---:|---:|---:|---:|
| Vulkan dynamic | 1807.09 | 7.09326 | 21,248 / 21,249 | 166 / 332 | 41 / 43 | 651,264 |
| Vulkan render-pass | 1807.94 | 7.94458 | 21,120 / 21,121 | 165 / 330 | 41 / 42 | 757,760 |
| DX12 | 1805.49 | 5.48782 | 15,616 / 15,617 | 122 / 244 | 31 / 31 | 6,488,064 |

实际时长与 overshoot 分别保留原 summary 的序列化精度；XML 用例总时长为 1817.845 / 1818.673 / 1816.129 秒，包含初始化和收尾，均覆盖工作负载。完整 CSV 周期从 128 连续至最终帧，无缺失或重复；每周期 View 0/1 唯一齐全、`sequence=frame+1`，实际 extent 与 v2 resize 公式一致。最终样本覆盖最后提交，summary 与全部周期 failures=0、stopped=true、submitted_sequences=completed_sequences，停止前完成最后一个 128 帧周期。

PrivateBytes 增长由原始 CSV 的第 2 个时间四分之一与最后四分之一最近秩中位数独立重算。两组中位数分别为 Vulkan dynamic 591,101,952 → 591,753,216 字节、Vulkan render-pass 597,991,424 → 598,749,184 字节、DX12 721,936,384 → 728,424,448 字节，均低于 67,108,864 字节增长上限。DX12 summary 写为 `6.48806e+06`，表中保留 CSV 算得的精确 6,488,064 字节，不把序列化舍入差当作增长变化。

三后端最终均保留 historyBytesHighWater=17,971,200 字节、historySlotsHighWater=4、snapshotBytesHighWater=45,728 字节；随序列单调，并由最终双 View 样本覆盖全部观测高水位，低于 512 MiB、6 slots、64 MiB 上限。transient 全程峰值均为 32,256,556 字节，低于固定 268,435,456 字节预算；query 峰值为 624/624/1248 字节，低于 1 MiB。周期用量同时与固定预算及 summary 峰值交叉核对。

| 后端 | 采样 LOCAL 峰值 B | 采样 NON_LOCAL 峰值 B | 采样 PrivateBytes 峰值 B |
|---|---:|---:|---:|
| Vulkan dynamic | 188,710,912 | 68,743,168 | 591,822,848 |
| Vulkan render-pass | 188,710,912 | 68,743,168 | 598,749,184 |
| DX12 | 151,945,216 | 194,162,688 | 728,883,200 |

两个 Vulkan 完整进程日志均有实际启用 Khronos validation layer 与创建 debug messenger 的正证据，ERROR/FATAL/validation ERROR 均为零；各保留一条 OBS hook layer API 版本警告。DX12 callback 覆盖 workload 与 renderer shutdown，实际 **errors=0、capture_failures=0、warnings=171,776**，有界日志样本仍为上述 warning ID 820。filtered baseline/final=40/134,183，storage discarded=170,752；这些存储诊断与实时 callback 采集分离，未将存储丢弃误算为漏采，也未将没有 `[WARNING]` 前缀的 callback 样本误述为零 warning。DX12 完整进程日志的 ERROR/FATAL 同样为零，原文、计数及哈希全部保留。

本轮通过证明当前修复版在上述固定负载和协议下完成三后端各至少 30 分钟的 toggle/resize/双 View 复用、预算与停止收齐验证。每进程仍逐帧等待 GPU 完成，不能据此推断单 renderer 同时驻留两帧；并发/N+1 由专项 gate 承担。进程用量是每 128 帧离散采样，不是 TSAA 独占物理显存峰值；未执行推荐的 7200 秒扩展，也不扩展为任意时长无泄漏保证。中止试跑、失败 smoke、旧长压和旧性能历史继续保留，Metal 原生验收仍待具备对应环境。

### 代码/spec 精简后的复验（2026-12-09）

本轮只精简局部 fullscreen 绑定、扩展匹配、prepare 输入收集和分析器重复检查；shader、预算、协议门槛和生命周期状态机保持原行为。新构建的 `simplify-native.xml` 记录 65 项原生测试通过，唯一 skip 为 DX12 不适用的 native acquire 探针；CPU、工具与天气定向结果统一记录在 implementation.md 的本轮表中。没有执行新的性能计时或 30 分钟长压。

新 `acceptance-simplify/{vk_dynamic,vk_renderpass,dx12}/quality` 各完成 192 个测量帧，固定 None/TSAA/reference 共 576 张图；独立质量分析各 6/6 gates PASS。三路径合计 **1,728 张图**与 `acceptance-review-final` 的对应图逐字节相同，没有缺失、额外或变化文件，见 `acceptance-simplify/quality-comparison.json`。天气/粒子定向用例 9/9 通过，其 150 张图及 12 份 CSV 与此前对应子集逐字节相同，见 `weather-comparison.json`；不将这个子集写成全部 27 项天气复跑。本轮采集用于行为等价和固定画质验证，测试进程部分并行，不作为性能结论。

`simplify-analyzer-equivalence.json` 比较精简前后分析器对既有四类产物（quality、performance、stress、native-xy）× 三路径的完整结果，**12/12 一致且无失败**；18 项分析器回归通过。Quality 派生 metrics.csv 重新生成，原始图与采样保留。此复分析不改变历史产品、性能及长压的采集版本、日期和负载范围，也不替代 Metal 实机验收。

### TSAA Review 修复后复验（2026-12-10）

本轮针对 TSAA Review 暴露的打包、算法、性能与生命周期缺陷完成修复并重新采集三后端 Quality 与 Performance，产物位于 `cmake-build-debug/tsaa-verification/post-review-fix/{vk_dynamic,vk_renderpass,dx12}/{quality,performance}`。

#### Quality（protocol 2，三后端各 **6/6 gates PASS**）

| Gate | 修复前 TSAA | 修复后 TSAA（vk_dynamic / vk_renderpass） | 修复后 TSAA（DX12） | None | 原协议上限 |
|---|---:|---:|---:|---:|---:|
| static edge RMSE | 0.106661 | **0.097615** | **0.097615** | 0.180768 | 0.175651 |
| camera_pan edge RMSE | 0.103704 | **0.099092** | **0.099093** | 0.176912 | 0.189679 |
| camera_pan temporal residual | 0.141664 | **0.123922** | **0.123934** | 0.134121 | 0.144748 |
| rigid edge RMSE | 0.106496 | **0.097656** | **0.097656** | 0.180222 | 0.215098 |
| skinned edge RMSE | 0.106217 | **0.097332** | **0.097332** | 0.180617 | 0.215553 |
| disocclusion revealed MAE | 0.032504 | **0.032504** | **0.032504** | 0.055457 | 0.060000 |

三后端实测 logical high-water 均为 `historyBytesHighWater=1,382,400`、`historySlotsHighWater=2`、`snapshotBytesHighWater=22,864`。

#### Performance（protocol 1，RTX 3080 独占单进程顺序三后端，三后端 **PASS**，单位 ms，median / p95）

| 后端 | 分辨率 | None | TSAA | None + outline | TSAA + outline | 4K `resolve` / `depth` / `overlay.depth` median |
|---|---|---:|---:|---:|---:|---:|
| Vulkan dynamic | 1080p | 0.0940 / 0.0990 | 0.5517 / 4.7755 | 0.1724 / 0.1832 | 0.6615 / 4.4329 | — |
| Vulkan dynamic | 1440p | 0.1268 / 0.1452 | 0.9133 / 4.8600 | 0.2907 / 0.3016 | 1.0914 / 6.1883 | — |
| Vulkan dynamic | 4K | 0.2646 / 0.2883 | 1.8541 / 7.1804 | 0.5471 / 4.8020 | 2.4631 / 7.8017 | 0.9871 / 0.3871 / 0.0348 |
| Vulkan render-pass | 1080p | 0.1177 / 0.1233 | 0.5623 / 1.3259 | 0.2153 / 0.2308 | 0.7466 / 1.2946 | — |
| Vulkan render-pass | 1440p | 0.1650 / 0.1755 | 0.9536 / 5.8503 | 0.2937 / 0.3072 | 1.0590 / 6.2797 | — |
| Vulkan render-pass | 4K | 0.3901 / 0.3967 | 2.6837 / 7.7069 | 0.7340 / 5.0747 | 2.8173 / 7.2859 | 1.2165 / 0.4803 / 0.0307 |
| DX12 | 1080p | 0.1147 / 0.1208 | 0.5724 / 1.5903 | 0.2202 / 0.2335 | 0.8878 / 4.4483 | — |
| DX12 | 1440p | 0.1505 / 0.1608 | 0.9001 / 5.6689 | 0.2980 / 0.3103 | 0.9994 / 5.9955 | — |
| DX12 | 4K | 0.4260 / 0.4731 | 1.9405 / 7.1270 | 0.5878 / 1.2636 | 2.2671 / 6.8219 | 0.9687 / 0.3492 / 0.0379 |

三后端 logical high-water 均为 `historyBytesHighWater=199,065,600`、`historySlotsHighWater=2`、`snapshotBytesHighWater=22,864`（显式 512 MiB transient 预算）。相对 2026-12-07 旧基线，本次运行 GPU 时钟也处于更高 P-state（`none` 与 `motion` 同比例下降），不把绝对毫秒差全部归因于 shader 优化；时钟无关的 `depth / motion` 比值由约 2.0× 降至约 1.6×，且 `overlay.depth` 4K 仅 ~0.035 ms。本轮未重跑 30 分钟长压与 Native XY，既有 2026-12-07/08 证据及 Metal 6.5 待验收边界保持不变。
