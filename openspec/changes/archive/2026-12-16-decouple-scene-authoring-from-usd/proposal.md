## Why

当前编辑态场景架构把 OpenUSD SDK（`pxr::UsdStage` + `.usda`）直接绑成了唯一的场景编辑内核与离线 Cook 源码，导致：

1. 在 `SKY_BUILD_USD=OFF`（全部 CI 默认配置与 `plugins.json` 默认状态）或 Linux 平台（OpenUSD SDK 明确不支持 Linux）下，`SandboxEditor` 彻底丧失新建与编辑场景的能力，离线 `AssetTool` 也无法 Cook 新场景；
2. `engine/content/editor`、`engine/sandbox/module`、`python/package_project.py` 多处硬编码 `.usda` / `"USD"`，破坏了 `engine` 与 `plugin` 的单向分层边界；
3. 当前实现仅用到了 OpenUSD LIVRPS 中的 Local Sublayers，既缺少 Prefab（References）复用，又在每次非 Transform 编辑时触发整棵 `World` 全量重编译重建，且因 `AllowsDirectWorldEditing() == false` 导致编辑器内 MCP 与 Navigation 等工具失效；
4. 缺少面向外部 DCC（Blender / Maya / Houdini / Unreal）的正式 USD 导出能力（含标准 `UsdGeomMesh` / `UsdShadeMaterial` / 灯光 / 相机与保层/扁平导出）。

因此需要将引擎编辑态与离线 Cook 彻底与 OpenUSD SDK 解耦：在 `engine/content` 中构建纯 C++20、借鉴 OpenUSD 思路的原生分层场景与 Prefab 底座（零 OpenUSD 依赖、全平台可用），同时将 `plugins/usd` 重构为纯粹可选的 OpenUSD 导出插件。

## What Changes

- **原生分层场景与 Prefab 底座（`engine/content/assets` — `Content.Assets.Static`）**：
  - 定义版本化可读 JSON 分层场景格式（`skySceneVersion: 1`），沿用 `.world` 扩展名并支持三类角色：Assembly Root（`<scene>.world`）、Sublayer（`layers/<stem>/*.layer.world`）与 Prefab（`*.prefab.world`）；自动识别并兼容历史扁平 `.world`。
  - 实现纯 C++20 LIVRPS 组合器 `SceneStage`：支持非落盘瞬态 **SessionLayer**（承载 Mute 与预览覆盖，不污染磁盘资产）、**L（Local Sublayers，含排序、Mute、移除、空 `over` 剪枝与原子保存）** 与 **R（ListOp References / Prefabs，含单次组合记忆化、严格 Anchor Layer 相对路径解析、嵌套 Prefab、环检测、多实例确定性路径派生 UUID、实例化后任意层级稀疏覆写与 `ClearOpinion`）**，并在 Schema 中预留 Payloads / VariantSets 扩展位。
  - 将原 `UsdReflectionBridge` 通用化并迁入 `Content.Assets.Static`（`SceneReflection`），支持标量、窄整型校验、白名单符号枚举、嵌套结构体、原生数组、复合结构体数组、相对资产引用（`{"$asset": "..."}`），由 `SceneWorldCompiler` 严格失败编译为运行态二进制 `WorldAssetData`。
  - 提供按 Prim / Property 粒度的 `SceneChangeList` 变更通知，以及跨 DLL 单例 `SceneInterchangeRegistry`（供可选导出插件注册 `ISceneExporter`，零引擎到插件依赖）。
- **零 USD 全平台离线 Cook（`engine/content/builder` & `python/package_project.py`）**：
  - 升级 `WorldBuilder` 实现 `IsPrimarySource`（过滤 sublayer 与 prefab）与 `CollectAdditionalInputFiles`（递归收集全部本地 sublayers 与引用到的 prefabs 参与 `CookCache` 指纹），同时支持分层 `.world` 与历史扁平 `.world` 离线 Cook。
  - 清理 `python/package_project.py` 中重复的 `.usda` 文本扫描逻辑，改为识别原生 `.world` 的 sublayer / prefab 角色。
