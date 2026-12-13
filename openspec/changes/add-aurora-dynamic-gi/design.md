# 动态 GI 设计

PC Vulkan/DX12 提供三条默认关闭的单次漫反射路径：软件 BVH Probe、直接 VCT、VCT 驱动的 Probe 辐照度缓存。它们共享场景几何、光照和资源机制，不依赖硬件光追。规格见 [Pipeline](specs/aurora-pipeline/spec.md) 与 [Renderer](specs/aurora-renderer/spec.md)，验收见 [verification.md](verification.md)。

## 模块归属

| 层 | 代码入口 | 职责 |
| --- | --- | --- |
| Foundation Core | [TriangleMesh](../../../engine/core/include/core/shapes/TriangleMesh.h)、[RayQuery](../../../engine/core/include/core/shapes/RayQuery.h)、Bvh | 通用三角形、射线查询和只读 BVH 数据；不依赖渲染或 GI |
| Aurora Core | [ISceneGeometryResolver](../../../engine/aurora/core/include/aurora/renderer/ISceneGeometryResolver.h)、[SceneGeometryCache](../../../engine/aurora/core/src/renderer/resource/SceneGeometryCache.h)、RenderMeshGeometry | 精确版本的通用几何/材质解析、惰性解码、冻结快照和预算 |
| Aurora Prepare/Runtime | PreparedScene、RendererRuntime | 按请求提取未裁剪输入、冻结资源、协调准备/构图和接纳通知 |
| Pipeline | [SceneRenderFeature](../../../engine/aurora/pipeline/src/SceneRenderFeature.cpp)、SceneMaterialContract、[SceneGi](../../../engine/aurora/pipeline/include/aurora/pipeline/SceneGi.h) | GI 设置、Lit 贡献者契约、方法选择和表面绑定 |
| Pipeline 几何 | [SceneGiGeometry](../../../engine/aurora/pipeline/src/SceneGiGeometry.h) | mesh-local BVH、实例/TLAS、变化识别和有界缓存 |
| Pipeline 渲染 | [SceneGiRenderer](../../../engine/aurora/pipeline/src/SceneGiRenderer.h)、[SceneVctRenderer](../../../engine/aurora/pipeline/src/SceneVctRenderer.h) | GPU 几何、Probe/VCT 更新、历史失效与提交恢复 |
| Adaptor | EnvironmentComponent、AuroraReflection、RenderSceneBridge | 既有 Environment 的反射设置与 World 提取 |
| Graph/RHI | 现有图声明、compiler、frame context | 通用资源、copy/raster、依赖、barrier、提交和退役 |

依赖方向为 Adaptor → Pipeline → Core/Aurora 接口。GI/Lit 语义不进入 Graph、通用材质 payload、PreparedRaster 或后端 compiler。保持既有目录、target 和模块入口；不新增 plugin。

## 一帧流程

```mermaid
flowchart TD
    A[Environment / World] --> B[Adaptor: SceneViewInput]
    B --> C[Prepare: 精确版本与未裁剪 LOD0 输入]
    C --> D[通用 ISceneGeometryResolver]
    D --> E[Pipeline: mesh BVH 与实例快照]
    E --> F[SceneGiRenderer: staging 与 GPU 增量]
    F --> P[Probe: trace / irradiance / visibility]
    F --> V[VCT: voxelize / relight / filter]
    V --> Q[可选 VCT-Probe: trace / cache / integration]
    P --> L[Lit 间接漫反射合成]
    V --> L
    Q --> L
    L --> G[通用 Graph / RHI 执行]
    G --> H[匹配 sequence 接纳后发布 Pipeline 历史]
```

1. GI 开启的 `SceneViewInput` 请求通用 `requireSceneGeometry`。Prepare 保留 visibility mask 和精确资源版本；普通 raster 仍做相机裁剪。
2. Runtime 冻结 resolver。没有几何消费者时，资源到达不触发三角形解码或材质数据复制。
3. `SceneRenderFeature::Prepare` 收集 `Requirements`；`SceneGiRenderer::PreparePrograms` 仅准备所需方法的具名 `Programs`，`PrepareGeometry` 准备不可变几何/staging；`PrepareGpuGeometry` 集中决定 GPU 分配复用和 repack 源保活。
4. `Build` 负责设置校验、兼容性、上传、VCT/Probe 编排和 Lit 绑定；两个 Probe 方法复用 `BuildProbes`。`SceneVctRenderer::Build` 只消费只读更新资源并返回七级 `RadianceImages`；由 `SceneGiRenderer` 单处绑定给 VCT-Probe 或 Lit，关闭/Probe 路径统一绑定 fallback。
5. 只有 `OnFrameSubmitted(sequence)` 接纳对应提案。GPU completion、借用保活和资源退役仍由既有 Runtime/frame lease 管理；接纳不等于完成。

