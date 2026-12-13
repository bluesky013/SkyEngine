## Context

TSAA 是原生分辨率的时域超采样抗锯齿，代码使用 `Tsaa` / `TSAA`。当前 33/34 项完成，Metal 实机验收待环境；实施和分轮证据见 [implementation.md](implementation.md)、[acceptance.md](acceptance.md)，当前待办见 [tasks.md](tasks.md)。

本 change 在现有 HDR 场景链中加入时域重建，复用 `FramePersistentImage`、逐图 import 和 `OnFrameSubmitted(sequence)`。该通知表示 GPU submission accepted，不是 GPU completion；历史与 previous pose 必须一起版本化。

算法参考 [Karis](https://advances.realtimerendering.com/s2014/index.html)、[Playdead](https://github.com/playdeadgames/temporal) 和 [FSR2 集成说明](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/master/README.md) 中的 jitter、重投影、裁剪及 reactive 输入思想；不引入这些实现或宣称质量/性能等价。

## Goals / Non-Goals

目标是改善边缘与高频 shading 的时序稳定性，支持相机、刚体、已有蒙皮和可诊断的透明/天气响应，并保证多 View、在途帧、失败和 GPU 退休安全。

首版不做 TAAU/TSR、动态分辨率复用、MSAA+TSAA、厂商 SDK、运动模糊、透明排序重构、独立云时域重建、通用后处理框架或默认启用。材质过滤、纹理 mip/各向异性及缺失 GI 仍由各领域处理。

## Decisions

### 1. 归属与配置

| 责任 | 现有 owner |
| --- | --- |
| 设置、GPU pass、算法及私有历史 | `Aurora.Pipeline.Static` |
| 通用冻结快照、提交协调、统计完成通知 | `Aurora.Core.Static` / renderer 接口 |
| 作者数据、World 提取与配置映射 | adaptor；不拥有 GPU history |
| 配置持久化与编辑 | `EnvironmentData/EnvironmentComponent` 的现有 metadata owner、通用反射面板和 `CommandService` |

不新增 target、模块、plugin 或目录层级；Core 不依赖 Pipeline、Animation、Weather 实现。调试 chrome 沿用 `EditorActionRegistry`。共享 Environment 只共享配置，每 View 的历史和 reset 独立。

`SceneViewSettings` 包含 `SceneTsaaSettings`，有效值冻结到 packet。枚举使用 `NONE=0, TSAA, END` 排他边界；外部整数先校验再窄化，非法值、NaN/Inf 或不支持组合明确报错并保留旧值。旧文件缺字段取 None。

| 参数 | 默认值与合法范围 |
| --- | --- |
| mode | None，显式启用 TSAA |
| historyWeight | 0.90；有限 [0,0.97]，稳定像素历史贡献上限 |
| varianceGamma | 1.0；有限 [0.5,2.0] |
| sharpen | 0；有限 [0,1]，只作用显示支路 |
| debug | Composite；REJECTION_REASON=7，既有 0–6 不变 |
| statistics | false；异步原始诊断，正式计时关闭 |

TSAA 要求 HDR、单采样、等分辨率与独占场景色生产；不支持时在投影或历史变更前返回 Unsupported。None 不抖动、不分配 TSAA 资源或增加 pass。深度阈值、jitter 和 motion 曲线保留为内部质量参数；默认值不代表适合全部内容。

### 2. 构图与共享输入

```text
冻结快照、accepted 父版本与 phase
→ 稳定剔除 / shadow
→ jittered opaque HDR + sampled depth
→ motion metadata
→ 有序场景扩展（sky/fog/cloud/particles + reactive）
→ MeasureSceneColor（当前 HDR 只读计量）
→ TSAA resolve + 独立 linear-depth history
→ 可选显示锐化 → exposure/tone map → outline/gizmo/UI
```

即使没有 opaque draw，TSAA 也初始化 HDR、depth 和 motion validity。Resolve 使用 fullscreen raster，历史颜色与线性深度分开写，避免依赖通用 MRT 或 float storage；所有读写和 export 经 typed FrameGraph，不读写同一 backing，不自行提交、等待或插 barrier。

共享 color/depth/response 的扩展 `Build` 必须保留既有贡献；测量入口则完全只读：

| 入口 | 共享输入访问 |
| --- | --- |
| extension Raster/Fullscreen | 附件必须 LOAD/STORE |
| extension Compute/Custom | READ 或保留旧内容的 READ_WRITE；WRITE 拒绝 |
| extension resolve / buffer-to-image copy | 不得以共享输入为目的资源 |
| MeasureSceneColor | Raster/Fullscreen、Copy、Compute、Custom 的任何写入均拒绝，包括 resolve 目的与 READ_WRITE |

访问仍受 usage、格式和后端能力校验；READ_WRITE 不新增 storage-image 支持，Raster storage-image 写沿用 Unsupported。非法操作使构图失败且不发布候选，后续合法帧继续此前 accepted 历史/phase。

`MeasureSceneColor` 在同 View 全部 Build 完成后按原扩展顺序调用，只用于实际 HDR 路径；LDR None 不调用。其输入是本帧 current color/depth/可选 response，不含 accumulated/sharpened 图；可声明独立输出，但不得保留借用 context/stage 或新建提交/等待 owner。独立自动曝光 change 可在此计量，tone map 消费 resolved HDR 与本帧曝光；本 change 不实现 Histogram 或适应算法。

### 3. 坐标、深度与运动

算法使用左上原点、Y 向下的 View-local UV。Halton(2,3) 取索引 1..8，减 0.5 循环，每轴偏移小于半像素。phase 在 View Accepted 发布后推进，首次/cut 归零，失败或其他 View 不消耗相位。候选冻结相位和父版本，不读可变全局 frame counter。

```text
u_j = u_0 + jitterUV,  jitterUV = (jx/W, jy/H)
motion = previousUnjitteredUV - currentUnjitteredUV
currentSampleUV = u + currentJitterUV
historySampleUV = u + motion(currentSampleUV)
```

history 位于稳定网格，不再加减 previous jitter。`ViewDesc::projection`、World 相机、shadow 和 picking 保持非抖动；Pipeline 冻结独立 raster projection、逆矩阵、历史矩阵及真实 acquired extent，沿用 `logicalToClip * sceneToLogical`。

固定离屏输出按最短边的一像素余量扩展 XY 剔除平面，覆盖 Halton 与旋转映射；原生窗口在 prepare 后 acquire 可能改变 extent，故 prepare 保留全部 XY 覆盖。两者均保留近远面、光源剔除与逻辑相机；不得用旧 extent 推导投影或误剔除。

`RenderDepthMode::{FORWARD,REVERSE,END}` 不自动改写调用方 projection：near/far 须对应 0/1 或 1/0，无效枚举拒绝更新并保留旧 View。场景 clear/材质 compare 转换一次，motion 保持 EQUAL；稳定 overlay、选择 mask、粒子与天气使用相同深度约定，shadow 保留自身正向约定。需要 depth 的扩展须声明 `SupportsReverseDepth`，否则 reverse View 返回 Unsupported。

previous 关联完整 `RenderEntityRef`（Scene/Entity generation），来自所选 accepted 图像版本，而非数组序号、裸指针或上一模拟 tick：

- 刚体使用 current/previous world 与两套非抖动 VP；蒙皮同时消费 current/previous palette，沿用 `RenderSkinningData`，不依赖 Animation 实现。
- 缺 previous、重新可见且无历史面、teleport、实例/mesh/skin/material/LOD/topology 变化使受影响 coverage invalid。teleport 使用对象 reset revision。
- CPU 变形、WPO、风摆和 UV 动画仅在 provider 提供兼容 previous 数据时有效；未知运动不能当静止，拓扑变化不能硬配顶点。

单独 motion raster pass 写 RGBA32F `(vx,vy,expectedPreviousLinearDepth,valid)`，用当前 opaque depth 只读测试。显式 motion technique 必须匹配 deformation、alpha-test、culling、depth bias 和 coverage；元数据不混合、全通道覆盖。完整身份匹配避免歧义，重复 motion 身份报错。缺少可靠 invalid coverage 或 depth/混合不兼容时整 View current-only，并报告 UNKNOWN_RESPONSE。

当前 3×3 最近可见表面用于保守 motion/depth 扩张；以统一线性距离比较 expected previous-camera depth 与 history depth，不能直接比较两个相机空间的当前 depth 或原始 Z。透视背景按方向重投影，只有旋转产生无限远运动；不把 clear depth 逆投影成有限点。正交背景忽略平移，朝向变化首帧拒绝、随后恢复；有限云层由 reactive 处理。

### 4. Resolve 与颜色单位

1. 以当前 3×3 邻域重建稳定样本 C，颜色权重为每轴 `max(0,1-distance)` 的乘积；保持内区常量/一阶矩，零 jitter 不额外模糊。variance、有限性、最近表面及 reactive 使用完整 footprint；前景几何像素忽略邻域背景天空的 reactive，避免天空响应沿轮廓渗入前景。
2. history 用 bilinear，直接在像素空间以连续范围 `[0, extent-1]` 验证 bounds（避免右/底边及非 POT 分辨率首行误报 `OUT_OF_BOUNDS`）；四 tap（含零权重 tap）分别验证有限性、背景/几何类别和深度，禁止依赖 clamp 拉伸屏外历史。
3. 深度判据基准为 `max(0.01m, 0.01*zExpected)`，并叠加最近表面的 minmod 轴向深度斜率补偿（`slopeX*|x-fx| + slopeY*|y-fy|`），兼顾掠射平面与轮廓跳变拒绝；按引擎米单位换算，背景 0、有效几何正值、invalid -1，不在插值后猜类别。
4. 在 YCoCg 中计算当前 min/max、均值和方差，以邻域范围和 `mean ± gamma*sigma` 的交集沿当前颜色方向 clip history；零方差、浮点负误差、极亮值均保持有限。
5. `w = historyWeight * motionConfidence * lumaConfidence * (1-reactive)`。confidence 均有限且在 [0,1]；motion 以像素计，0..16px 从 1 降到 0.2；亮度响应在物理尺度 tone-map 域计算相对对比并下界限制在 `[0.25, 1.0]`，避免高对比边缘/高光使历史权重塌陷。硬拒绝始终先于权重，不能被最小权重重开。
6. `Cout` 采用 Karis 亮度加权线性混合（`1/(1+luma)`）抑制单帧 HDR 高光闪烁并保持极值常量，保存未曝光、未锐化 HDR；可选锐化只输出显示图。统计、重投影和 blend 使用 FP32；无有限当前回退时输出有限黑色并 invalid，不让 NaN 污染历史。

`PHYSICAL_LUMINANCE_SCALE` 是固定单位缩放，生产路径 Pcurrent=Pprevious=1。显式 pre-exposure 的 `TsaaParams.exposure.xy` 分别为当前 P 和历史生产时冻结的 P；若存储色为 `P*physicalColor/S`，只在读取历史后、亮度比较/clipping/blend 前乘一次 Pcurrent/Pprevious。当前色和存储结果不重复乘；P 必须有限且严格为正，比率及缩放后颜色有限，否则 INVALID_HISTORY。普通 EV/display 变化不 reset，物理单位约定变化 reset；合成 P 测试不等于动态 pre-exposure 功能。

精确拒绝优先级、reason 编码、调试调色板及统计 ABI 统一定义于 [pipeline spec](specs/aurora-pipeline/spec.md#requirement-tsaa-evidence-and-diagnostics)，不在设计中再维护一份数值表。

### 5. 扩展与编辑器

扩展仅借用 raster 输入及可选 response，不拥有 history。`Stable/Reactive/Unknown` 默认 Unknown；实际活跃且无可信响应时整 View w=0，并诊断原因。Particle/Weather 必须显式集成，不能把未知扩展 fallback 当完成。

reactive 使用每 View 清零的 RGBA8_UNORM 二值 0/1，以 ONE+ONE 饱和加法合并，等价于二值 max，不推广为任意连续响应的精确 max。粒子、雨雪和 additive 根据实际覆盖写响应；物理天气无介质 motion 时保守整 View current-only，解析雾/天空处理实际受影响覆盖。时间/参数、LUT/sky-probe 版本变化降低历史信任；不以几何静止替代天气响应。

不默认复制整张 pre/post transparency HDR；mask 只降低信任，不提供透明深度或多层 motion 对应。天气内部稳定重建仍不在首版范围。

outline/gizmo/UI 不进入 history。深度测试 overlay 使用非抖动辅助 depth 与匹配几何（优先轻量 `"shadow"` depth-only technique，缺失时回退 opaque technique）；拾取保持独立的非抖动 snapshot/token 契约。shader 仍按权威 `.h → .slangh` 导出和真实 reflection 校验；previous object/palette 属于 Batch、view/motion/resolve 属于各 Pass，不扩成固定全局 UBO。motion technique 和 cook 产品入口显式声明（覆盖完整 `SKINNED × SHADOWS × IBL` 变体），支持无源码、无编译器 runtime。

### 6. 历史事务与退休

键包含 renderer、完整 FrameContextIdentity、ViewId、SceneId 和 reset generation；兼容签名覆盖 extent、projection/FOV/aspect、viewport rect、surface mapping/revision、history 格式和单位。每版本拥有 color/linearDepth、producer sequence、camera/jitter/单位和对象/pose 快照；不持久保存 GraphImageHandle。

`Accepted H → Candidate(sequence,View,parent=H) → Accepted C`：pending 按 sequence+View 保存，父版本与数据冻结；只在现有 OnFrameSubmitted 中原子发布 color/depth/camera/object/phase，旧 sequence 不回退。Build/Compile/encode、PacketApplied、initialized、Present 都不能代替 acceptance。同父候选可用相同相位；Runtime 当前一次收齐一个编码帧，管理器乱序测试不代表并行构建多个 packet。

| 事件 | 状态处理 |
| --- | --- |
| 首次、None→TSAA、cut/reset、Scene/View/context 世代或兼容签名变化 | current-only；Accepted 后成为历史，旧 backing 等真实退休，不 resample |
| 连续兼容运动、普通灯光/曝光变化 | 重投影/响应，不逐帧全局 reset |
| 未更新、隐藏、零尺寸、acquire 失败或无工作 | 不创建/发布有效候选，不消耗 phase |
| Build/Compile/encode/取消/Rejected | OnFrameDiscarded(sequence) 清理候选；accepted 与 phase 保持 |
| Accepted 后 Present 失败 | 保留 accepted；后续 surface 变化独立 reset |
| Indeterminate/device loss | 不复用不确定时域链；真实资源进入已有 terminal/drain |
| View/Scene/feature 销毁或关闭 | 移除对应逻辑版本；真实资源留至借用收齐 |

旧 Scene 退休只删除属于完整旧 SceneId 的版本，不能误删同 View 已转入新 Scene 的候选。重复 View 定义失败；同 View 多输出消费者共享一次 resolve。pending None 位于父版本与当前候选之间时冻结 current-only，失败的 None 不修改 accepted。

每图重新 import 历史；复用须同时匹配 context/View/extent/format，且没有候选、accepted owner、CPU graph 或 GPU borrower。Reset/Disable/View 或 Scene 销毁后被借用 backing 仍留池计费，旧 context 不复用，并在 Begin/Disable/Submit/Discard 及销毁事件中主动回收已无借用且不再匹配的死槽位。禁止简单双图 ping-pong、同步等待腾槽、无限扩池或新增 submit/poll owner。单 graphics queue 用既有账本/barrier 读取已 accepted 但尚未观察 completion 的历史，不支持跨队列历史。

Session 仅在同步 BuildView 借用 CPU Version；独立 motion pose GPU buffer 由图/slot 保活，不延长 CPU 版本链到 GPU completion。terminal 停止后续 submit；Shutdown 对编码 ticket 先 Cancel/TryCollect 收齐，再 discarded 和释放未提交 lease，最后等 GPU 与 feature 退休。

### 7. 资源与异步统计

| 资源/预算 | 契约 |
| --- | --- |
| history color / linearDepth | 跟随场景 HDR 精度（8/16 B/px）+ R32F（4 B/px）；同一稳定网格/表面规则 |
| motion / reactive | RGBA32F（16 B/px）/ RGBA8_UNORM（4 B/px）；实际查询采样/附件能力，不支持返回 Unsupported |
| history aggregate | 512 MiB，最多 64 View，每完整 ViewId 最多 inflightFrames+1 backing |
| accepted+pending snapshot | 64 MiB，每 View 最多 16384 对象；配额耗尽显式 OUT_OF_MEMORY |
| device transient pool | 默认 256 MiB，合法 (0,4 GiB]，初始化配置，无运行期 setter；原 512 objects、复用/淘汰和退休契约保留 |

transient 配置经 RendererRuntime/Instance/DeviceInit 到各后端既有 FrameTransientPoolLimits，0/越界在初始化边界拒绝。三个字节预算独立，不能互抵；统计包含被借用资源，但不包括原生对齐、driver cache 或物理驻留。

color+depth 每版本约 1080p 23.7/39.6 MiB、4K 94.9/158.2 MiB；N=2 的 N+1 池约 71.2/118.7 与 284.8/474.6 MiB，另计所有 transient/显示/overlay 和对齐成本。压缩 motion/history 或 compute 融合须另测，不能降低物理 HDR 精度冒充优化。

historyBytes/SlotsHighWater 与 snapshotBytesHighWater 在每次真实增长更新，即使统计关闭、后续失败或 Reset；color 成功即计字节，完整 color/depth 才计 slot，每个成功加入候选的对象计 snapshot。仅新 renderer 对象清零；这些是生命周期逻辑峰值，不能按 View 相加或称模式独占峰值/累计分配/物理 VRAM。

statistics 开启后独立 FSStatistics 写原始 RGBA8 诊断，经现有 graph copy 与 completion owner 异步读取，不进 history/显示变换。请求验证、容量上限、共享 readback 预算、预分配检查及失败/完成发布规则统一见 [renderer spec](specs/aurora-renderer/spec.md#requirement-bounded-asynchronous-image-statistics)。Map 失败报告 RendererFailure，不发布部分统计，也不撤销已 accepted 历史；GPU 完成后的 CPU histogram 和附加 copy 均有成本。

### 8. 验收与限制

[acceptance.md](acceptance.md) 保存固定场景、门槛、原始证据索引、失败阶段及最终结果；门槛锁定后不随实测放宽。验收覆盖数值 oracle、完整生命周期、实际 shader 产品/原生 GPU、None/TSAA/reference 动态画质和 warm median/p95 GPU/内存成本。检查常量/一阶矩/脉冲、静止 v=0、八种映射、蒙皮、显露、非有限/极值、两 View、overlay；画质同时测 ghosting 与模糊，不能以单张 PSNR 代替。

Windows 原生路径为 Vulkan dynamic、Vulkan render-pass 和 DX12；Metal 实机保持未验收。性能覆盖 1080p/1440p/4K、逐 pass 和总帧增量，排除 cook/统计/readback；性能 fixture 显式用 512 MiB transient，质量和长压用默认 256 MiB，不宣称默认预算支持 4K 全路径或达到未设定的产品帧时目标。

当前限制包括移动高光时序退化、较高 4K 成本、原生窗口保守 XY 工作量和无介质 motion。额外 motion 重绘、裁剪软化及大范围 reactive 的代价保留在报告中，锐化不用于掩盖错误运动。None 可恢复既有显示路径，在途资源继续退休。

## Delivery

实现、测试、delta specs 与记录同批 review；不调整目录/模块或其他 change。默认仍为 None。commit 与 archive 分别等待用户明确确认，Metal 未验收项不以 Windows 或编译证据关闭。