- **编辑态彻底去 USD 耦合与增量同步（`engine/content/editor` & `engine/sandbox`）**：
  - 在 `Content.Editor.Documents` / `Content.Editor` 中新增原生 `LayeredSceneDocument` 并注册为 `.world` 默认场景后端；历史扁平 `.world` 打开为只读并支持一键升级为分层 `.world`。
  - 实现 `SceneChangeList` 驱动的增量 `World` 同步（Transform / DisplayName / 组件属性 / 单 Actor 增删不再全量重建 `World`）、按通道稀疏 Transform 编辑（不再把未修改的旋转/缩放钉死在强子层）、精确到属性粒度的 Undo/Redo（不再以整 Prim 子树 Spec 覆盖回滚），以及 Prefab 创建/实例化/覆盖管理与 Layer 排序/Mute/移除。
  - 清理 `NewWorldDialog`、`WorldDocument`、`SandboxSceneDocument`、`SandboxEditorActions`、`SandboxSceneActions`、`SandboxSceneTools`、`AssetCookService` 中的全部 `.usda` / `"USD"` 硬编码，统一为中立的 `Scene` / `Scene Layers` / `Prefabs` 交互。
  - 通过 `EditorHostServices` 打通 `McpEditorProvider` 等插件在分层场景下的安全编辑路由（经 `SceneDocument` 命令体系写入当前编辑层并支持 Undo/Redo），修复 `saveWorld` 遗漏脏 Root Layer 的问题。
- **OpenUSD 插件重构为纯粹导出插件（`plugins/usd`，可选 `SKY_BUILD_USD=ON`）**：
  - 移除 `UsdSceneDocument` 与 `UsdSceneBuilder`（不再直接打开 `.usda` 实时编辑、不再导入 USD、不再作为 `AssetBuilder` Cook 源）。
  - 瘦身并扩展 `SkyUsd.Core`（仅依赖 `Core` + `PRIVATE 3rdParty::usd`）为轻量 OpenUSD 导出 Writer，支持纯资产 Layer（无多余 `/World`）、标准 `UsdGeomMesh`（顶点/法线/UV/顶点色/多材质 `UsdGeomSubset`）、`UsdShadeMaterial`（`UsdPreviewSurface` + `UsdUVTexture`）、`UsdLuxDistantLight` / `UsdLuxSphereLight`（+ `UsdLuxShapingAPI`）、`UsdGeomCamera`、`UsdSkelRoot`/`Skeleton`/`SkelBindingAPI` 以及 `subLayers` / `SdfReference`。
  - 新增 `SkyUsd.Exporter`（替代原 `SkyUsd.Builder`，链接 `Content.Assets.Static` + `Aurora.Assets.Static` + `Framework` + `SkyUsd.Core`）：实现 `UsdSceneExporter`（支持 **保层导出** 1:1 保留 Sublayers/References/稀疏 `over` 与 **扁平导出**，默认输出纯净标准 DCC USD，`--include-custom-components` 按需附带 `sky:comp:*`），并注册至 `SceneInterchangeRegistry`（供 `AssetTool --export-scene` 与 `SceneDocument::ExportScene` 调用）。
  - 精简 `SkyUsd.Editor` 为纯导出动作注册扩展（标准 `EditorExtension`），通过 `EditorActionRegistry` 动态注入 `File -> Export -> Export Scene as USD (Layered/Flattened)`，直接导出活动内存态场景。

## Capabilities

### Modified Capabilities

- `assets`：用零 OpenUSD 依赖的原生分层 `.world`（SessionLayer + Assembly Root + Sublayers + ListOp Prefab References）替代 `.usda` 作为编辑态源码契约；新增跨 DLL `SceneInterchangeRegistry` 与可选 `SkyUsd.Exporter` 标准 USD 导出（含 Mesh/Material/Lights/Camera/Skel）契约。
- `asset-cook`：移除 `AssetTool` 对 OpenUSD 的离线 Cook 依赖；由 `Content.Builder` 的 `WorldBuilder` 在全平台统一 Cook 分层 `.world`（折叠 sublayers + referenced prefabs 指纹），并通过 `SceneInterchangeRegistry` 为 `AssetTool` 提供可选的 `--export-scene` CLI 入口。
- `editor-core`：去除 `EditorCore`/`SandboxModule`/`Content.Editor` 中对 `.usda` 与 USD 的硬编码；由 `LayeredSceneDocument` 提供原生多图层与 Prefab 编辑、增量 `World` 同步、按通道稀疏 Transform 与属性级 Undo、Layer 排序/Session Mute/移除、活动内存态 `ExportScene` 以及与 `EditorHostServices`/MCP 的编辑桥接；`SkyUsd.Editor` 仅注册导出菜单。
- `editor-assets`：更新 `AssetCookService` 场景 Cook 契约，以原生 `.world` 场景构建器取代 `.usda`/`.usd` 场景源码描述。