## 缓存、失效与提交失败

| 数据 | 身份与所有者 | 生命周期 |
| --- | --- | --- |
| CPU 源/解码结果 | SceneGeometryCache，精确 resource key | 共享不可变 payload，第一次 Resolve 解码；冻结读者共享结果并占用预算 |
| mesh BVH/三角形 | SceneGiGeometryCache，product/revision/usageVariant/deviceEpoch/submesh | 跨实例/视图共享；版本变化才新建；最多四个既有 Core ThreadPool worker 构建，返回错误前收齐任务 |
| 实例快照/staging | SceneGiGeometry、MeshStaging、PreparedGeometry | 包含 TLAS、逆矩阵/材质/mesh offset 和正矩阵；静态复用快照，staging 准备后不可变 |
| GPU 内容 | GpuGeometry | 四个 GPU-only buffer；差分以 committed 为基准，pending 不代表内容已写入；仅保留一个旧接纳分配作为 repack 源 |
| 视图历史 | History，ViewId index + generation | 聚合设置、几何、Probe atlas/progress 与 VCT surface/radiance；`RequiresReset` 集中判断不兼容 |

`BeginFrame` 为新 sequence 从已接纳 map 创建有界 `pendingHistories`；准备、关闭、设置替换和视图淘汰只修改提案。几何与图像共享所有权，不复制 GPU 历史。匹配的接纳回调先发布 Probe/GPU/VCT 进度，再发布整个 map。Build、record 或 submit 失败后，下一 sequence 丢弃提案并从已接纳状态重试；恢复旧设置不会丢失原历史。

`ProbeHistory` 的 `Progress{next,cursor,refreshRemaining}` 区分 committed/pending。不兼容图像仍须初始化；GPU buffer 未接纳初始化前按 COMMON 导入，此后按 SHADER_READ 导入并导出。当前 Runtime 等前帧 encoding/submission 决策后才开始下一次 Prepare/Build，依靠同队列顺序保护旧读者；并行构图或多队列需要重新审查此契约。

通用 CPU 保留缓存复用 `maxPendingResourceBytes` 的数值上限，但有独立计数，不占上传队列的 pending counter；两个额度暂不能分别配置，也不是进程总内存上限。冻结快照持有的预算直到最后一个 owner 释放才归还。保留失败条目允许显式重发同版本 `ResourceCpuReady` 重试，即使 GPU 已 resident；成功条目复用，旧 frozen resolver 结果不变，不保留额外无预算载荷自动重试。

Pipeline 最近 mesh 缓存采用 524288 source triangles / 8192 entries 的 LRU 上限；在途快照可继续保活被逐出的版本。冷启动和新拓扑 CPU 工作仍同步。

## 动态增量

| 变化 | CPU 几何 | GPU 几何 | VCT |
| --- | --- | --- | --- |
| 静态 | 复用快照 | 0 上传 | 复用体积；Lit 仍查询 GI |
| 刚体变换 | 更新实例/TLAS，复用 mesh BVH | 合并变化的 float4 范围 | 重建旧/新 bounds，全部 relight/filter |
| 均匀材质 | 仅解析受影响材质 | instance patch | 重建受影响区域，全部 relight/filter |
| mesh 版本或成员变化 | 仅构建缺失版本，更新实例层 | 上传新 mesh，GPU copy 复用旧 mesh 块 | 重建受影响区域，全部 relight/filter |
| 灯光 | 无几何工作 | 0 上传 | 全部 relight/filter，不体素化 |
| 关闭/重启或布局不兼容 | 可保留近期不可变 mesh 缓存 | 按兼容性复用或初始化 | 接纳后清除/替换历史 |

通用解码支持 F_RGB32 position、stream offset/stride、U16/U32 index、submesh 与有符号 base vertex，先校验范围及有限值再发布。mesh/instance 匹配共用 `GetSceneGiInstanceKey`，不将一次变换当成新 mesh。

