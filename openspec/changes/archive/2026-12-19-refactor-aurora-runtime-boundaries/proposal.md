## Why

Aurora 已有 core、pipeline、adaptor 和 runtime 分层，但场景 pass 注册仍暴露在通用 RendererHost 中，资产适配直接读取 Pipeline 的私有 shader 布局，adaptor 的服务对象也重复承担模块接口。这些边界泄漏会让后续渲染重构牵动 Framework 宿主与资产适配，需要在保持现有物理光照和运行行为的前提下收敛。

## What Changes

- 将场景 pass 注册归入现有 Pipeline 公共场景 API，RendererHost 只负责 renderer 实例的创建与释放。
- 由 Pipeline 暴露材质资源集合及骨骼 palette reflection 校验契约；SceneAssetSource 不再 include Pipeline 私有 shader 头，也不获得该私有 include 路径。
- adaptor 的 AuroraModule 保留 Framework/World 服务编排，移除重复的 IModule 身份；Aurora.Render 的 runtime wrapper 继续独占模块生命周期入口与运行时类型注册。
- 增加配置真实 CMake 文件的 target、include 与源码 owner 回归，覆盖动态及静态模块；集中验证生命周期、场景生产链和 Vulkan/DX12 物理光照。
- 保持既有路径、target 名称、metadata owner 与装载顺序，不新增生产 target，不搬迁 UI 或 Sky 集成，不改变 shader、光照算法、FrameGraph、RHI、Sample 或自动曝光。

## Capabilities

### New Capabilities

无。

### Modified Capabilities

- `aurora-renderer`：明确通用宿主、Framework 服务对象与唯一 runtime 模块 wrapper 的职责；以真实 target/include/source-owner 验证层级边界。
- `aurora-pipeline`：明确场景 pass 注册和 shader 材质/骨骼布局适配契约由 Pipeline 提供，私有布局不跨层公开。

## Impact

- `engine/aurora/{core,pipeline,adaptor,runtime}` 的少量 API 归属、include、模块继承与调用点；现有 target 和 runtime 模块标识保持兼容。
- `RegisterScenePass` 的 C++ 使用方改为包含 Pipeline 场景 API；函数签名、场景参数、资源绑定与实际渲染行为不变。
- `python/tests/test_aurora_configuration.py` 与受影响的 Aurora C++ 测试。
- 本 change 仅承接上述边界收敛；`refactor-aurora-asset-editor-boundaries` 已完成的 metadata/资产分离，以及当前 Content/Animation、Audio changes 均保留各自实现和验收归属，不重复计入本次工作。提交、主 spec 同步和 archive 均等待后续用户指令。
