# aurora-framegraph Specification

## Purpose

Define framegraph declaration, compilation, resource validation and execution contracts.

## Scope notes

### aurora-rdg

Specify Aurora frame graph declarations, immutable ownership, resource content and lifetime analysis, backend-specific compilation and encoding, and checked submission boundaries for supported renderer backends.
## Requirements
### Requirement: FrozenFrameGraph 编译与执行生命周期

RDG SHALL 保留 Setup -> Compile -> Execute 的语义阶段，具体入口为公共声明图 Freeze、对应后端完整 Compile、对应 DeviceFrameContext Dispatch/收齐编码结果；Queue Submit SHALL 为显式后续步骤。公共层 SHALL 提供 IR、诊断和可复用纯分析，不固定所有后端的 native pass、编码任务或 command buffer 数量。Compile SHALL 不执行 acquire、present、队列提交或编码 jobs。

#### Scenario: 由活动后端编译
- **WHEN** 同一份合法声明图交给已支持新协议的后端 FrameContext
- **THEN** 由相应后端生成匹配的 compiled plan，满足相同逻辑语义但允许不同 native scopes、编码任务和命令组合；尚未支持的后端明确返回 Unsupported

#### Scenario: dispatch 只读编译产物
- **WHEN** 编译结果进入 Dispatch
- **THEN** 编码任务只读其已冻结 payload/bindings 与显式前置任务发布的快照，不读取可变 setup graph、Scene ECS 或宿主对象

#### Scenario: Freeze 封口与保活
- **WHEN** builder 已 Freeze，调用方随后销毁 builder 和外部输入引用
- **THEN** builder 拒绝追加或修改声明，冻结图拥有 IR 和所需输入；编译/录制/提交依次保活资源，GPU 完成前不得覆写其仍在使用的内容

#### Scenario: 帧末状态转换
- **WHEN** 输出声明了最终状态
- **THEN** 后端在消费者完成后的合法 native 边界发出对应同步，候选最终状态仅在提交接受后进入账本

### Requirement: Resource declaration: Import vs Create

FrameGraph SHALL validate both imported and transient resource declarations consistently before pass lowering. Imported buffers SHALL match `buffer->GetSize()`, and imported images SHALL match `image->GetDescriptor()` in extent, format, mip levels, array layers, sample count, and usage flags. Format-vs-usage legality, cube-map invariants, and array-layer limits SHALL apply equally to imported and transient images. `BGRA8_UNORM` and `BGRA8_SRGB` SHALL be accepted wherever 8-bit 4-channel color copy or view operations are supported. Enum bounds on graph buffer states, copy directions, resolve modes, resource use kinds, and frame buffer kinds SHALL use exclusive `END` sentinels without holes.

#### Scenario: Imported image descriptor mismatch or illegal usage
- **WHEN** a graph imports an image whose declared descriptor differs from `image->GetDescriptor()` or binds an imported `D32` image as a storage or color target
- **THEN** `AnalyzeFrameGraph` rejects the graph explicitly before native compilation without invoking backend calls

#### Scenario: Imported buffer size mismatch
- **WHEN** a graph imports a buffer with a declared size different from `buffer->GetSize()`
- **THEN** `AnalyzeFrameGraph` rejects the graph explicitly regardless of whether the graph was constructed through `FrameGraphBuilder`

#### Scenario: Swapchain BGRA8 image copy
- **WHEN** a graph executes a `BufferImageCopyPass` targeting a valid `BGRA8_UNORM` or `BGRA8_SRGB` image with matching `TRANSFER_DST` usage
- **THEN** analysis and all native backends accept and execute the copy consistently

### Requirement: Compile 推导 barrier 并自动 emit

Compile SHALL derive exact native barriers and layouts without emitting illegal duplicate subresource transitions in a single D3D12 `ResourceBarrier()` call. On DX12, `ImageLayout::GENERAL` SHALL remain mapped to `D3D12_RESOURCE_STATE_COMMON` as the universal neutral inter-frame layout (supporting non-UAV offscreen targets while intra-pass `STORAGE` uses transition to `D3D12_RESOURCE_STATE_UNORDERED_ACCESS`), and `LoadOp::DONT_CARE` on an uninitialized target SHALL initialize native metadata before rendering so subsequent partial writes do not discard rendered pixels. Multi-subresource `ImageWriteBarrier` SHALL track initialization and state across every subresource in the declared range. End-of-frame `Finish()` transitions SHALL NOT force discarded transient resources into `GENERAL` or `COMMON`; instead, `FrameTransientPool` SHALL retain each pooled backing's last GPU layout/state for subsequent frame transitions.

#### Scenario: Aliased transient same-state reuse on DX12
- **WHEN** two non-overlapping transient render targets share a physical backing and both execute in `D3D12_RESOURCE_STATE_RENDER_TARGET`
- **THEN** DX12 emits valid barrier batches with no duplicate subresource transitions in a single `ResourceBarrier()` call and zero debug-layer errors

#### Scenario: DONT_CARE raster followed by partial copy on DX12
- **WHEN** a raster pass writes an uninitialized target with `LoadOp::DONT_CARE` and a subsequent pass uploads a partial rectangle via `BufferImageCopyPass`
- **THEN** the partial copy preserves the pixels rendered by the first pass instead of issuing `DiscardResource` over them

#### Scenario: Transient resource end-of-frame elision and cross-frame reuse
- **WHEN** a transient render target or depth buffer completes its last pass and is later reused from `FrameTransientPool`
- **THEN** the producing frame omits unnecessary end-of-frame `GENERAL`/`COMMON` transitions, and the reusing frame transitions accurately from the backing's retained native state with zero validation errors

### Requirement: Pass culling 自动剔除未消费 pass

Backward dead-pass culling SHALL preserve any pass whose outputs may still be visible after a sparse or conditionally zero-sized write. In particular, `ComputeIndirectDispatch` SHALL NOT unconditionally mark its declared write range as fully overwritten for culling purposes, so upstream clear or initialization passes remain live when an indirect dispatch may execute zero workgroups.

#### Scenario: Indirect compute dispatch after clear
- **WHEN** a pass clears or initializes a buffer or image and a downstream `FrameComputePass` uses `ComputeIndirectDispatch` writing to that resource
- **THEN** culling retains the upstream initialization pass even if the compute pass declares `WRITE` over the full range

### Requirement: Transient pool 复用底层 RHI 资源

`FrameTransientPool` SHALL evict expired entries in least-recently-used order, purge stale-epoch entries without starving active allocations, guard zero divisors and account for 3D depth and block-compressed footprints when estimating logical image bytes, retain each pooled backing's last native layout/state, and deduplicate per-compile retained shader/sampler references.

#### Scenario: LRU eviction and stale-epoch cleanup
- **WHEN** the transient pool reaches its object or byte limit after an epoch change or mixed hot/cold resource usage
- **THEN** stale-epoch entries are purged first and eviction removes the least-recently-used expired entry rather than hot per-frame targets

### Requirement: Resource 与 pass 名称使用 core::Name

Renderer feature、scene 和资源目录的逻辑名称 SHALL 使用 `sky::Name`；冻结图内资源与 pass 的执行身份 SHALL 由 graph identity 和索引表达，不要求每个 IR 节点携带旧 ResourceNode/PassNode 的名称字段。

#### Scenario: 名称与图内身份分离
- **WHEN** 同一 feature 在不同帧生成相同名称的资源
- **THEN** 逻辑名称可以相等，图内 handle 仍按不同 graph identity 校验，名称不授权跨图访问

### Requirement: 冻结图的类型化 pass payload

冻结图 SHALL 持有 BufferCopyPass、BufferImageCopyPass、FrameRasterPass、FrameComputePass 与 FrameCustomPass 的类型化声明；fullscreen 使用生成顶点的 FrameRasterPass，presentation 由输出调度器管理。后端 SHALL 生成自己的 native pass/encode plans，保留每个 draw/pass 的实际绑定和输入所有权；不提供旧 CompiledGraph 或可变 setup graph 的执行旁路。

#### Scenario: Raster payload
- **WHEN** 一个包含 RasterDraw 与显式资源绑定的 FrameRasterPass 被编译
- **THEN** native plan 保留对应输入快照，不从共享可变 View 或旧 DrawItem 列表重新读取

#### Scenario: native pass lowering
- **WHEN** 后端将多个 logical passes 合并或将一个 pass 拆成多个编码单元
- **THEN** 保留访问、绑定与绘制顺序语义及调试映射，不要求公共 executor 按同一 switch 遍历

#### Scenario: 公开 pass kind 的实际行为
- **WHEN** 图包含 Compute、FullScreen 或 Custom 等公开 pass kind
- **THEN** 受支持的 kind 生成并执行对应 native 命令，不支持者明确返回 Unsupported；Custom 只使用声明访问和获准 executor，不通过空分支伪报成功

#### Scenario: raster attachment 显式单 mip/layer
- **WHEN** RGBA8 color 与可选 D32 depth 从单 sample 2D image 中分别选择 mip/layer
- **THEN** 默认 view 选择 0/0，越界或选中 extent 不匹配显式失败；允许 base extent 不同而所选 mip extent 相同，viewport/scissor 使用选中 extent，原生 view/descriptors 不包含其它 cell

#### Scenario: attachment 内容只影响选中子资源
- **WHEN** pass 对选中的 cell 执行 LOAD、CLEAR 或 STORE_DONT_CARE
- **THEN** LOAD 只读取该 cell 的已定义内容，CLEAR/STORE 只定义该 cell，丢弃只失效该 cell；相邻 cell 和此前读版本保持独立，整图 export 仍要求全部内容，同 pass 采样 attachment 仍按整 image 拒绝

#### Scenario: MSAA color 的显式 resolve 目标
- **WHEN** 支持的 2/4/8× RGBA8 color pass 声明单采样 resolve image/view
- **THEN** 源为单 mip 2D render-target storage，目标是不同 image、同格式/所选 extent 的单采样 render target；源通过 CLEAR/LOAD 定义全部 samples，resolve 只定义目标 cell，源 STORE_DONT_CARE 不影响 resolve 结果，源后续 LOAD 仍要求源内容已存储

