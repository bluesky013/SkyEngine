Status: Implementing；已完成 **33/34 项**，仅 **6.5 Metal 实机验收**待环境。Windows 实现、2026-12-08 protocol v2 正式长压及 2026-12-10 TSAA Review 修复后的全链路质量/性能/无编译器打包复验均已完成。未 commit、未 archive。

最终改动与逐文件清单见 [commit-plan.md](commit-plan.md)；分轮实施和验收证据分别见 [implementation.md](implementation.md)、[acceptance.md](acceptance.md)。保留原任务编号，不将旧采集的复分析记为新构建实跑。

Metal 须补实际格式、motion/resolve、生命周期与失败恢复验证，MSL 编译或 Windows 通过不能替代。现有质量/性能限制、长压逐帧等待与 P0 实际 borrower 并发的区别继续保留；7.4 不表示 Metal 已验收或授权 commit/archive。

## 1. 基线与契约

- [x] 1.1 （基线已建立）固定细线、镜面、刚体/蒙皮、显露与天气序列；原核/最终核控制图与锁定门槛保留。protocol=2 使用真实 HDR 下采样 reference；天气采用同帧 None 对照，不冒充空间 supersampling reference。
- [x] 1.2 增加 None/TSAA 与有界参数、纯验证；覆盖旧文件缺字段、最后合法值/END/大整数、NaN/Inf 及失败保留旧值。
- [x] 1.3 在现有 metadata owner 注册配置并接入 Environment/SceneViewSettings 冻结与通用反射面板，验证保存/加载、撤销和 per-view 有效值。
- [x] 1.4 定义当前/历史相机、cut/reset revision、实例 reset、兼容签名和 previous 对象/pose 快照；保持 renderer 消费方接口及现有 target 边界。

## 2. 时域版本与生命周期

- [x] 2.1 在现有 Pipeline 实现逐 View accepted 历史、逐 sequence+View 候选及原子发布，复用 OnFrameSubmitted，不以 initialized 判断最新版本。
- [x] 2.2 覆盖 Build/Compile/encode/取消/Rejected 故障，失败不发布候选、不推进相位；Indeterminate 丢弃候选并进入原有 terminal/drain，worker 收齐后才通知 discarded 和回收 lease，保留真实失败诊断。
- [x] 2.3 落实单 View N+1、512 MiB image/64 MiB snapshot aggregate 边界；池满显式失败、Reset 仍计入借用资源；原生 gate 强制 writer/reader 同时未完成，最后 reader GPU 退休后才可复用。
- [x] 2.4 验证同父候选、旧 sequence 不回退、重复 View、开关交错、多 View/销毁；真实后端验证编码任务乱序收齐和 acquire 失败，原生 TSAA 验证零尺寸恢复不推进相位与 renderer Shutdown 排空。
- [x] 2.5 验证 cut、FOV/投影、depth mode、extent、输出映射、history 格式/单位及 scene/view/output/surface/context/device 世代失效和恢复；普通运动、曝光和滤波参数变化保持兼容历史。

## 3. Jitter 与运动

- [x] 3.1 实现 per-view Halton(2,3) 8 相位、accepted 后推进，形成独立 jittered raster projection；验证静止 motion=0、失败相位保留。
- [x] 3.2 （Windows 坐标专项已通过）View-local UV、普通/reverse-Z、透视/正交和离屏一像素 guard；八种旋转/镜像用独立显式期望表验证三后端，真实 acquire extent 变化由 Vulkan 两模式 probe 验证。原生窗口保守 XY 的实际绘制计数与 GPU 成本已由 7.2 独立 ABBA 对照验收。
- [x] 3.3 增加 coverage 一致的显式 motion program、参数权威头及 shader 导出/cook，接入刚体 previous world 和深度测试。
- [x] 3.4 （Windows 原生运动与失效已通过）真实双骨骼双时刻 palette、accepted pose、缺 previous、teleport、实例/skin/mesh/material/LOD 变化与恢复；缺 coverage 匹配 motion 的可见 opaque 整 View UNKNOWN_RESPONSE。任意 CPU 变形/WPO 仍要求 motion provider，不宣称已支持这些变形。
- [x] 3.5 （Windows 图像专项已通过）透视方向天空旋转/平移、正交平移与旋转首帧拒绝、previous linear depth、最近表面、显露、near-plane/out-of-bounds 与 history tap 拒绝均有原生序列；生产 weather sky 的保守 reactive 限制另行记录。

## 4. HDR Resolve