VCT dirty cell 重新查询所有当前相交贡献者，恢复移动/移除后露出的静态表面。旧/新 bounds 在 double 中转换，加入一个世界坐标 FP32 ULP 和体积相关舍入余量，再应用既有体素 padding。切片矩形合并后超过 512 个矩形或 75% 单元时全量回退。精度不足的世界坐标可能扩大更新范围；保证与全量 FP32 结果一致，不恢复亚 ULP 细节。强制全量重建用于正确性对照，不等同于内容变化。

## 三条算法路径

- **Probe**：固定网格、低差异球面射线、软件 TLAS/BLAS 遍历、八面体 irradiance/distance-moment atlas；Lit 使用八邻居、normal bias、backface 和距离可见性权重。首次及后续更新均遵守预算，未初始化 Probe 不贡献光，体积外为零。
- **VCT**：利用 BVH gather triangle/cell 交叠，2D slice atlas 保存表面法线、颜色和 plane offset；共面 tie-break 不依赖遍历顺序或 mesh 重打包索引。落后候选在属性编码前拒绝，相等距离仍完整比较。支持 32/64³、4/7 锥和辐射 mip；几何/灯光变化的 relight/filter 仍是全量。
- **VCT-Probe**：复用 VCT 体积，BVH trace 提供距离/背面信息，独立 cache pass 追踪辐射锥，再复用 Probe 积分和 Lit 查询。几何/材质/灯光变化触发保守的预算全局刷新；已访问批次覆盖旧历史，未访问 Probe 暂保留旧结果。最后一次变化后最多 `ceil(probeCount/probesPerFrame)` 个成功接纳帧完成刷新；持续移动不重启游标，拒绝帧不推进，强制同内容体素重建不触发刷新。

三条路径共享 `SceneGiTrace.slang` 的 directional/point/spot 光照、光度转换与遮挡查询。miss 不增加反弹光，环境/specular IBL 保持独立；间接漫反射在介质和 tone mapping 前合成。

局部单位不定义最小有效三角形面积或射线长度：CPU 用 double 判断共线，变换检查相对列长度的条件，求交使用相对误差界；局部射线不归一化以保持世界距离参数。边缘容差避免相邻面同时拒绝，法线在 cross product 与逆转置后分别重标度，防止平方长度上溢/下溢；奇异/非有限输入仍显式失败。

## Graph 边界与资源契约

| 通用改动 | 边界 |
| --- | --- |
| FrameComposer STORAGE 上传 | staging → GPU-only，满足 DX12 storage view；不识别 GI |
| BufferCopyPass profileLabel / timestamp | 仅为存活的带标签 copy 计时；标签不参与 culling，也不被后端解释 |
| OnFrameSubmitted 通知 | 只携带通用 sequence；历史意义归 Pipeline |
| PreparedDrawList::END | 通用枚举范围检查，不增加 GI draw-list |

[SceneGiPass.h](../../../engine/aurora/pipeline/shaders/SceneGiPass.h) 是权威布局，持久 `.slangh` 由它导出。Lit 仅绑定反射确认活跃的 uniform、sampler、Probe atlas 与 VCT radiance；更新专用 buffer 不因被 include 就成为表面 draw 的必需资源。原生测试验证实际绑定，MSL 编译通过不等于 Metal 实机验收。

## 设置、范围与 review 入口

设置经既有 Environment metadata owner 注册并使用通用反射面板。枚举使用 END 排他边界；关闭时仍要求完整设置合法，错误读取/编辑保留原有效输出。默认关闭兼容旧 World；`VCT Prototype` 与 `VCT Probe Cache Prototype` 标签保留实验属性。

支持刚体、indexed LOD0、均匀不透明且 depth-writing 的内置 Lit，最多八灯/八缓存视图、8192 instances/view、524288 unique source triangles；通用解码默认最多 262144 triangles/resource。最多 4096 probes、32..256 个二次幂 rays/probe、1..4096 probes/frame。固定体积、薄墙漏光、缓存滞后和四锥角覆盖仍有限制。不支持 skinned/deformed、贴图/自发光反弹、透明、自定义 shader GI、specular GI、级联/多体积或硬件 RT；不支持的贡献者显式报错。

Review 顺序：SceneGi/SceneRenderFeature → ISceneGeometryResolver/SceneGeometryCache → SceneGiGeometry → SceneGiRenderer 的 Build/UploadGeometry/接纳状态 → SceneVctRenderer → shader 与通用 Graph/RHI diff。测试入口与测量口径集中在 [verification.md](verification.md)，不再按每轮工作追加独立报告。