#### Scenario: resolve 范围与未支持声明
- **WHEN** 图声明越界 view、不同格式/extent、单采样源、多采样目标、DONT_CARE 源，或同 pass 采样 resolve target
- **THEN** 编译拒绝；未支持的 depth/stencil resolve 模式、多采样局部初始化、buffer-image copy 和 sampled binding 未接入时明确 Unsupported；resolve 不扩大整图 export 或其它 cells 的内容资格，死 resolve 随 pass 裁剪

#### Scenario: 多采样深度附件与 color resolve 组合
- **WHEN** raster pass 使用设备支持的 X2/X4/X8 RGBA8 color 与 D32 depth，可选 color resolve
- **THEN** depth 为单 mip、GPU_ONLY、DEPTH_STENCIL storage，选中 extent/sample count 必须匹配 color；不匹配、越界和未定义 LOAD 在 transient 分配前拒绝。深度 CLEAR/STORE 定义选中 cell 的全部 samples，丢弃后不可 LOAD，color resolve 不定义 depth 或其它 cells

#### Scenario: 多采样深度串并行与原生 scope
- **WHEN** 连续 passes 保留深度内容并跨多个 encode fragments 绘制，期间也可能写入其它 layer
- **THEN** 串并行产生相同的深度遮挡结果；Vulkan RenderPass 正确关联 color/depth/resolve 三附件，无 resolve 时保留相容多 subpass 合并；Dynamic Rendering 使用匹配的 depth view/PSO/inheritance；DX12 使用匹配 samples/array slice 的 DSV，color resolve 在全部 draws 后执行，其它 layer 内容不被误改

#### Scenario: D32 depth resolve 模式由调用方显式选择
- **WHEN** raster depth attachment 声明 resolve 目标与 MINIMUM 或 MAXIMUM
- **THEN** source 为支持的 D32 多采样 storage，目标为不同 backing 的 GPU_ONLY 单采样 D32 depth attachment，所选 extent 相同；mode 只表示数值 min/max，不按 compare/clear 推断，未指定或未知 mode 拒绝。设备不支持所选模式返回 Unsupported，不替换模式或隐式 shader 模拟

#### Scenario: depth resolve 内容与源存储独立
- **WHEN** source depth 由 CLEAR 或合法 LOAD 保证全部 samples 有效，pass 结束时 resolve
- **THEN** 只定义目标选中 cell，source STORE_DONT_CARE 不影响结果；源丢弃后的读取及未写目标 cell 的读取仍拒绝。后续单采样 raster 可 LOAD 目标；只消费目标也保留原 raster，死 pass 可裁剪，重复 resolve 的中间版本、物理身份和同 pass alias 限制不得丢失

#### Scenario: depth resolve 的可观察模式与三套原生实现
- **WHEN** 部分 source samples 的 depth 不同，后续单采样 raster 读取 resolve 结果进行深度比较
- **THEN** MINIMUM/MAXIMUM 产生预期的不同结果，串并行一致；Vulkan RenderPass 使用 depth-resolve subpass 扩展与正确 attachment index，Dynamic Rendering 使用 depth resolve attachment；DX12 在最后 draw fragment 后执行对应 resolve task；同时 color/depth resolve 及非零目标 mip/layer 不错配

### Requirement: Raster pass execute 由冻结 draw 驱动

FrameRasterPass SHALL 通过 RasterDraw 声明 shader、几何 streams、index type/offset、draw args 与 set/binding 资源。后端 SHALL 在 Compile 生成匹配的 pipeline 和不可变 bindings；编码时先绑定 Pipeline，再绑定实际活跃的 set 0/1/2/3（Global/Pass/Material/Batch）。切换 layout 后 SHALL 重新绑定所需 sets。动态偏移 SHALL 来自对应声明；几何绑定 SHALL 保留实际 vertex streams、offsets 和 U16/U32 index type，不得硬编码单 stream 或 U32。

#### Scenario: Raster draws 驱动绘制
- **WHEN** 冻结 draw 具有有效 shader 与 Batch bindings
- **THEN** Pipeline 先于所需 ResourceGroups 绑定，应用 dynamic offset 后发出该 item 的绘制

#### Scenario: 多 stream 与 U16 index
- **WHEN** 几何使用多个 vertex streams 与 U16 索引
- **THEN** executor 按其实际布局绑定所有 streams 和索引类型并 DrawIndexed

#### Scenario: 几何与常量属于图读取依赖
- **WHEN** indexed item 使用图中刚上传的 vertex/index 范围与带 dynamic offset 的 UBO 范围
- **THEN** 内容分析保留相应 producer，验证最终读取范围并生成 copy 到 raster 的同步；缺失 producer、越界、错误 usage 或不兼容 reflection 显式失败

#### Scenario: 完整 mip 链纹理采样
- **WHEN** raster draw 声明 RGBA8 Texture2D image 和独立 sampler，纹理由本图上传或先前 Resident 版本提供
- **THEN** 采样读取纳入内容依赖与存活区间，全部暴露 mip 必须已定义；保留 producer 并生成 VS/FS 采样所需同步，拒绝同 pass attachment feedback

#### Scenario: 显式 mip/layer view 与部分内容读取
- **WHEN** 2D/2D-array sampled view 只暴露 image 的一部分 mip/layer，而未暴露子资源没有内容
- **THEN** 图只为暴露范围建立读取依赖并保留其 producer，缺失任一所选内容或越界范围失败；全图 export 仍要求全部内容有效，view 不扩大 initialized 承诺

#### Scenario: shader 资源形态前置校验
- **WHEN** shader 声明 descriptor 数组、comparison/MSAA/storage 或当前 raster 路径不支持的 texture 类型，或者 view 形态与 shader 不匹配
- **THEN** adaptor 在创建 native shader 前拒绝不支持声明，Compile 复核绑定与 view；长度一数组和未知反射信息不得作为受支持 scalar 资源，cache 缺失类型元数据时拒绝加载

#### Scenario: array view 的相对坐标与片段一致性
- **WHEN** 多个编码片段采样不同 baseMip/baseLayer 的 array views，或只暴露一个 mip/layer
- **THEN** LOD/layer 相对各自 view，native SRV/view 范围一致，串行与并行读回一致；array image 的单层切片仍要求 array view 与对应 shader 类型

#### Scenario: sampled view 创建失败与提交退休
- **WHEN** Compile 在部分 native view 创建后失败，或已冻结 view 经取消、不确定提交或完成查询错误退出
- **THEN** 失败清理已创建的未提交对象并允许安全重试；正常编码不创建/修改 view，所有在途 view 与 backing 保活至成功完成或安全 teardown，取消通知和错误回执不提前退休

#### Scenario: 采样 descriptor 冻结与预算失败
- **WHEN** 多个 worker 编码不同 image/sampler/layout 的 draws，或者某次 Compile 的 descriptor 容量不足
- **THEN** 每 draw 的 bindings 在 Compile 冻结并按真实 set 绑定，worker 不写 descriptor；失败恢复本次分配，随后可在同一有效 lease 重试

#### Scenario: 旧新纹理版本同时在途
- **WHEN** 两个提交各自采样旧、新 image 版本，目录被 Prune 且外部 sampler/pins 被释放
- **THEN** 两个提交各自保留原 image/sampler/descriptor 到完成，回读结果保持各自版本，不因新帧绑定而覆写旧帧

#### Scenario: depth 在 scope 与片段之间保留
- **WHEN** D32 attachment 先 CLEAR 再 LOAD，draw 被划分为多个编码片段或 native scope
- **THEN** 仅首个需要清除的片段执行 CLEAR，depth 的 LOAD/STORE、同步及 secondary inheritance 保持有效，串行和并行得到相同遮挡结果

#### Scenario: 稀疏 set 与 layout 切换
- **WHEN** shader 仅使用 set 2，或相邻 draw 切换具有不同 bindings 的 shader layout
- **THEN** native layout 保持真实 set 编号，Pipeline 绑定后重新绑定该 draw 的全部所需 sets 和 dynamic offsets，不沿用不兼容状态

#### Scenario: PSO 复用不混入 draw 绑定数据
- **WHEN** 同一兼容 native scope 内多个 draw 的 program、vertex layout、固定状态及 attachment 签名相同，但 buffer ranges 或 dynamic offsets 不同
- **THEN** 可复用相同 PSO，逐 draw 绑定仍使用各自冻结值；program/layout、vertex stride/attributes、depth/blend 或 attachment 签名不同不得误用同一缓存结果

#### Scenario: 有界跨帧 PSO 与 native scope 缓存
- **WHEN** 后续帧使用相同 immutable pipeline/scope 签名，但 attachment 对象或动态绑定改变
- **THEN** 可复用设备缓存；epoch、shader/layout、vertex/fixed state、附件格式/sample、传统 scope/subpass 不同不得误命中。native scope key 包含 resolve/load/store/layout/dependency，framebuffer/views 仍由当前帧保活；LRU 淘汰只释放 cache owner，失败不入缓存，worker 不查询或修改缓存

#### Scenario: Compute 与 Custom 的声明执行
- **WHEN** 冻结图包含 FrameComputePass 或 FrameCustomPass
- **THEN** 受支持的声明进入后端编译和编码，缺失 encoder、资源访问不合法或超出设备能力时明确失败；不得空分支伪报成功

#### Scenario: shader 生成顶点
- **WHEN** program 的 vertex input 为空，item 使用 shader 生成顶点且 draw args 有效
- **THEN** 可以不绑定 vertex buffer；缺少必需 vertex input 的其它 item 应报告无效并跳过

### Requirement: Global ResourceGroup 生效

每个 raster draw 或 compute pass SHALL 显式携带其活跃 set 0 输入；Global 值属于 pipeline 的当帧共享快照，相机属于消费方 Pass set 1。Compile SHALL 在目标 shader/layout 下解析实际绑定，编码 SHALL 在 Pipeline 绑定后使用它们。不同 View/FrameSlot 的可变常量和 descriptor SHALL 独立，未完成 slot 不得覆写。

