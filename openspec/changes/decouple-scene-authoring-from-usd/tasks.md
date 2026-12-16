# 引擎编辑态与 OpenUSD 解耦及 OpenUSD 导出插件实施清单

## Phase 1: 原生分层场景与 Prefab 底座（`engine/content/assets` — `Content.Assets.Static`）

- [x] 新增 `content/scene/SceneTypes.h`：定义 `Status`/`Error`（排他 `END`）、`SceneValue`、`PrimSpecifier`、`LayerRole`、`SceneReference`、稀疏 `SceneTransformOpinion`、`ScenePrimSpec`、`SceneLayerData`、`SceneChangeList`、`SceneReloadResult` 与 `DeriveDeterministicPrimUuid`
- [x] 实现 `content/scene/SceneLayer.{h,cpp}`：版本化 JSON（`skySceneVersion: 1`）序列化与有界反序列化、字典序确定性输出、原子落盘（`WriteFileExclusive` + `FlushFile` + `ReplaceFileAtomic`）、快速 4 KiB 头部角色检测（`DetectWorldFileKind` / `IsAuxiliarySceneLayerHeader`）
- [x] 实现 `content/scene/SceneStage.{h,cpp}`：LIVRPS（L: Sublayers + R: Prefab References，预留 Payloads/VariantSets）、Assembly Root + Base Sublayer 创建、Layer 排序/Mute/移除、嵌套 Prefab 展开与环检测、多实例无碰撞确定性 UUID、稀疏 Transform 通道写入/清除、属性级 Opinion 溯源与空 `over` 自动剪枝、精确增量 `SceneChangeList` 发射、`CreatePrefabFromPrim` / `AddReference` / `RemoveReference` 与 `CollectAuxiliaryFilePaths`
- [x] 实现 `content/scene/SceneReflection.{h,cpp}` 与 `content/scene/SceneWorldCompiler.{h,cpp}`：迁移并通用化反射编解码（标量/窄整型校验/白名单枚举/递归嵌套结构体/原生数组/固定数组/Optional/Map/Set/相对资产引用）、严格失败编译 `CompileSceneStageToWorld`、`ExportWorldAssetToSceneStage` 与旧扁平 `.world` 升级转换
- [x] 新增 `content/scene/SceneInterchange.{h,cpp}`：跨 DLL 单例 `SceneInterchangeRegistry`（`ISceneExporter` / `ISceneImporter` + `SceneExportMode` / `SceneExportOptions`）
- [x] 补齐 `Content.AssetsTest` 单元测试：Sublayer 叠加/排序/Mute/ClearOpinion、Prefab 单/多/嵌套实例覆写与环检测、稀疏 Transform 通道、反射全类型回环、严格失败诊断与增量 `SceneChangeList`

## Phase 2: 离线 Cook 与打包链路零 USD 化（`engine/content/builder` & `tools/asset_tool` & `python/`）

- [x] 升级 `WorldBuilder`：自动识别分层 `.world` 与历史扁平 `.world`，实现 `IsPrimarySource`（过滤 sublayer 与 prefab）和 `CollectAdditionalInputFiles`（递归返回全部 sublayers + prefabs 纳入 `CookCache` 指纹）
- [x] 扩展 `tools/asset_tool/main.cpp`：新增 `--export-scene` 与 `--import-scene` CLI 模式，经 `SceneInterchangeRegistry` 分发（零 `plugins/usd` 依赖）
- [x] 更新 `python/package_project.py`：以原生 `.world` 辅助层/Prefab 识别替换 `.usda` 头部扫描，移除 `.usda`/`.usd` 作为运行包 World 源
- [x] 补齐 `Content.BuilderTest` 与 Python 打包测试：验证子层/Prefab 改动触发增量重 Cook、非主源过滤与零 USD Cook

## Phase 3: 原生编辑器文档、增量同步、去 USD 耦合与 MCP 桥接（`engine/content/editor` & `engine/sandbox` & `plugins/mcp`）

- [x] 在 `Content.Editor.Documents` 实现 `LayeredSceneDocument`（并在 `ContentEditorModule` 注册 `.world`）：
  - 基于 `SceneChangeList` 的增量 `World` 同步（Transform / DisplayName / 组件属性 / 局部 Actor 增删不触发全量重建）
  - 按通道稀疏 Transform 编辑与精确到属性粒度的 Layer-bound Undo/Redo
  - Prefab 操作（`InstantiatePrefab`、`SaveSelectionAsPrefab`）与 Layer 操作（排序 / Mute / 移除 / 冲突感知外部热重载）
  - 历史扁平 `.world` 只读打开 + 一键升级至分层 `.world`
