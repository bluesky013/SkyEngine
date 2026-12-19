# OpenSpec 入口

当前规范按 **20 个引擎/插件子系统领域** 1:1 维护：`specs/` 保存已接受的主契约，`changes/` 保存进行中或已排期的活跃变更，`changes/archive/` 保留近月（`2026-12-*`）归档记录（更早历史可从 Git 检索），`backlog/` 存放尚未展开的草案。领域用于文档归属；core、assets、adaptor、builder、editor 的代码边界由各主规范与仓库 `AGENTS.md` 共同约束。

2026-12-19 精简基线（基于 PR #111）：参照 `animation` / `particle` 主规范范式，将 35 个历史分散领域（21,224 行 / 1,458 条碎片需求）合并压缩为 **20 个子系统主规范（1,187 行 / 102 条核心契约）**；归档 35 个已交付/被替代的活跃变更（52 → **18 个活跃变更**），移除 3 份已落地草案（4 → **1 份 backlog 草案**），并清理 `2026-12` 之前的历史归档目录。旧 capability / 旧领域名映射保留在 [capability-map.json](capability-map.json)。

## 当前活跃变更（18）

| 方向 | 活跃变更 | 说明 |
| --- | --- | --- |
| 渲染与 Shader | [aurora-renderer-platform-parity](changes/aurora-renderer-platform-parity/tasks.md)、[refactor-aurora-target-shader-artifacts](changes/refactor-aurora-target-shader-artifacts/tasks.md)、[refactor-aurora-slang-usage](changes/refactor-aurora-slang-usage/tasks.md)、[aurora-renderer-extensions](changes/aurora-renderer-extensions/proposal.md)、[aurora-metal-bindless-descriptor-heap](changes/aurora-metal-bindless-descriptor-heap/proposal.md) | 跨平台 GPU/材质验收矩阵、Slang 编译会话与产物 ABI 收口、扩展与 Metal tier2 bindless 债务记录 |
| 平台与脚本 | [linux-platform-support](changes/linux-platform-support/tasks.md)、[add-harmonyos-platform](changes/add-harmonyos-platform/tasks.md)、[add-android-python-runtime](changes/add-android-python-runtime/tasks.md)、[add-python-ssl](changes/add-python-ssl/tasks.md)、[add-csharp-script-backend](changes/add-csharp-script-backend/tasks.md) | Linux / HarmonyOS 平台交付、Android CPython 与 OpenSSL/TLS 设备验收、C# 脚本后端（Phase 2） |
| 核心与场景 | [add-common-async-io](changes/add-common-async-io/tasks.md)、[lazy-transform-update](changes/lazy-transform-update/tasks.md) | 通用异步字节 IO 服务、Transform 延迟更新 |
| 物理与导航 | [add-physics-collider-authoring](changes/add-physics-collider-authoring/tasks.md)、[navigation-terrain-build-tests](changes/navigation-terrain-build-tests/tasks.md) | 物理碰撞体 authoring 工具、地形+碰撞→Recast 构建测试矩阵 |
| 地形与植被 | [terrain-aurora-render](changes/terrain-aurora-render/tasks.md)、[terrain-editor-tools](changes/terrain-editor-tools/tasks.md)、[vegetation-aurora-render](changes/vegetation-aurora-render/tasks.md)、[vegetation-editor-tools](changes/vegetation-editor-tools/tasks.md) | 地形/植被的 Aurora 渲染接入与编辑器笔刷工具 |

未展开草案保留在 [backlog/README.md](backlog/README.md)（当前仅 `audio-animation-bridge`，前置条件已满足，待排期）。

## 20 个子系统主规范