#### Scenario: Global 与 Pass 独立
- **WHEN** 主相机与 shadow view 共享 frame time，但相机参数不同
- **THEN** set 0 可共享不可变 frame 值，各自 set 1 保持独立相机快照

#### Scenario: required Global 输入缺失
- **WHEN** 活跃 shader 要求 set 0 但声明未提供
- **THEN** 编译拒绝，不从旧 graph-default ResourceGroup 隐式补齐

### Requirement: 已获取的输出 lease 导入

RDG SHALL 导入调度器已 acquire 的 viewport output lease，携带 image、extent、format、generation 和状态。Compile SHALL NOT 调用 Acquire 或 Present。只有有效输出可成为 culling 根；失效 lease SHALL 被拒绝，相关分支不得执行。

#### Scenario: 导入返回可用 handle
- **WHEN** 调度器已 acquire 成功并导入有效 lease
- **THEN** 得到可用于 color attachment 与 output export 声明的 handle，使用实际输出 extent/format

#### Scenario: backbuffer 是 culling 种子
- **WHEN** 有效 backbuffer 的 writer 没有其它 consumer
- **THEN** writer 仍为 live，以完成该输出

#### Scenario: 重复 Compile
- **WHEN** 同一 setup graph 使用同一有效 output lease 再次编译
- **THEN** 不发生第二次 acquire，不切换 image index

### Requirement: 图资源 handle 的类型与身份

FrameGraph SHALL 使用独立的 GraphImageHandle 和 GraphBufferHandle，包含 graph identity 与资源 index。默认 identity=0/index=UINT32_MAX 不代表有效资源；跨类型不能隐式转换。builder 与分析 SHALL 拒绝跨 graph、过期或越界 handle，以显式错误报告，不依赖断言或未定义行为。

#### Scenario: 不同图的相同 index
- **WHEN** 图 A 的 handle 被传给图 B
- **THEN** graph identity 校验失败，不解析为图 B 中相同 index 的资源

#### Scenario: 冻结后保留身份
- **WHEN** builder Freeze 后被销毁
- **THEN** FrozenFrameGraph 保留原 identity 和资源声明，后端计划使用同一图的 handles

### Requirement: Handle 生命周期分析

Compile 期 SHALL 对每个 handle 计算 `(firstUsePass, lastUsePass)` 区间。该区间用于：
- Transient pool alias 决策
- 推导 export 资源（lastUsePass 是终点的 import-原点资源）的最终 transition
- 裁剪后的 backing 复用；跨帧归还仍受 GPU lease 退休约束

Read pass / Write pass / Attachment pass 都计入使用。

#### Scenario: 单一 use pass
- **WHEN** Texture T 仅被 Pass A 写
- **THEN** firstUsePass = lastUsePass = A.index；同图后续不重叠区间可复用兼容 backing；跨图只有 GPU 安全退休后可归还

#### Scenario: 跨多 pass 使用
- **WHEN** Texture T 被 Pass A 写、Pass C 读、Pass D 读
- **THEN** firstUsePass = A.index；lastUsePass = D.index；T 在 [A, D] 区间内被池占用

### Requirement: Handle equality 包含 graph identity

GraphImageHandle 和 GraphBufferHandle SHALL 按 graph identity 与 index 同时比较相等性；同 index、不同图的 handle SHALL 不相等。不要求提供旧 RDGTextureHandle/RDGBufferHandle 的 hash 特化或跨帧 ResourceGroup 缓存。

#### Scenario: 同 index 不同 graph
- **WHEN** 两个 handles 的 index 相同但 graph identity 不同
- **THEN** equality 返回 false

### Requirement: Descriptor resolve 与访问声明

setup SHALL 声明 RG 中图资源的访问和 binding 意图；后端 Compile 解析 backing 后 SHALL resolve descriptor，或为不能提前完成的部分声明显式 CPU 前置任务。消费任务执行前 SHALL 发布不可变 binding 快照。经 descriptor 使用的纹理/缓冲 SHALL 同样声明 RDG Read/Write。最终 bindings SHALL 不被并发编码任务修改，并由 FrameSlot 保活至提交完成。

#### Scenario: transient HDR 被合成采样
- **WHEN** ScenePass 写 transient HDR，合成 pass 声明 SRV 读取
- **THEN** descriptor 指向 Compile 解析的同一 backing，图包含写到采样的 barrier，Execute 时无需访问 setup graph

#### Scenario: 编译后 worker 只消费绑定
- **WHEN** Compile 成功后多个 worker 并行编码使用 UBO 的 indexed items
- **THEN** descriptor 内容、PSO 和有效 dynamic offsets 已固定；worker 不解析 shader、不更新 descriptor 或修改共享 cache，所有引用保留至 GPU 退休

### Requirement: 读取版本与内容依赖

RDG SHALL 将每次 Read 绑定到其逻辑顺序前的生产版本，区分保留旧内容的 ReadWrite 和有完整覆盖证明的 WriteDiscard。attachment LOAD/部分写及其它保留内容操作 SHALL 追溯必要旧 producer；STORE_DONT_CARE 和未初始化范围不得被后续读取当作有效内容。Culling SHALL 沿内容依赖进行，之后按存活访问重建 RAW/WAR/WAW 和显式执行顺序，不能用资源的最终 lastWriter 代替读取来源。

#### Scenario: 中间读取与后续覆盖
- **WHEN** A 写 R，B 读 R 并产生导出 O，C 完整覆写 R 且无 consumer，只有 O 是根
- **THEN** A/B 保留，C 可剔除；B 读取 A 版本；若 R 的最终版本也被导出，则 C 保留且 B 在 C 覆写前读取

#### Scenario: UI LOAD 保留底图
- **WHEN** Scene 写 color，UI pass 使用 LOAD 在同一 color 上叠加并导出
- **THEN** UI 的内容依赖保留 Scene，不能只保留最后一个 UI writer

#### Scenario: 多段覆盖先前未定义读取
- **WHEN** A 从未定义范围复制到 R，B/C 分别完整覆盖 R 的两半，D 读取完整 R 并作为明确副作用根，且没有其它消费者依赖 A
- **THEN** A 被剔除，B/C/D 保留并定义 D 所需内容；不能仅因旧写的顺序冲突保留 A

#### Scenario: 单 mip/layer 写入不定义整图
- **WHEN** 未初始化 image 仅有一个完整 mip/layer 被写入，之后读取其它 mip/layer 或导出整个 image
- **THEN** 编译因未定义内容失败；只有已写入的子资源可读取，initialized 导入声明表示全部声明的 mip/layer 有效

#### Scenario: 子资源独立剔除与读取版本
- **WHEN** 不同 mip/layer 被分别写入，同一子资源在两次导出读取之间再次覆盖
- **THEN** 各读取保留自身所需的前序 writer；其它子资源的写入不覆盖其版本，被完整覆盖且无消费者的旧写可以剔除

#### Scenario: buffer 部分字节导入与物理身份
- **WHEN** imported buffer 声明 initializedRanges
- **THEN** offset/size 必须非空、无溢出且位于完整 buffer size 内，最多 256 条；范围排序合并后用于重复物理导入比较，顺序/重叠/拆分等价，冲突拒绝；initialized=true 与范围互斥，transient 不能声明已有内容

#### Scenario: 任意 buffer 读取不跨有效内容缺口
- **WHEN** copy、image upload、vertex/index/UBO 或 export 读取部分初始化的 buffer
- **THEN** 所需字节必须被初始范围和此前存活的写入完整覆盖，单字节缺口也拒绝；写入补齐后可读，声明不产生 roots、不保留已死的覆盖写、不继承 alias 旧内容

#### Scenario: 已完成前缀与候选 copy 共同定义完整版本
- **WHEN** 分块 uploader 导入已经成功完成的 RGBA8 前缀并声明当前块写入
- **THEN** 完整层/mip 与局部矩形共同表达初始内容，尚未成功完成的块不计入入口；图只在全部所需 texel 被入口和本图 copy 覆盖时允许完整读取，不借 initialized=true 扩大承诺

### Requirement: Typed CopyBlit 实际执行

CopyBlit SHALL 为 buffer copy 与 buffer-to-image upload 提供类型正确的 source/destination、拥有数据的 region 描述和真实 encoder emit。offset、pitch、mip、layer、extent 与后端对齐/格式约束 SHALL 被验证。其它公开 copy kind SHALL 有实现或显式 Unsupported，不得静默无操作。staging 与目标资源 SHALL 声明对应 RDG read/write 并由 slot lease 保活。

#### Scenario: Vertex index 与 texture 首次上传
- **WHEN** 图内包含 staging 到 vertex/index buffer，以及 staging 到指定 texture mip/layer 的 copy
- **THEN** compiled payload 不将 buffer 误解析成 image，执行真实 copy，后续 draw/readback 观察到预期数据并具备正确 barrier

#### Scenario: 非法 buffer copy 输入
- **WHEN** 输入含跨图 handle、溢出/越界范围、未定义读取，或实际设备/size/usage 与声明不符
- **THEN** Compile 返回明确错误，不产生可提交计划，也不遗留阻止该 lease 被 Discard 的借用

#### Scenario: DX12 紧密 image 数据与原生 footprint
- **WHEN** 图声明的完整 image copy 使用紧密 RGBA8 行，逻辑 buffer offset 不满足 DX12 原生 footprint 对齐
- **THEN** 后端在保持逻辑范围语义的前提下生成合法对齐 copy；若需要中间 backing，则保活到提交退休，不要求调用方猜测原生 row pitch，也不在 CPU 等待读回来重排

#### Scenario: 非零 mip/layer 的真实读回
- **WHEN** 在支持的 2D RGBA8 image 上，以非零 mip/layer 和紧密 buffer offset 上传并读回完整子资源
- **THEN** 原生 copy 使用对应 mip/layer、该 mip 的尺寸和 footprint；Vulkan 两种 compiler 与 DX12 读回一致，非法索引/范围显式失败，未支持的多 layer 单次 copy 显式 Unsupported；raster attachment 可显式选择单 mip/layer