- [x] 扩展 `SceneDocument` 与 `EditorHostServices`：补齐 Layer 排序/Mute/移除、Prefab 接口以及场景命令编辑桥接，修复 `saveWorld` 统一调用 `Save()`
- [x] 全面清理 `engine/content/editor` 与 `engine/sandbox` 中的 `.usda` / `"USD"` 硬编码：`NewWorldDialog`、`WorldDocument`、`SandboxSceneDocument`、`SandboxEditorActions`、`SandboxSceneActions`、`SandboxSceneTools`、`AssetCookService` 全部回归中立的 `Scene` / `Scene Layers` / `Prefabs`
- [x] 更新 `plugins/mcp/editor/src/McpEditorProvider.cpp`：当打开 `LayeredSceneDocument` 时经 `EditorHostServices` 场景命令桥接执行 `actor_create` / `actor_delete` / `component_set_property` 等写操作，写入当前编辑层并支持 Undo/Redo
- [x] 更新并新增 `Content.EditorTest`、`EditorCoreTest`、`EditorShellTest`、`SandboxProjectTest`、`McpEditorTest` 用例（确保 `SKY_BUILD_USD=OFF` 下场景创建/编辑/Prefab/Undo/PIE/MCP 全绿）

## Phase 4: OpenUSD 插件重构为纯粹 Interchange（`plugins/usd` — `SKY_BUILD_USD=ON`）

- [x] 扩展 `SkyUsd.Core`（`PUBLIC Core`, `PRIVATE 3rdParty::usd`）：支持 `UsdGeomMesh`（顶点/法线/UV/顶点色/bounds/`UsdGeomSubset`）、`UsdShadeMaterial`（`UsdPreviewSurface` + `UsdUVTexture` + `UsdShadeMaterialBindingAPI`）、`UsdLuxSphereLight` + `UsdLuxShapingAPI`、`UsdSkelRoot`/`Skeleton`/`SkelBindingAPI`、`SdfReference` 与无冲突子 Prim 导出
- [x] 重构 `plugins/usd/builder` → `plugins/usd/interchange`（Target：`SkyUsd.Interchange.Static` / `SkyUsd.Interchange`，链接 `Content.Assets.Static` + `Aurora.Assets.Static` + `Animation.Assets.Static` + `Framework` + `SkyUsd.Core`）：
  - 移除 `UsdSceneBuilder`
  - 实现 `UsdSceneExporter`（`LAYERED` 保层导出 + `FLATTENED` 扁平导出）、`UsdSchemaExporterRegistry`（Xform / Camera / DistantLight / SphereLight / SpotLight / StaticMesh / SkeletalMesh / Material / Generic `sky:comp:*`）
  - 实现 `UsdSceneImporter`（外部 `.usda`/`.usd` 导入为原生分层 `.world` + Prefabs）
  - 注册至 `SceneInterchangeRegistry`
- [x] 精简 `SkyUsd.Editor`：移除 `UsdSceneDocument`，改为仅向 `EditorActionRegistry` 注册 `File -> Export -> Export Scene as USD (Layered/Flattened)` 与 `File -> Import -> Import USD Scene...`
- [x] 更新 `plugins/usd/CMakeLists.txt`、`plugins/usd/plugin.json`、`configs/modules_editor.json`、`configs/modules_asset_tool.json`、`python/tests/test_module_configuration.py` 与 `docs/usd-scene-authoring.md`

## Phase 5: 构建与验证

- [x] Linux（`SKY_BUILD_USD=OFF`）全量构建与单测：`CMakeSourceOwnership`（`test_cmake_source_ownership.py`）、`test_module_configuration.py`、`test_native_package_artifacts.py`、`test_usd_third_party.py`、`Content.AssetsTest`、`Content.BuilderTest`、`Content.EditorTest`、`EditorCoreTest`、`EditorShellTest`、`SandboxProjectTest`、`McpEditorTest` 与真实 `AssetTool --cook-all` / `--export-scene` 端到端验证
- [ ] Windows / macOS（`SKY_BUILD_USD=ON`）实测验证：`SkyUsd.CoreTest`、`SkyUsd.InterchangeTest`、`SkyUsd.EditorTest`、真实 `AssetTool --export-scene --format usd` 保层/扁平导出（含 Mesh/Material/Lights/Camera/Prefab）及 DCC 兼容性检查