| 领域 | 覆盖范围与原合并领域 | 行数 | 需求数 |
| --- | --- | ---: | ---: |
| [core](specs/core/spec.md) | Core 基础库、ECS/Graph/Curve、Async、Reflection、Engine Budget、Console（合并 `core`/`async`/`reflection`/`console`/`engine-budget`） | 70 | 7 |
| [world](specs/world/spec.md) | World/Actor/Component、SubSystemRegistry、PVS 可见性与 Content 加载接缝（合并 `world`/`visibility`） | 52 | 5 |
| [assets](specs/assets/spec.md) | 资产标识/挂载、Content（World/Curve）、SPRD v2 / SPDI v1 / CookCache / AssetTool（合并 `assets`/`asset-cook`/`curve`） | 52 | 5 |
| [build](specs/build/spec.md) | CMake 单一编译归属、模块进程常驻（无 code lease）、测试分层与多端打包（合并 `build`/`modules`/`project-packaging`） | 61 | 6 |
| [platform](specs/platform/spec.md) | 桌面/移动窗口、输入/Hover Tooltip 钩子、原生文件/进程与 Apple/Android 平台服务 | 61 | 6 |
| [aurora-rhi](specs/aurora-rhi/spec.md) | Vulkan/DX12/Metal RHI、FrameGraph（TBDR/Aliasing/GPU-Driven）、Slang Technique 与双轨 Shader 缓存（合并 `aurora-rhi`/`aurora-framegraph`/`aurora-shaders`） | 91 | 6 |
| [aurora-renderer](specs/aurora-renderer/spec.md) | RenderSceneBridge/Render ECS、骨骼渲染解耦、Render Stages、光照/GI/TSAA/天气渲染与网格材质资源（合并 `aurora-renderer`/`aurora-pipeline`/`aurora-resources`） | 80 | 5 |
| [editor](specs/editor/spec.md) | LayeredSceneDocument、CommandService、EditorHostServices/PIE、ActionRegistry/UiSkin、ReflectedFormView、资产与视口（合并 5 个 `editor-*`） | 91 | 6 |
| [ui](specs/ui/spec.md) | `UIElement` 布局/输入/文本/滚动、`UIDocument`、`TooltipHost` 与 CPU `UISharedTextureRegistry` | 77 | 5 |
| [mcp](specs/mcp/spec.md) | 引擎 MCP 契约与注册表、原生 C++ `SkyMcpBridge`、场景/程序化模型/材质/动画/粒子 MCP 工具（合并 `mcp`/`animation-mcp`/`particle-mcp`） | 69 | 5 |
| [animation](specs/animation/spec.md) | Core 动画/Graph v3/IK、离线 Authoring、`.skeleton`/`.anim`/`.graph`/`.skinrig`、三阶段并行求值、Socket 与 Follower 姿态共享 | 42 | 4 |
| [particle](specs/particle/spec.md) | 5 阶段多发射器粒子模型、纯反射资产/编辑器、变长 GPU 编译、子发射器 DAG、Aurora RDG Compute 与显式 CPU 回退 | 34 | 3 |
| [audio](specs/audio/spec.md) | `engine/audio/{core,assets,adaptor}` 核心/资产/World 会话与 `plugins/audio` miniaudio 后端及 Builder | 43 | 4 |
| [weather](specs/weather/spec.md) | 天气状态/预设/曲线求值、环境快照绑定、大气/云/雾/动态 IBL 渲染对接（独立于 Particle） | 52 | 5 |
| [network](specs/network/spec.md) | `engine/network/{core,adaptor}` 传输/复制/预测/滞后补偿、`plugins/network`（ENet/Asio）与 `tools/dedicated_server` | 61 | 6 |
| [script](specs/script/spec.md) | 统一脚本抽象与生命周期管理、`plugins/python` 嵌入式 CPython 运行时与绑定（合并 `script`/`python`） | 52 | 5 |
| [physics](specs/physics/spec.md) | `engine/physics` 抽象契约、`plugins/jolt` 刚体/角色/查询与 `plugins/softbody` 软体模拟 | 61 | 6 |
| [navigation](specs/navigation/spec.md) | `engine/navigation` 几何提供者与导航查询、`plugins/recast` 分块 NavMesh 构建与 Crowd 寻路 | 52 | 5 |
| [terrain](specs/terrain/spec.md) | `engine/terrain` 高度场接口、`plugins/terrain` 分块地形数据/流式加载与物理/导航/植被桥接 | 43 | 4 |
| [vegetation](specs/vegetation/spec.md) | `engine/vegetation` 地表与散布契约、`plugins/vegetation` 分块实例化、LOD 裁剪与地形地表绑定 | 43 | 4 |

## 维护规则

1. **严格复用 20 个标准领域**：新变更的 proposal 与 `specs/<domain>/spec.md` 必须使用上述 canonical domain ID，不得重新拆分出细粒度叶子 spec 目录。
2. **保持精简与高密度**：主 spec 参照 `animation` / `particle` 范式，仅描述有效架构不变量、模块归属、公共接口契约与可验证场景，不堆积实现流水账或已退役契约。
3. **验证命令**：修改规范或活跃变更后必须通过严格校验：

```sh
openspec list
openspec validate --all --strict
```