#### Scenario: 局部矩形与显式 buffer 行距
- **WHEN** 单 sample RGBA8 的单 mip/layer copy 指定非零 origin、局部 extent，以及紧密或带 padding 的 buffer 行
- **THEN** Vulkan 两种 compiler 与 DX12 按相同区域执行上传/读回；pitch 单位为 texel，0 使用紧密默认，非零值不得小于 extent；非法范围/行距/地址溢出或超过内容分析预算在原生分配前失败

#### Scenario: 行间 padding 不参与内容依赖
- **WHEN** copy 的 buffer 行距大于有效行长度，只有每行实际像素 bytes 已初始化，末行之后没有额外 padding
- **THEN** source 读取只要求这些 bytes 有效，destination 只定义实际写入 bytes；其它 padding 保留原内容或未定义状态，不得因 copy 而允许导出未写 padding

#### Scenario: 矩形并集与覆盖前版本
- **WHEN** 多次局部写入的并集覆盖目标读取范围，读取前后又有相交矩形覆盖
- **THEN** 保留每次读取所需 producer；无消费者且被完全覆盖的旧写可裁剪，未覆盖空洞/其它 mip/layer/alias 旧内容不能补全读取，整图 export 和 sampled view 仍要求其全部内容有效

#### Scenario: DX12 首次部分写入的原生初始化
- **WHEN** 未初始化的 render-target backing 首次接受局部 upload
- **THEN** compiler 生成合法原生初始化和状态转换，encoder 不依赖未初始化 metadata；已有效内容的导入和后续矩形写入不得被 discard，原生初始化不扩大逻辑有效范围

### Requirement: 编译结果与提交状态发布分离

Compile SHALL 返回可检查的成功或诊断结果，不执行 acquire/present/submit。资源最终状态、upload receipts 与 GPU leases SHALL 作为候选提交产物输出；只有 Accepted submission SHALL 推进队列顺序状态账本，成功完成才推进 completed serial。重复 Compile 或丢弃未提交图 SHALL 不发布上传完成或资源全局状态。

#### Scenario: 编译两次后放弃
- **WHEN** 同一 graph 被重复 Compile，随后在 Submit 前放弃
- **THEN** 不额外 acquire，不产生成功上传通知，不推进资源的已提交最终状态，候选 leases 按未提交路径释放

#### Scenario: 实际录制回执与上传版本一致
- **WHEN** 后端已成功收齐全部 encode 任务及最终转换，交付 RecordedFrame
- **THEN** 回执保留对应不可变 graph 和实际录制的 live logical pass 集合；被剔除或编码失败的 copy 不能获得有效回执，common 不自行推测 native 执行结果

#### Scenario: 上传回执缺失或候选被覆写
- **WHEN** 上传批次的 copy 不在录制回执中，源/目标/范围/最终状态不匹配，或后续存活 pass 覆写该候选
- **THEN** 上传拥有者拒绝提交发布，保留可重试 CPU 数据；不能以 graphId 相同或 native buffer 创建成功代替精确内容证明

#### Scenario: 显式纳管的同队列跨图接续
- **WHEN** 第一图已 Accepted 但未完成，下一图在同一 context/graphics queue 导入同一已纳管 backing
- **THEN** 查询返回前图 accepted 最终状态及精确 token，下一图 initial 必须与之相符；不等 GPU 完成，不把候选或 completed 状态误作队列尾状态，不修改调用方 frozen graph

#### Scenario: 死资源与导出转换的账本参与
- **WHEN** 图声明包含被裁剪的已纳管资源，或只有存活导出的最终转换
- **THEN** 只有 native 编译计划实际使用的非 transient 导入形成候选；死声明不校验或发布新边界，导出转换成功提交后仍推进该资源状态

#### Scenario: 状态不替代内容证明
- **WHEN** 资源账本已记录 Accepted 或 completed 最终 layout/state，但导入未声明所读内容有效
- **THEN** 图仍按内容规则拒绝读取/export；不自动设置 initialized，也不因此发布资源 Resident

### Requirement: 后端完整编译与 native pass 构建

All backends SHALL honor the actual color attachment format during MSAA color resolve (including `RGBA16_SFLOAT`, `RGBA8_SRGB`, `BGRA8_UNORM`, and `R32_SFLOAT` on DX12), normalize zero-extent draw scissors identically to `{{0, 0}, extent}` (resetting non-zero offsets on Vulkan), and enforce uniform raster `STORAGE_BUFFER_DYNAMIC` support/rejection without silent omission on Metal. Backend object caches (`FrameObjectCache`) SHALL use hash-indexed LRU storage (capacity at least 2048) and compile PSOs/render passes outside the global map lock; `VulkanRenderPassCache` SHALL derive pipeline-key identity from canonical render-pass content rather than a monotonic counter so eviction never orphans PSOs. Immutable device capabilities and per-slot GPU profiling query pools/heaps SHALL be cached rather than recreated every frame, and Vulkan query readback SHALL wait (`VK_QUERY_RESULT_WAIT_BIT`) after fence completion.

#### Scenario: DX12 HDR MSAA color resolve
- **WHEN** a DX12 raster pass resolves an `RGBA16_SFLOAT` or `RGBA8_SRGB` MSAA color attachment
- **THEN** `ResolveSubresource` uses the actual attachment `DXGI_FORMAT` and produces bit-accurate output with zero debug-layer errors

#### Scenario: RenderPass cache eviction does not orphan PSOs
- **WHEN** `VulkanRenderPassCache` evicts an entry and later recreates an identical render pass
- **THEN** the canonical identity matches the prior entry and `FrameObjectCache` reuses the existing PSO without recompilation

### Requirement: Vulkan 独立 compiler 与对应 encoder

Vulkan SHALL continue to provide separate RenderPass and Dynamic Rendering compilers and encoders whose mode is fixed at `DeviceFrameContext` creation, while sharing internal non-raster pass lowering (`Copy`, `ImageCopy`, `Compute`, `Custom`), draw chunking, and `Finish()` helpers to eliminate duplication and behavioral drift.

#### Scenario: Identical non-raster behavior across Vulkan modes
- **WHEN** the same copy, compute, custom, and chunked raster graph compiles under Vulkan RenderPass and Vulkan Dynamic Rendering
- **THEN** both modes execute shared non-raster lowering and chunking while generating their distinct native render-pass and dynamic-rendering scopes

### Requirement: CPU EncodeTaskGraph 与 GPU 执行计划分离

后端 SHALL 分别表达 GPU 访问顺序/同步和 CPU 编码任务依赖。编码 DAG SHALL 只添加 CPU 数据发布、native encoder 生命周期、独占录制资源及结果组装所需的边；GPU producer/consumer 依赖 SHALL 不自动变为 CPU 串行边。每个任务 SHALL 有稳定结果身份和 executor 约束。SubmissionPlan SHALL 按确定的 GPU 顺序组装结果，不能按 worker 完成次序提交。未声明可并行的 Custom callback SHALL 使用 coordinator 串行路径。

#### Scenario: 上传与消费者同时编码
- **WHEN** upload 与 draw 需要的 backing/bindings/CPU packets 已冻结且 native 录制互相独立
- **THEN** CPU 可同时编码两者，GPU 仍执行 copy 到 draw 的必要顺序和同步

#### Scenario: 顺序敏感 draw 的分块
- **WHEN** 同一有序 draw 队列的连续片段在不同 worker 编码且后段先完成
- **THEN** native 命令仍按原片段顺序组装；拆分不会重复 clear 或丢失前段结果

#### Scenario: 片段数多于实际 worker
- **WHEN** 一个有序 raster 队列切成多个连续 draw 片段，任务数大于 worker 数且后段先完成
- **THEN** 每段使用实际执行 worker 的独立 recording ordinal，按稳定 task index 保存结果；RenderPass/DR 各自的 primary scope 按原顺序执行所有 secondary，读回与 inline 参考一致

### Requirement: 后端编译计划身份与单次消费

Vulkan and DX12 SHALL share an atomic work-pulling async encoding dispatcher in `rhi/common` (`FrameEncodingDispatcher`) dispatching at most `min(itemCount, workerCount)` worker jobs via bounded-wakeup `ThreadPool::ScheduleBatch`, with consistent `slot.issued`, retry, `Cancel`, `DEVICE_LOST`, and event-driven completion wakeup (`DeviceFrameContext::SetEncodingWakeup` -> `CpuRenderCoordinator`) semantics. Both backends SHALL take an inline serial fast path when planned parallel work is `<= 1` batch/task and SHALL scale draw chunking and DX12 contiguous command-list batching adaptively within `maxRecordingsPerSlot` so enabling `parallelNum > 1` never fails large scenes that succeed serially. DX12 worker partitions SHALL share one `ID3D12CommandAllocator` per `(slot, worker)` (with dedicated per-slot coordinator serial partitions) and run `const noexcept` parallel encoding without shared mutable error state; Vulkan worker secondary pools SHALL use `VK_COMMAND_POOL_CREATE_TRANSIENT_BIT` without `RESET_COMMAND_BUFFER_BIT` and SHALL execute small (`< 32`-draw) passes inline alongside secondary-CB heavy passes. Re-dispatching or re-compiling on the same `(slot, generation)` after cancellation or discard SHALL reset worker command pools via a monotonic encoding session ID and roll back uncommitted descriptor and scratch allocations. `Cancel()` SHALL validate lease ownership and terminal state. `Submit()` SHALL report `FrameErrorCode::DEVICE_LOST` (not `SUBMIT_REJECTED`) when the queue rejects with `GpuErrorCode::DEVICE_LOST`. DX12 frames containing `FrameComputePass` SHALL continue to allow parallel worker encoding while keeping `FrameCustomPass` on the coordinator path.

#### Scenario: Same-lease cancel and retry bounds worker command pools
- **WHEN** a frame plan is compiled, dispatched, cancelled, collected, and re-compiled on the same `(slot, generation)` repeatedly
- **THEN** worker command pools reset per encoding session, uncommitted descriptors and scratch bytes are reclaimed, and command-list and allocator counts stay bounded