- [x] 4.1 增加 TSAA 开启时始终初始化的 HDR/depth/motion 路径，覆盖纯天空与无 draw 场景；禁用路径不增加资源/pass。
- [x] 4.2 实现稳定网格当前重建、history bilinear footprint 校验和独立 linear-depth history 写入，拒绝 read/write 同 backing。
- [x] 4.3 实现 YCoCg 邻域/方差 clipping、motion/luminance/reactive 权重与硬拒绝优先；补零方差、强高光、NaN/Inf 的 CPU/reference 用例。
- [x] 4.4 （Windows 合成验收已通过）FP32、未曝光 history 和显示锐化隔离已有证据；Pcurrent/Pprevious 合成比例、极端非法比率及单位变化回归已通过。当前实现 P=1，不将此项扩大为动态 pre-exposure 功能，也不将 P=1 当作比例变化已验收。
- [x] 4.5 验证真实图依赖、shader reflection 和格式能力；不支持组合返回 Unsupported，不引入异常、RTTI 或隐式 fallback。

## 5. 场景扩展与编辑器

- [x] 5.1 在现有 SceneRenderStageContext 增加 borrowed temporal 输入与响应声明，初始化/合并 mask，Unknown 活跃扩展整 View 拒绝并可诊断。
- [x] 5.2 （Windows 动态覆盖已通过）移动 alpha/premultiplied/additive、雨雪 atlas、zero-alpha/移除与背景显露均验证颜色实际贡献、覆盖硬拒绝及未覆盖区历史恢复；atlas RenderFrame 不等同 weather solver 集成。
- [x] 5.3 （Windows 保守响应已通过）解析天空/雾、物理云连续风动、固定时间下 density/lighting-cache 突变及移除均有实际 None 图变化和响应证据；物理天气仍整 View 拒绝、未提供介质 motion。
- [x] 5.4 （原生依赖契约已通过）固定 Manual 与未来 Histogram 的数据依赖：计量读取当前 TSAA 前 HDR，tone map 读取 resolved HDR。自动曝光属于另一 change，本项不新增自动曝光功能，不以接口预留代替验收。
- [x] 5.5 （Windows 编辑器回归已通过）非抖动辅助 depth、遮挡 outline 与双 View history 对照；真实完成的八相位中逐点 gizmo、拾取 snapshot/token 与选择稳定；UI/overlay 移除后的 history 与无叠加参考一致。首 GPU 冷启动等待与后续稳定性门槛分开记录。
- [x] 5.6 （诊断实现与原生统计已通过）已有 motion/validity/reactive/history-weight/reset/phase 显示；逐像素拒绝原因与异步统计已补齐并验证。需要菜单/工具栏时使用 EditorActionRegistry，不新增独立手搓入口。

## 6. 集中构建与原生验证

- [x] 6.1 关闭 SandboxEditor，保留现有 cmake-build-debug generator/3RD_PATH 并重新配置新增源文件；构建实际 Aurora.Pipeline.Static、Aurora.Core.Static、受影响资产/adaptor/module 与测试目标；修改 editor 时包含 SandboxModule。
- [x] 6.2 若修改构建组织，运行 CMakeSourceOwnership 或 python/tests/test_cmake_source_ownership.py，确认生产源码只有一个编译 owner。
- [x] 6.3 运行聚焦数值、反射、graph、生命周期及受影响 editor 回归，记录数量、命令与失败注入证据。
- [x] 6.4 在 Vulkan dynamic、Vulkan render-pass 与 DX12 跑真实 shader cook、motion/resolve/readback、最大在途和失败恢复场景；验证无源码产品装载。
- [ ] 6.5 （待实机环境）在 Metal 设备验证格式、采样/附件、motion/resolve、历史生命周期与失败恢复；当前只有 MSL 编译证据，不用 Windows 或编译通过替代实机验收。

## 7. 图像、性能与交付

- [x] 7.1 （固定画质门槛已通过）三后端最终 HDR 序列均满足原六项数值门槛，cut 首帧 history weight 为 0；1152 张 None/reference 配对控制图逐字节不变。单位重建核减少展宽/显露误差，但 camera temporal residual 与移动金属时序误差有所上升，保留为明确限制。
- [x] 7.2 （性能基线已验收）三后端 1080p/1440p/4K 四模式 warm per-pass/总帧 median/p95、motion/outline 增量及实际逻辑高水位齐备；原生窗口 XY 对照各 480 样本和同相位图像检查通过，DX12 独立进程额外验证实际 debug layer 关闭。记录 RTX 3080/驱动、显式 512 MiB transient 预算与排除项；不将基线通过称为未设定的帧率目标达标。
- [x] 7.3 （修复后 protocol v2 正式长压已通过）三后端分别运行 1807.09/1807.94/1805.49 秒，双 View 周期完整、零运行失败与 validation ERROR、全部提交完成并正常 stopped；PrivateBytes 中位增长分别为 0.621094/0.722656/6.1875 MiB，低于 64 MiB 门槛，逻辑高水位与 transient/query 预算合格。原始日志/XML 与实际 validation 证据独立审计通过，保留 OBS 层版本 warning 和 DX12 ID 820 性能 warning。此前产品及回归证据继续保留；长压逐帧等 GPU 完成，实际并发 borrower 安全仍由 P0 专项验证。
- [x] 7.4 更新本 change 的实施和验收记录并执行严格 OpenSpec 校验；实施/spec 一起待 review，commit 和 archive 各自等待用户明确确认。
