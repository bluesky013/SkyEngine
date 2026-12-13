## Context

Aurora 是 foundation，已有 `Aurora.Renderer.Interface`、`Aurora.Core.Static`、`Aurora.Pipeline.Static`、`Aurora.Adaptor.Static` 和 `Aurora.Render`。本轮按 2026-11-26 用户授权收敛既有边界，保留目录和装载标识，不再拆生产 target。

当前具体泄漏有三处：通用 RendererHost 头声明了场景 pass 注册及质量类型；SceneAssetSource 通过 adaptor 的私有 include 路径直接消费 Pipeline shader 布局；adaptor 的 AuroraModule 和 runtime wrapper 都具有 IModule 身份。已完成的 `refactor-aurora-asset-editor-boundaries` 继续拥有资产/metadata 分离；当前 Animation 与 Audio 的未提交变更保留独立 change。

## Goals / Non-Goals

**Goals:**

- core 继续拥有 renderer 实现和通用接口，pipeline 拥有场景渲染组合与布局契约，adaptor 只负责 Framework/World/资产输入和 renderer 服务编排，runtime 只负责模块入口与注册 owner。
- 公共 API 表达消费方需要的语义，不传播 shader 私有结构或改变绑定布局。
- 用真实 CMake 配置、源码 owner 检查和集中运行验证防止边界回流，同时保持物理光照结果。

**Non-Goals:**

- 不新增生产 target，不搬迁既有目录，不调整 RHI 后端、FrameGraph、shader、曝光或光照算法。
- 不挪动 UI feature、Sky/Weather 集成，不重做已完成 metadata 分离，不处理 Sample 与自动曝光。
- 不修改当前 Content/Animation、Audio changes 的实现与验收归属，不提交或归档。

## Decisions

### 1. 场景注册由现有 Pipeline API 提供

将 `RegisterScenePass` 的声明移至 `aurora/pipeline/SceneRenderFeature.h`，实现归入现有 Pipeline 源码。函数签名、默认质量、错误返回和 feature 注册规则保持不变；调用方按使用能力显式包含场景 API。RendererHost 不再声明场景类型或持有 shader source/product 依赖，只处理 renderer 的 Init/Get/Shutdown。

在 RendererHost 保留兼容转发声明会继续传播场景依赖，不能达到本次边界目标，因此同步迁移仓库中的使用方。无需新建场景注册 target。

### 2. 由 Pipeline 封装 shader 布局适配

增加小型公共契约 `SceneMaterialContract.h`：`GetSceneMaterialResourceSet` 返回场景材质资源集合，`MatchesSceneSkinningPalette` 校验 reflection 是否满足静态或骨骼场景的 palette 约束。实现留在 Pipeline，直接读取现有私有 `MaterialBlock.h`、`SkinningBatch.h` 定义。

SceneAssetSource 使用该语义契约处理 reflection、材质 fingerprint 和资源准备，移除私有头及 `pipeline/shaders` include 路径。shader 头不复制、不提升为公开接口；保留相同 set/binding、descriptor/buffer 类型、元素 stride、只读访问、单资源非数组条件和错误处理行为。

### 3. runtime wrapper 独占模块身份

保留 adaptor 的 `AuroraModule` 类型和路径，移除其 `IModule` 继承和 override。该对象仍负责 Framework 服务初始化、启动、Tick 和有序关闭，由 runtime wrapper 持有。`Aurora.Render` 的 wrapper 是唯一模块入口，继续处理运行时类型 RegisterMeta 和模块生命周期转发。

`Aurora.Metadata` 仍只链接资产实现与 Framework，不装载 renderer 服务；持久 metadata 与 runtime 组件注册仍分别归既有 owner。此处不通过更名或目录迁移扩大 diff，也不新增反射幂等守卫。

### 4. 用真实构建图约束职责

新增 Python fixture，复制实际 Aurora 源码/CMake，使用轻量依赖 target 配置 core/pipeline/adaptor/runtime。动态 shipping、动态 develop/test、静态 shipping 和静态 develop/test 分别检查：

- interface 只暴露 Core/RHI 接口；core 无 Framework、adaptor、pipeline、runtime 或业务 plugin 反向依赖。
- pipeline 无 Framework/adaptor/runtime 依赖，shader/src 目录不经公共 include 传播。
- adaptor 不链接 runtime，不再获得 Pipeline 私有 shader include；metadata 不链接 adaptor/pipeline/render runtime。
- 动态/静态模块标识保持原样；真实生产源码只有一个 owner，静态模块入口测试只保留已有的精确 compile-variant 声明。
- 生产 include 符合上述边界，RendererHost 不再暴露场景契约。

fixture 不替代真实库/模块构建。实现完成后一次性运行相应 C++ 生命周期、场景契约和 module 测试，并在 Vulkan、DX12 上复用已有生产场景/物理光照测试。

## Risks / Trade-offs

- [C++ 使用方依赖旧的间接 include] → 同步全部调用点，构建实际 Pipeline/Adaptor/Render 及宿主；不保留隐藏的场景依赖。
- [私有布局封装改变静态/骨骼材质接受范围] → 直接复用原 shader 常量和判定，覆盖无 palette、正确 palette、错误类型/集合/绑定/stride/访问及数组条件的契约测试。
- [移除 adaptor 模块继承影响生命周期] → 保留相同生命周期方法及 wrapper 顺序，通过 compile-time 类型断言、模块重启/失败清理测试验证。
- [仅 shader hash 相同不足以证明画面等价] → 同时检查 shader/物理参数源码未变，并集中运行 GPU 生产场景与物理光照测试；不宣称未运行的平台已验收。
- [CMake fixture 只能验证配置] → 另行构建真实受影响目标并运行源码归属检查，不以 fixture 通过代替链接和运行验收。

## Migration Plan

1. 在现有 Pipeline 目标中提供两个公共契约并迁移使用方。
2. 收敛 RendererHost 与 AuroraModule，移除 adaptor 私有 shader include 路径。
3. 增加边界回归并集中构建、测试；记录实际执行项和未完成项后再勾选任务。
4. 无持久资产格式或项目配置迁移；需要回退时只回退本 change 的 API/include/继承调整，保留其他 changes 的工作。

## Open Questions

无待用户决策的范围问题。跨平台验证只报告实际已执行后端，Windows 之外不扩充本次验收范围。