#### Scenario: Large draw scene adapts within recording budget under parallel workers
- **WHEN** a scene whose draw count exceeds `maxRecordingsPerSlot * 32` is compiled and dispatched with `parallelNum > 1` on Vulkan or DX12
- **THEN** Vulkan scales secondary chunks (keeping small passes inline) and DX12 coalesces tasks into `<= min(maxRecordingsPerSlot, parallelNum * 2)` coarse batches using at most one `ID3D12CommandAllocator` per `(slot, worker)`, succeeding with bit-exact output

#### Scenario: Async encoding completion wakes coordinator without poll delay
- **WHEN** `RendererRuntime` runs with `encodeWorkers > 1` and a parallel encoding batch finishes on worker threads
- **THEN** the completion wakeup immediately unblocks `CpuRenderCoordinator` to collect and submit the finished frame ahead of preparing subsequent queued packets

#### Scenario: Device lost propagates exact error code on Submit
- **WHEN** `Queue::TrySubmit` fails with `GpuErrorCode::DEVICE_LOST`
- **THEN** `DeviceFrameContext::Submit` transitions to terminal state and returns `FrameErrorCode::DEVICE_LOST`

### Requirement: FrameGraph internal stages preserve declaration and lifetime semantics

FrameGraph analysis SHALL separate declaration validation, pass access collection, culling and content/lifetime validation without changing public graph declarations or native backend ownership.

#### Scenario: Invalid declarations belong to a culled pass
- **WHEN** a pass contains an invalid declaration and has no surviving output
- **THEN** analysis rejects the declaration before culling with the existing error classification

#### Scenario: An overwritten producer reads undefined contents
- **WHEN** a producer is fully overwritten and its pass is culled
- **THEN** content validation does not require the culled pass's inputs to be defined

#### Scenario: Binding declarations are out of binding-number order
- **WHEN** compute or custom bindings are declared in a non-sorted order
- **THEN** Custom callback arrays retain declaration order and native dynamic offsets retain binding order

#### Scenario: Native compilation fails after allocations
- **WHEN** a backend fails while preparing a pass
- **THEN** its existing lease rollback and error precedence apply, and submitted or borrowed resources remain retained until safe retirement

### Requirement: Compute/Custom pass 的声明访问

`ValidatePassKinds` SHALL allow a single buffer to serve disjoint `INDIRECT` and read-only `STORAGE`/`UNIFORM` (or disjoint `UNIFORM` and read-only `STORAGE`) bindings within a pass, reject writable `STORAGE` combined with another buffer state on the same buffer, and reject conflicting overlapping writable `STORAGE` accesses (`READ`+`WRITE`, `WRITE`+`WRITE`, or conflicting `READ_ONLY`/`READ_WRITE`) within the same Compute or Raster pass before backend compilation (while `FrameCustomPass` allows repeated declarations for callback-managed synchronization). `ValidateFrameFormatFeatures` SHALL guard null/out-of-bounds references, cover `FrameCustomPass` and `D32` (keeping `RGBA16_SFLOAT` exempt per mandatory 16-bit float filtering), and SHALL NOT falsely reject a shader stage that samples a filterable format with a `LINEAR` sampler alongside an unfilterable format with a `NEAREST` sampler.

#### Scenario: Indirect compute reading the same buffer as indirect and read-only storage
- **WHEN** a `FrameComputePass` uses `ComputeIndirectDispatch` and also binds disjoint ranges of the same buffer as read-only `STORAGE` or `UNIFORM`
- **THEN** graph analysis accepts the pass instead of emitting a uniform-vs-storage conflict error

#### Scenario: Intra-pass storage read/write hazard
- **WHEN** a Compute or Raster pass binds overlapping ranges of the same writable storage buffer or storage image subresource as both `READ` and `WRITE` (or conflicting `WRITE`+`WRITE`)
- **THEN** graph analysis rejects the pass explicitly across all backends instead of allowing a silent race on Vulkan or a late compile failure on DX12

### Requirement: Compute/Custom 的后端编码

每个后端 SHALL 在自己的 Compile 中为 Compute/Custom 生成 native 计划：按声明和 descriptor 类型把 buffer/image 从当前状态转到 uniform/shader read 或 unordered access，编码实际 dispatch 或 Custom 回调，并在后续 pass 前恢复所需状态。Compute/Custom SHALL 在 coordinator 串行编码；Custom SHALL NOT 声明并行。没有 native 能力或声明超出当前支持范围时 SHALL 返回 Unsupported，不得空分支伪成功。

Vulkan RenderPass 和 Dynamic Rendering 两套 compiler SHALL 各自生成对应计划；RenderPass 模式 SHALL 在 Compute/Custom 前后结束并重新建立 native scope，不得跨该 pass 合并。DX12 SHALL 在 DIRECT list 上完成 state transition 与 dispatch/自定义命令；同状态 UAV 访问 SHALL 保留必要的 UAV 依赖，uniform buffer SHALL 使用 constant-buffer 读取状态，dynamic-only set SHALL NOT 绑定不存在的 descriptor table。Vulkan storage 同步 SHALL 覆盖 Custom 允许的 graphics/compute 阶段及其前后依赖。Metal SHALL 使用 compute encoder 或当前命令缓冲，并以 encoder 边界或显式 memory barrier 满足跨 encoder hazard。

#### Scenario: Compute 写 buffer 后 copy 读回
- **WHEN** 图先执行写 storage buffer 的 Compute，再用 copy 读到 host-visible buffer
- **THEN** Vulkan 两种模式和 DX12 都产生 dispatch、正确 barrier 和 copy，读回内容与参考一致；Metal 在真实设备上按同一图得到相同内容

#### Scenario: Compute 与 raster 的内容顺序
- **WHEN** Compute 写 storage image 后由 raster 采样，或 raster 写入后由 Compute 读取
- **THEN** barrier 的 src/dst stage 与 access 反映实际生产/消费关系，读回结果不受 pass 声明顺序以外的偶然执行顺序影响

#### Scenario: Custom 串行编码
- **WHEN** 图包含 Custom pass，且其 encoder 使用 RHI 命令写入声明的 buffer
- **THEN** 该 pass 在 coordinator 路径执行，前后 barrier 由声明推导，worker 不并发调用同一 encoder；读回内容正确

#### Scenario: 动态偏移与声明顺序
- **WHEN** Compute 以非 binding 升序声明动态 UBO，且实际内容仅存在于 dynamicOffset 指向的区间
- **THEN** 内容分析与裁剪使用有效偏移保留 producer；Vulkan/Metal 按 binding 升序传递 offsets，DX12 绑定有效 root CBV，GPU 读回一致；越界与溢出声明失败

#### Scenario: compute storage view 不扩大内容定义
- **WHEN** Compute 为多 mip image 选择一个 storage mip，或用默认 view 暴露多个 mip
- **THEN** 单 mip 声明只定义对应内容，其他 mip 仍不可读取或完整 export；多 mip storage view 在分配前被拒绝

#### Scenario: Custom storage image 的 sample 与 mip 契约
- **WHEN** Custom 以 STORAGE 声明 image，不论 access 为 READ、WRITE 或 READ_WRITE
- **THEN** image SHALL 为 X1；X2/X4/X8 STORAGE image SHALL 在分析阶段拒绝，包括同时声明 RENDER_TARGET usage 的情况；X1 的合法访问范围允许跨多个 mip

#### Scenario: Compute 资源在 CPU 图释放后保活
- **WHEN** Compute 使用 shader/sampler，提交 Accepted 后 CPU 图和外部引用被释放
- **THEN** GPU bindings 保持 shader/sampler 到完成或安全 teardown，不能随 CPU 图提前销毁；完成后允许退休

#### Scenario: Custom 失败与设备丢失
- **WHEN** Custom 回调返回错误，命令结束操作同时失败
- **THEN** 后续回调不再执行，已接受的编码任务仍收齐，失败不提交；任一 DeviceLost 优先于可恢复错误

#### Scenario: 只读 storage 声明
- **WHEN** Custom 以 STORAGE + READ 读取 storage-only image 或 buffer
- **THEN** 不要求 sampled/uniform usage，保留生产者和 storage/UAV 依赖，不定义新内容；未初始化读取失败

#### Scenario: 同 pass 的不兼容资源类型
- **WHEN** 同一物理 buffer 同时用于 UNIFORM/STORAGE，或同 image 重叠 mip/layer 同时用于 SAMPLED/STORAGE
- **THEN** Compute/Custom 声明失败且不依赖 binding 顺序；相同类型重复绑定与非重叠 image views 允许

#### Scenario: 非零 dispatch 契约
- **WHEN** Compute 的 groupsX/Y/Z 任一为零
- **THEN** 返回 INVALID_ARGUMENT，不执行 dispatch、不定义 WRITE 内容；no-op 支持须另行定义内容、依赖和裁剪规则

#### Scenario: 无资源的副作用 pass
- **WHEN** Custom encoder 非空、sideEffect=true，且没有 buffer/image 声明
- **THEN** pass 仍被编码并调用一次；真正无工作图仍返回 NoWork，仅有资源边界转换的图仍执行必要转换

#### Scenario: Metal 原生校验
- **WHEN** Metal 编译 Compute 的 shader、buffer range/offset 或 image view
- **THEN** 验证 compute stage、实际资源 usage/形态、有效范围、引擎公布的 uniform 对齐和原生反射的 active buffer 对齐；组内线程各轴和总数分别遵循 device/pipeline 限制，不以其限制 dispatch 组数；非法参数返回 INVALID_ARGUMENT，必要元数据缺失返回 UNSUPPORTED

#### Scenario: Metal buffer memory 与反射缺失
- **WHEN** Metal Compute 使用合法 memory 枚举的 buffer，或 pipeline 未返回 buffer reflection
- **THEN** memory 枚举本身 SHALL NOT 排除 CPU_ONLY/CPU_TO_GPU/GPU_TO_CPU，仍须通过 usage/范围/对齐校验；整份反射缺失时带 buffer 的 Compute SHALL 返回 UNSUPPORTED，不得把未知元数据当作 binding 已优化移除；只有成功反射中的 inactive binding 可跳过类型对齐检查

