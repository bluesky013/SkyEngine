## ADDED Requirements

### Requirement: 通用 renderer 宿主与 runtime 模块身份分离

Aurora 的通用 `RendererHost` SHALL 只管理 renderer 实例的创建、访问与释放，不声明场景 pass 注册、场景质量或 shader 资源策略。Framework/World 服务编排对象 SHALL 归 `Aurora.Adaptor.Static`，不得继承 `IModule`；现有 `Aurora.Render` runtime wrapper SHALL 独占该服务的模块身份和运行时类型注册入口，保留既有 Init/Start/Tick/Shutdown 行为及失败清理顺序。

#### Scenario: 通用宿主不引入场景配置
- **WHEN** 宿主只包含 RendererHost 并使用 renderer 生命周期接口
- **THEN** 不需要包含 Pipeline 场景类型或 shader source/product API；场景注册使用方显式包含 Pipeline 场景接口

#### Scenario: 服务对象由唯一模块 wrapper 管理
- **WHEN** Aurora.Render 初始化、失败重试或关闭
- **THEN** runtime wrapper 通过同一 adaptor 服务对象完成生命周期，adaptor 对象不是 IModule，已有服务注册及资源释放规则保持不变

#### Scenario: metadata 不启动 renderer 服务
- **WHEN** 离线工具只装载 Aurora.Metadata
- **THEN** 其依赖只覆盖既有资产实现和 Framework，不引入 Aurora.Adaptor.Static、Aurora.Pipeline.Static 或 Aurora.Render，持久 metadata owner 保持唯一

### Requirement: Aurora 分层由真实构建图和源码归属验证

Aurora SHALL 通过配置实际 CMake 文件的回归验证现有 target 和 include 边界。`Aurora.Renderer.Interface` SHALL 不链接实现 target；core SHALL 不依赖 Framework、pipeline、adaptor、runtime 或业务 plugin；pipeline SHALL 不依赖 Framework、adaptor 或 runtime；adaptor SHALL 不依赖 runtime。私有 shader/include 布局 SHALL 不被上层通过构建路径绕过。生产源码 SHALL 保持唯一编译 owner，仅允许显式声明的测试编译契约变体。

#### Scenario: 动态和静态模块配置保持相同职责
- **WHEN** 配置 shipping 与 develop/test 的动态或静态模块
- **THEN** core/pipeline/adaptor/metadata/render 的依赖和模块标识满足相同边界，接口 target 不反向引入实现

#### Scenario: 私有布局不经 adaptor include 路径泄漏
- **WHEN** 配置 Aurora.Adaptor.Static 并检查生产 include
- **THEN** 该 target 不获得 Pipeline 的 shaders 私有路径，源码不直接包含该目录中的私有头

#### Scenario: 模块入口生产 owner 唯一
- **WHEN** CMake 完成源码归属核验
- **THEN** renderer 实现归 core、场景实现归 pipeline、Framework 适配归 adaptor、模块入口归 runtime；已有 tagged static 入口测试仅使用精确声明的编译变体
