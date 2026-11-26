## 1. 公共契约归属

- [x] 1.1 将 RegisterScenePass 声明和实现移至既有 Pipeline 场景 API，更新调用方显式 include，清除 RendererHost 的场景依赖。
- [x] 1.2 新增 Pipeline 场景材质语义契约，复用私有 shader 布局；SceneAssetSource 改为消费公开契约并移除 adaptor 的私有 shader include 路径。
- [x] 1.3 覆盖材质集合、静态/骨骼 palette reflection 接受范围和错误布局，保持原绑定与物理参数。

## 2. 宿主与模块边界

- [x] 2.1 移除 adaptor AuroraModule 的 IModule 继承，保留既有生命周期方法，runtime wrapper 独占模块入口与运行时类型注册。
- [x] 2.2 增加宿主类型/生命周期边界断言，保留 metadata 唯一 owner、失败清理和 Shutdown 顺序，不引入新生产 target。
- [x] 2.3 新增真实 CMake 配置和生产 include 回归，检查动态/静态、shipping/develop、依赖方向、私有路径与精确源码 owner。

## 3. 集中验证与交付记录

- [x] 3.1 实现完成后集中运行 Aurora 配置回归、CMakeSourceOwnership 和严格 OpenSpec 校验，记录结果。
- [x] 3.2 配置并构建真实受影响 core/pipeline/adaptor/runtime、宿主及测试目标，运行接口、Pipeline、Adaptor 和动态/静态模块回归。
- [x] 3.3 在 Windows Vulkan 与 DX12 集中运行既有物理光照和生产场景 GPU 回归，核对 shader/物理算法源文件保持不变；如有未完成项如实记录。
- [x] 3.4 记录最终文件范围、验证证据和边界限制，确认 Content/Animation、Audio 工作保留，Sample 和自动曝光未纳入；保持未提交、未归档。