#### Scenario: Custom 失败后安全复用
- **WHEN** Custom 创建 encoder 后返回错误，调用方收齐失败并 DiscardUnsubmitted
- **THEN** 后续 callback 不执行，统一完成命令收尾，同 slot 可再次正常编码/提交；Metal End 没有错误返回，不虚构 End 失败

#### Scenario: Custom 提交保活
- **WHEN** Custom 提交 Accepted 后 CPU 图和外部 callback 引用被释放
- **THEN** callback 及其拥有的 GPU 对象保留到完成或安全 teardown，随后允许释放

#### Scenario: 超出支持范围
- **WHEN** 图请求 async compute、跨队列同步、后端专属 custom 契约，或某后端缺少所需能力
- **THEN** 对应后端在 Compile 明确返回 Unsupported，不静默降级为空 pass 或忽略声明访问

### Requirement: Standalone DirectFrameContext isolation

`DirectFrameContext` compatibility hosting SHALL be implemented as a standalone lightweight class independent of `BackendFrameContext`, owning only its direct fence ring and draining its queue (`WaitIdle()`) on destruction across Vulkan, DX12, and Metal, without allocating explicit-RDG descriptor pools, frame compilers, or worker thread pools.

#### Scenario: Metal DirectFrameContext safe destruction
- **WHEN** a Metal `DirectFrameContext` with submitted direct work is destroyed
- **THEN** its destructor drains the queue before releasing fences or pools and never allocates unused RDG compiler or worker pools

### Requirement: Multi-render-target raster passes and per-attachment blending

`FrameRasterPass` SHALL support declaring 0 to `MAX_COLOR_ATTACHMENTS` (8) color attachments via `colors` (`RasterColorAttachment{image, load, store, clear, view, resolve}`) while preserving single-attachment `color` compatibility (declaring both `colors` and legacy `color` SHALL be rejected with `INVALID_ARGUMENT`). All color, resolve, and depth attachments in a pass SHALL match in resolved extent and sample count and SHALL NOT alias the same physical image subresource. `RasterDraw` SHALL support per-attachment `blendStates` (either empty to broadcast `blend`, or matching the pass's color attachment count; mismatched non-empty counts SHALL be rejected). Vulkan SHALL enable `independentBlend` (or reject differing per-RT blends with `UNSUPPORTED` when unavailable), DX12 SHALL enable `IndependentBlendEnable` and bind all RTVs/resolves, and Metal SHALL apply matching write masks (`R=0x1, G=0x2, B=0x4, A=0x8`) across all active color attachments. `FrameObjectCache` pipeline keys and Vulkan render-pass subpass-merge compatibility SHALL include the complete color attachment format and blend-state list.

#### Scenario: Multi-RT raster pass with independent per-target blending
- **WHEN** a `FrameRasterPass` binds two or more color attachments of different supported formats (such as `RGBA16_SFLOAT` + `R32_SFLOAT` + `RG16_SFLOAT` + `R8_UNORM`) and a `RasterDraw` specifies distinct `BlendState` entries per attachment
- **THEN** Vulkan RenderPass, Vulkan Dynamic Rendering, DX12, and Metal compile matching pipelines, execute per-attachment load/store/clear/blend semantics, and produce identical readback values with zero validation errors

#### Scenario: Invalid MRT declarations are rejected before backend allocation
- **WHEN** a `FrameRasterPass` declares more than `MAX_COLOR_ATTACHMENTS` targets, mixes both `colors` and legacy `color`, aliases two attachments to the same subresource, mismatches attachment extents or sample counts, or provides a non-empty `blendStates` vector whose length differs from the color count
- **THEN** `AnalyzeFrameGraph` rejects the graph explicitly with `INVALID_ARGUMENT` before allocating transient resources

#### Scenario: Multi-RT MSAA color resolve
- **WHEN** a multisampled MRT `FrameRasterPass` declares distinct single-sample `resolve` targets for multiple color attachments
- **THEN** each resolved target receives its corresponding attachment's resolved pixels on Vulkan Dynamic Rendering, Vulkan RenderPass, DX12, and Metal without overwriting other attachments or failing validation

### Requirement: Read-only depth attachment with simultaneous shader sampling

`RasterDepthAttachment` SHALL support `bool readOnly = false` and `ImageLayout` SHALL define an exclusive `END` sentinel. When `readOnly` is true, `AnalyzeFrameGraph` SHALL require `load == LoadOp::LOAD`, reject `depth.resolve` and any `draw.depth.write == true`, record the depth attachment as read-only (`FrameAccessMode::READ`) without invalidating prior content spans, and allow the same image to be bound simultaneously as a read-only `SAMPLED` texture within the pass. Vulkan SHALL transition read-only depth to `VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL` and match `VkDescriptorImageInfo.imageLayout` for any co-sampled depth binding; DX12 SHALL create the DSV with `D3D12_DSV_FLAG_READ_ONLY_DEPTH` and combine `D3D12_RESOURCE_STATE_DEPTH_READ` with shader-resource states when co-sampled; Metal SHALL preserve depth contents with `depthWriteEnabled = NO`.

#### Scenario: Simultaneous depth testing and depth sampling in one pass
- **WHEN** a `FrameRasterPass` binds a populated `D32` depth image with `depth.readOnly = true`, `depth.load = LoadOp::LOAD`, `draw.depth = {.test = true, .write = false}`, and also samples that same `D32` image in the fragment shader
- **THEN** analysis accepts the pass and Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12 execute both depth testing and shader sampling accurately with zero validation errors

#### Scenario: Writable depth operations rejected on read-only depth attachment
- **WHEN** a `FrameRasterPass` declares `depth.readOnly = true` together with `draw.depth.write = true`, `depth.load = LoadOp::CLEAR`, `depth.resolve`, or writable `STORAGE` access to the depth image
- **THEN** `AnalyzeFrameGraph` rejects the pass explicitly before native compilation

### Requirement: Typed ClearImagePass for color and depth subresources

`FrameGraphPass` and `FrameGraphDeclarations` SHALL provide a typed `ClearImagePass` clearing a validated `ImageSubresourceRange` of a `RENDER_TARGET` color image or `DEPTH_STENCIL` depth image without requiring a zero-draw `FrameRasterPass`. `AnalyzeFrameGraph` SHALL record `WRITE` over every subresource in `range` (defining their full content spans and participating in backward dead-pass culling). DX12 SHALL emit direct `ClearRenderTargetView`/`ClearDepthStencilView`, Vulkan SHALL clear via minimal render-pass/dynamic-rendering clear scopes preserving fast-clear metadata, and Metal SHALL emit a clear-only render pass descriptor.

#### Scenario: Color and depth subresource clears and culling
- **WHEN** a graph submits `ClearImagePass` for a specific color or depth mip/layer consumed by a downstream pass, alongside an unconsumed `ClearImagePass` with `sideEffect = false`
- **THEN** culling retains the consumed clear and discards the unconsumed clear, and Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12 produce the exact cleared values on the target subresource without modifying adjacent mips or layers

### Requirement: Expanded 1/2-component color formats and raised named graph budgets

FrameGraph 2D color format validation SHALL support `R8_UNORM`, `R16_SFLOAT`, `RG16_SFLOAT`, and `RG32_SFLOAT` in addition to existing color formats, matching sampled shader component counts via `GetImageFormatInfo(format).components` and checking 32-bit float filtering on `RG32_SFLOAT`. Graph resource capacity limits SHALL be centralized in `FrozenFrameGraph.h` as named constants (`MAX_GRAPH_BUFFERS = 1024`, `MAX_GRAPH_IMAGES = 512`, `MAX_GRAPH_PASSES = 2048`, `MAX_GRAPH_EXPORTS = 512`) and respected consistently by `FrameGraphBuilder`, `FrameGraphAnalysis`, and `ResourceUploader`.

#### Scenario: Component-aware sampling of R8, R16F, RG16F, and RG32F targets
- **WHEN** a graph renders to or samples `R8_UNORM`, `R16_SFLOAT`, `RG16_SFLOAT`, or `RG32_SFLOAT` attachments
- **THEN** analysis validates shader component width and filtering legality accurately and all supported backends produce matching output

### Requirement: Lifetime-safe Vulkan image view and framebuffer caching

`VulkanImage` SHALL own a mutex-guarded `VkImageView` cache keyed by view type, aspect mask, and subresource range (reusing `defaultView` when matching and destroying all cached views before `vkDestroyImage`). `VulkanDevice` SHALL own a bounded LRU `VulkanFramebufferCache` (capacity at least 1024) keyed by device epoch, canonical render-pass content hash, dimensions, and attachment `(imageId, viewKey)` tuples; each cached framebuffer entry SHALL retain its `VulkanCachedRenderPass`, and `~VulkanImage()` SHALL synchronously invalidate all framebuffers referencing `imageId` before destroying any image view or image.

#### Scenario: Repeated frames reuse cached Vulkan views and framebuffers without dangling handles
- **WHEN** multiple frames execute identical Vulkan RenderPass / Dynamic Rendering attachments followed by transient pool eviction, imported image destruction, and swapchain recreation
- **THEN** steady-state frames reuse cached `VkImageView` and `VkFramebuffer` handles without per-frame recreation, and image destruction invalidates referencing framebuffers cleanly with zero Vulkan validation errors

### Requirement: Dual-mode transient aliasing (`OBJECT` and `HEAP`) with offline Best-Fit Gap packing and placed resource caching

`Device` SHALL define `TransientAliasingMode { OBJECT, HEAP, END }` (on `DeviceInit` and `FrameTransientPoolLimits`) and optional transient memory-requirement and placement-heap hooks (`TransientHeapClass`, `TransientMemoryRequirements`, `TransientMemoryHeap`, `GetTransientBufferMemoryRequirements`, `GetTransientImageMemoryRequirements`, `CreateTransientHeap`, `CreateAliasingBuffer`, `CreateAliasingImage`). `FrameTransientPool` SHALL support runtime mode switching (`SetAliasingMode`) taking effect on the next acquisition while preserving active in-flight leases: in `OBJECT` mode, `FrameTransientPool` SHALL execute only same-descriptor object reuse (Layer 1) with standalone pooled resources and zero placement heaps; in `HEAP` mode (default, falling back to `OBJECT` when unsupported), `FrameTransientPool` SHALL layer deterministic offline **Size-Descending + Best-Fit Gap** 2D lifetime-offset strip packing (`TransientHeapPlanner`, Layer 2) across non-overlapping transient roots separated into disjoint heap classes (`BUFFER`, `TEXTURE_NON_RT`, `TEXTURE_RT_DS`, `TEXTURE_MSAA`). Each pooled `TransientHeapBlock` SHALL be pinned by `FrameResourceBindings::transientLease` for the entire GPU lifetime so concurrently in-flight frames never alias active memory, SHALL cache placed resources keyed by `(offset, descriptor)` to preserve resource identities (`VulkanImage::mId`, cached `VkImageView`, and `VulkanFramebufferCache` hits) across steady-state frames, and SHALL destroy all cached placed resources before freeing backing heap memory.

#### Scenario: Switching between `OBJECT` and `HEAP` aliasing modes cleanly changes physical memory behavior
- **WHEN** a frame graph creates non-overlapping transient render targets of differing formats and extents (such as `RGBA16_SFLOAT` + `RG16_SFLOAT` + `R8_UNORM` + `D32`) whose combined logical footprint exceeds the peak concurrent footprint, and executes in `OBJECT` mode versus `HEAP` mode
- **THEN** `OBJECT` mode allocates standalone resources with zero placement heaps (`transientHeapBlocks == 0`), `HEAP` mode packs them via Size-Descending Best-Fit Gap into shared `TransientHeapBlock` memory with physical heap bytes strictly below total logical bytes, reuses cached placed `VulkanImage`/`D3D12Image` handles across steady-state frames with zero per-frame image/view/framebuffer recreation, and both modes produce bit-exact readbacks across Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12

#### Scenario: In-flight frames isolate active transient heap blocks and clean up on eviction
- **WHEN** two or more frames are concurrently in-flight (`inflightNum >= 2`) or a `TransientHeapBlock` is evicted or destroyed at teardown
- **THEN** frame N+1 never borrows a `TransientHeapBlock` still leased by frame N, and eviction synchronously invalidates `VulkanFramebufferCache` and destroys all cached placed views/images/buffers before freeing the underlying `VmaAllocation` / `D3D12MA::Allocation` / `MTLHeap`

### Requirement: Backend aliasing synchronization barriers and initialization guarantees

Native backends SHALL emit explicit aliasing synchronization barriers whenever a pass activates a placed resource overlapping memory previously used by a different placed resource on the same heap. Vulkan SHALL allocate aliasable `VmaAllocation` blocks (`VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT`), set `VK_IMAGE_CREATE_ALIAS_BIT` on placed images, emit `VkMemoryBarrier2` dependencies covering prior owner stages/accesses (including read-only WAR hazards) before `UNDEFINED -> target` transitions across both Dynamic Rendering and RenderPass2 (including `RenderPassClearStep`), and destroy non-owning aliased `VkBuffer`s cleanly. DX12 SHALL respect `D3D12_RESOURCE_HEAP_TIER_1` vs `TIER_2` heap flags and 4 MiB MSAA placement alignment, emit `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` before transitions/initializations, track per-placed-resource `nativeStates`, and ensure uninitialized aliased RT/DS resources run `DiscardResource` or full clear/copy before any read, partial write, or UAV write. Metal SHALL use `MTLHeapTypePlacement` and synchronize cross-encoder aliasing via `MTLFence`.

#### Scenario: Cross-format aliasing including shader-read WAR and RT-to-UAV transitions passes GPU validation
- **WHEN** a frame graph writes and samples transient image A (`RGBA16_SFLOAT`), then aliases its heap memory to transient image B (`RG32_SFLOAT` or `D32` or `STORAGE` UAV image) in later passes under both `parallelNum = 1` and `parallelNum = 3`
- **THEN** Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12 emit valid aliasing barriers and RT/DS initializations, pass Vulkan Validation Layers and D3D12 Debug Layer with zero errors, and read back exact expected pixels

### Requirement: Improved parallel encode activation and cache lock hygiene

Vulkan's `PlanVulkanDrawChunks` SHALL support parallel secondary command-buffer distribution not only for single heavy raster passes (`>= 32` draws) but also for frames containing multiple moderate raster passes (`>= 16` draws each with combined draws `>= 64`), while keeping tiny frames on the inline coordinator fast path. DX12's `D3D12FrameCompiler` SHALL isolate `FrameCustomPass` steps into sequential coordinator boundary batches instead of forcing the entire frame to `coordinatorOnly`, allowing surrounding raster/compute/copy batches to encode in parallel across `encodeWorkers`. `FrameObjectCache` SHALL destroy evicted objects outside its internal mutex and track hit/miss/eviction/entry statistics.

#### Scenario: DX12 frame containing a FrameCustomPass still encodes heavy raster passes in parallel
- **WHEN** a DX12 frame with `parallelNum = 3` includes both a `FrameCustomPass` and a multi-draw raster pass exceeding the parallel threshold
- **THEN** the custom pass executes sequentially in exact dependency order on the coordinator while the raster work is split across parallel `encodeWorkers`, producing correct readbacks with zero D3D12 debug errors

#### Scenario: Multi-pass Vulkan frame activates parallel secondary recording
- **WHEN** a Vulkan frame with `parallelNum = 3` contains multiple moderate raster passes (e.g., 4 passes of 20 draws each)
- **THEN** `PlanVulkanDrawChunks` distributes secondary command buffer tasks across `encodeWorkers` and records `encodeTasks > 1` with zero validation errors on both Dynamic Rendering and RenderPass2

### Requirement: Complete GPU pass timestamp coverage, runtime toggle, and structured FrameGraph telemetry

`FrameComputePass`, `FrameCustomPass`, and `BufferImageCopyPass` SHALL support optional `const char *profileLabel` and emit GPU timestamp intervals alongside raster, copy, and clear passes when GPU profiling is active. `VulkanProfile::Read` SHALL batch timestamp readback into a single `vkGetQueryPoolResults` call per frame. `DeviceFrameContext` SHALL provide `SetGpuProfilingEnabled(bool)` to toggle GPU timestamp emission dynamically between frames without device recreation. Every `FrameCompletion` SHALL carry lightweight `FrameGraphTelemetry` reporting pass counts (total/live/culled/by-kind), draw/dispatch/barrier counts, encode parallelism (`encodeTasks`, `encodeBatches`, `encodeSerialFallback`), transient memory & aliasing metrics (`transientLogicalBytes`, `transientPhysicalBytes`, `transientHeapBlocks`, `transientObjectAliases`, `transientHeapAliases`, `transientEvictions`), upload sub-allocator metrics (`uploadPages`, `uploadCopyPasses`, `uploadBytes`), cache stats (`pso`, `renderPass`, `framebuffer` hits/misses/entries), and descriptor usage.

#### Scenario: Dynamic GPU profiling toggle and complete pass telemetry
- **WHEN** a `DeviceFrameContext` starts with GPU profiling disabled, renders a frame, enables GPU profiling via `SetGpuProfilingEnabled(true)`, and renders a frame containing labeled raster, compute, clear, and copy passes
- **THEN** the first frame delivers `FrameGraphTelemetry` with no GPU timestamp overhead, the second frame delivers GPU intervals covering all labeled passes with batched Vulkan query readback, and toggling back off stops timestamp emission cleanly on the next frame


### Requirement: Typed pixel-local Fetch/Append attachments and unified FrameSubpassChain

`FrozenFrameGraph` SHALL add `FrameImageBindingKind::INPUT_ATTACHMENT` and `FrameImageUseKind::INPUT_ATTACHMENT` (before `END`), `RasterInputAttachment{uint32_t slot; GraphImageHandle image; RasterAttachmentView view;}` via `FrameRasterPass::inputAttachments`, and optional explicit `RasterColorAttachment::slot` (`UINT32_MAX` = dense order; `0..MAX_COLOR_ATTACHMENTS-1` = explicit shader `SV_Target` / Metal `[[color(slot)]]`). Legacy `FrameRasterPass::colorLocalRead` SHALL be replaced by unified Fetch+Append semantics (`HasColorLocalRead(const FrameRasterPass &)` is true iff any `inputAttachment` aliases a writable color attachment of the same pass). `AnalyzeFrameGraph` SHALL validate unique color and input slots `< MAX_COLOR_ATTACHMENTS`, matching pass extent and sample count, single mip/layer attachment views, initialized prior contents, `ImageUsageFlagBit::INPUT_ATTACHMENT` on imported images, `LoadOp::LOAD` whenever a writable color attachment is also fetched (`Fetch + Append`), rejection of fetching a writable depth attachment, and exact correspondence between every draw's active `ShaderResourceType::INPUT_ATTACHMENT` reflection (`inputAttachmentIndex == slot`), `pass.inputAttachments`, and `draw.groups` `INPUT_ATTACHMENT` bindings.

`DeviceCapability` SHALL expose unified backend-agnostic tile-local capabilities (`supportsTileLocalRead`, `supportsDepthTileLocalRead`, `tileLocalReadRequiresAlignedSlots`) populated consistently by all backends (`VulkanRenderPass2`, `VulkanDynamicRendering`, `Metal`, `DX12`) and queryable via `FrameGraphServices::GetDeviceCapability()`. `PassResourceBindings::Fetch` SHALL bind pixel-local attachment reads dynamically as `INPUT_ATTACHMENT` or `SAMPLED_IMAGE` matching active shader reflection. `FrameSubpassChain` SHALL provide a unified builder (`Append` = write, `Fetch` = pixel-local read opening a new subpass boundary, `Fetch + Append` = in-place read-write) that emits slot-aligned tile subpasses when `supportsTileLocalRead` is true (keeping color on-tile and automatically lowering depth to `SAMPLED` when `supportsDepthTileLocalRead` is false, as on Apple Metal) and automatically lowers `Fetch` to split-pass `SAMPLED` and transient fullscreen `Fetch + Append` to zero-copy Ping-Pong redirection (`Resolve()`) on non-TBDR backends (DX12 / Intel Metal / Dynamic Rendering without local read).

#### Scenario: Cross-subpass GBuffer read and Fetch+Append via unified FrameSubpassChain
- **WHEN** a feature authors a chain `Append(albedo, normal).Depth(depth)` → `Fetch(albedo, normal, depth).Append(hdr)` → `Fetch(hdr).Append(hdr)` → `Fetch(hdr).Append(output)` with `PassResourceBindings::Fetch`
- **THEN** on Vulkan TBDR it emits slot-aligned subpasses with color+depth `inputAttachments` and `HasColorLocalRead` on the Fetch+Append subpass; on Apple Metal it keeps color `inputAttachments` aligned and lowers depth to `SAMPLED`; on non-TBDR (DX12 / Intel Metal) it lowers all `Fetch` reads to split-pass `SAMPLED` with dense output slots and lowers fullscreen transient `Fetch+Append` via automatic Ping-Pong redirection (`Resolve(hdr)`) with zero caller branching

#### Scenario: Mismatched input attachment slot or invalid Fetch+Append LoadOp is rejected
- **WHEN** a draw's shader reflects `inputAttachmentIndex = 1` without a matching slot `1` in `pass.inputAttachments`, binds a different image in `draw.groups`, uses duplicate color attachment slots, fetches a writable color attachment with `LoadOp::CLEAR` instead of `LoadOp::LOAD`, or fetches a writable depth attachment
- **THEN** `AnalyzeFrameGraph` rejects the graph with `INVALID_ARGUMENT` before allocating transient resources

### Requirement: Pre-acquire RenderPassPlanner with clustering, Attachment Union, tile budget splitting, dead-store elision, and auto-Memoryless

`Aurora.FrameBackend.Static` SHALL provide a pure, backend-parameterized `RenderPassPlanner` executed after `AnalyzeFrameGraph` and **before** `FrameTransientPool::Acquire()`:
1. **Dependency-respecting pass clustering**: Reorder independent live passes (strictly preserving all RAW/WAR/WAW resource dependencies and `sideEffect` ordering barriers) to place compatible producer→consumer raster passes contiguously.
2. **Attachment Union merging & tail resolve**: Merge contiguous compatible raster passes into a single `PlannedRenderPass` with a unified attachment list, per-subpass color/input/preserve attachment indices, and optional tail MSAA color/depth resolve on the final subpass, while enforcing `RenderPassMergePolicy` (including `maxTileColorBytesPerPixel` tile memory budget auto-splitting and backend-specific slot/depth constraints).
3. **Dead-store `StoreOp::DONT_CARE` elision**: Automatically lower `StoreOp` of any **transient** color/depth attachment that has no downstream reader and no graph export after the final subpass of its `PlannedRenderPass` to `StoreOp::DONT_CARE` (leaving imported images untouched and keeping read-only depth store elision rules intact).
4. **Automatic Memoryless derivation**: When `DeviceCapability::supportsMemoryless` is true, automatically classify any transient non-exported image whose entire live lifetime falls inside a single `PlannedRenderPass` with attachment/input-attachment-only uses, folded `LoadOp != LOAD`, and folded `StoreOp == DONT_CARE` as memoryless. `FrameTransientPool::Acquire()` SHALL accept a memoryless mask, allocate memoryless images with `ImageUsageFlagBit::TRANSIENT` outside `TransientHeapPlanner` (0 DRAM bytes charged to `physicalFrameBytes`), and isolate them from DRAM pool entries.

`FrameGraphTelemetry` SHALL report `mergedRenderPasses`, `mergedSubpasses`, `memorylessImages`, `memorylessSavedBytes`, and `elidedStoreOps`.

#### Scenario: Intervening independent compute pass is clustered out of a deferred tile chain
- **WHEN** a graph declares `[Pass 0: GBuffer, Pass 1: IndependentCompute, Pass 2: DeferredLighting reading GBuffer via inputAttachments]` with no data dependency between Pass 1 and Passes 0/2
- **THEN** `RenderPassPlanner` schedules Pass 1 outside `[Pass 0, Pass 2]`, merges Passes 0 and 2 into a single `PlannedRenderPass` of 2 subpasses, elides GBuffer `StoreOp` to `DONT_CARE`, and marks GBuffer images memoryless when `supportsMemoryless` is true (charging 0 physical DRAM bytes)

#### Scenario: Tile memory budget overflow splits merged render pass cleanly
- **WHEN** merging two raster passes would push the Attachment Union's color bytes-per-pixel × sampleCount above `policy.maxTileColorBytesPerPixel` (e.g., > 64 B/px on Apple4+ GPUs)
- **THEN** `RenderPassPlanner` splits them into separate `PlannedRenderPass` scopes (or rejects an unmergeable `inputAttachments` dependency cleanly with `UNSUPPORTED` when an in-tile read cannot fit)

### Requirement: Vulkan RenderPass2 Subpass and Dynamic Rendering Local Read execution

`VulkanDevice` SHALL detect `supportsMemoryless` from `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` and negotiate optional `VK_KHR_dynamic_rendering_local_read` (`HasDynamicRenderingLocalRead()`).
- **Vulkan RenderPass2**: `VulkanRenderPassCompiler` SHALL compile each `PlannedRenderPass` into one `VkRenderPass` with Attachment Union, per-subpass `pColorAttachments`, `pInputAttachments`, `pPreserveAttachments`, tail MSAA color/depth resolves, `VK_DEPENDENCY_BY_REGION_BIT` inter-subpass (and in-place self) dependencies, and tight attachment-stage external dependencies (replacing `ALL_COMMANDS_BIT`), supporting both inline and parallel secondary command buffer recording.
- **Vulkan Dynamic Rendering**: When `HasDynamicRenderingLocalRead()` is true, `VulkanDynamicRenderingCompiler` SHALL compile merged `PlannedRenderPass` groups (including `inputAttachments`, Fetch+Append RMW, and sparse color attachment slots) into a single `vkCmdBeginRendering` .. `vkCmdEndRendering` scope using `VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ`, inter-subpass `VK_DEPENDENCY_BY_REGION_BIT` `vkCmdPipelineBarrier2`, `vkCmdSetRenderingAttachmentLocationsKHR` / `vkCmdSetRenderingInputAttachmentIndicesKHR`, and matching pipeline/inheritance `pNext` structures. When unavailable, `inputAttachments` SHALL return `FrameErrorCode::UNSUPPORTED`.

#### Scenario: Multi-subpass deferred shading runs bit-exact on both Vulkan RenderPass2 and Dynamic Rendering Local Read
- **WHEN** a frame graph runs a 2-subpass deferred shading graph (Subpass 0 writes transient `Albedo` + `Normal` + `Depth`; Subpass 1 reads `Albedo` + `Normal` via Slang `SubpassInput` and writes `SceneColor`, plus a 3-subpass chain exercising `pPreserveAttachments`)
- **THEN** both Vulkan RenderPass2 and Vulkan Dynamic Rendering (with `VK_KHR_dynamic_rendering_local_read`) execute in a single native render pass/rendering scope, pass Vulkan Validation Layers with zero errors under serial and parallel recording, and read back exact expected pixels

### Requirement: Metal merged MTLRenderCommandEncoder and Apple GPU programmable blending

`MetalDevice` SHALL expose `supportsMemoryless = feature.framebufferFetch`, `supportsTileLocalRead = feature.framebufferFetch`, `supportsDepthTileLocalRead = false`, `tileLocalReadRequiresAlignedSlots = true`, and `maxTileColorBytesPerPixel` (`64` for `Apple4+`, `32` for `Apple1..3`, `0` for non-Apple GPUs). `MetalFrameCompiler` SHALL run `RenderPassPlanner` before `FrameTransientPool::Acquire()`, lower each `PlannedRenderPass` into a single `MTLRenderCommandEncoder` with Attachment Union (supporting sparse aligned color slots via `MTLPixelFormatInvalid` / nil texture) and folded `LoadOp`/`StoreOp` (auto-`DontCare` on dead transient stores and `MTLStorageModeMemoryless` on Apple GPUs), and configure per-subpass `MetalGraphicsPipeline` `writeMask = 0` on union color slots not written by that subpass. On Apple GPUs (`framebufferFetch == true`), `MetalFrameCompiler` SHALL execute `inputAttachments` (including Fetch+Append RMW) via Slang-lowered `[[color(N)]]` with zero texture slot bindings when attachment slots match union color slots; on non-Apple GPUs or incompatible slot layouts (or depth input attachments), `MetalFrameCompiler` SHALL explicitly return `FrameErrorCode::UNSUPPORTED`.

#### Scenario: Consecutive compatible Metal raster passes merge into one MTLRenderCommandEncoder
- **WHEN** two compatible Metal raster passes share union attachments with no intervening DRAM read (e.g., Pass 0 writes RT0+RT1, Pass 1 writes RT0 only while preserving RT1)
- **THEN** `MetalFrameCompiler` lowers them into one `MTLRenderCommandEncoder` (`mergedRenderPasses >= 1`, `mergedSubpasses >= 2`), sets `writeMask = 0` on RT1 during Pass 1, passes `MTL_DEBUG_LAYER=1` with zero errors, and reads back exact expected pixels on both targets

#### Scenario: Non-Apple Metal GPU explicitly rejects inputAttachments while preserving Apple GPU capability contract
- **WHEN** a graph declaring `inputAttachments` or `colorLocalRead` is compiled on a non-Apple Metal GPU (`feature.framebufferFetch == false`)
- **THEN** `MetalFrameCompiler` returns `FrameErrorCode::UNSUPPORTED` cleanly before encoding without producing Metal validation errors
