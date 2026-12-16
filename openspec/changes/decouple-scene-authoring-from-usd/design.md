# 引擎编辑态与 OpenUSD 解耦：原生 OpenUSD-Inspired 分层场景/Prefab 底座与 OpenUSD 导出插件设计

## 1. 核心架构与数据边界

将「编辑态场景表达」与「OpenUSD 文件交换」彻底拆分为两个独立层：

| 层级 | 载体与实现 | OpenUSD 依赖 | 平台覆盖 |
| --- | --- | --- | --- |
| **编辑态源数据** | 原生 JSON 分层场景：`*.world`（Assembly Root）+ `layers/<stem>/*.layer.world`（Sublayers）+ `*.prefab.world`（Prefabs） | **零依赖** | Win / macOS / Linux 全平台 |
| **编辑态内核与组合** | `engine/content/assets`（`Content.Assets.Static`）：`SceneLayer` / `SceneStage`（LIVRPS: L+R）/ `SceneReflection` / `SceneWorldCompiler` | **零依赖** | 全平台 |
| **编辑器文档与协作** | `engine/content/editor`（`LayeredSceneDocument`）+ `engine/sandbox`（中立 `Scene Layers` / `Prefabs` Chrome） | **零依赖** | 全平台 |
| **离线 Cook** | `engine/content/builder`（`WorldBuilder`）→ 二进制 `WorldAssetData`（`CookCache` 折叠所有 Sublayer + Prefab 哈希） | **零依赖** | 全平台（含 Linux CI） |
| **游戏运行态** | `Content.World` + `AssetManager`（`ProductsOnly`）仅加载二进制 `WorldAssetData` | **零依赖** | 全平台 + 移动端 |
| **OpenUSD 交换插件** | `plugins/usd`（`SkyUsd.Core` / `SkyUsd.Metadata` / `SkyUsd.Interchange` / `SkyUsd.Editor`）：直接导出标准 `.usda`/`.usd`（保层/扁平 + Mesh/Material/Lights/Camera/Skel）与可选外部 USD 导入 | 仅本插件 `PRIVATE 3rdParty::usd` | 可选 `SKY_BUILD_USD=ON` |

## 2. 模块归属、Target 与装载入口变更

严格遵守 `AGENTS.md` 分层与单一源码编译 owner 约束：

| Target | 类型 | 依赖边界 | 职责变化 | 宿主配置 |
| --- | --- | --- | --- | --- |
| `Content.Assets.Static` | `STATIC` | `Framework`, `Core`（零 `EditorCore`、零 `Aurora`、零 USD） | 新增 `content/scene/*`：`SceneTypes`、`SceneLayer`、`SceneStage`（Sublayers + Prefab References + `SceneChangeList`）、`SceneReflection`、`SceneWorldCompiler`、`SceneInterchangeRegistry`（`Singleton<T>`） | 全部宿主（经 `Content.Metadata` / `Builder` / `Editor`） |
| `Content.Builder.Static` / `Content.Builder.Module` | `STATIC` + `MODULE` | `Content.Assets.Static`, `Framework` | 升级 `WorldBuilder` 支持分层 `.world` + 历史扁平 `.world`，实现 `IsPrimarySource`（过滤 sublayer/prefab）与 `CollectAdditionalInputFiles`（递归返回 sublayers + prefabs） | `SandboxEditor`、`AssetTool`（常驻启用） |
| `Content.Editor.Documents` / `Content.Editor.Static` / `Content.Editor` | `STATIC` + `MODULE` | `Content.Assets.Static`, `EditorCore` (+ `EditorUi`/`EditorWidgets`) | 新增 `LayeredSceneDocument` 并在 `ContentEditorModule::Init` 注册 `.world` 至 `SceneDocumentBackendRegistry`；`NewWorldDialog` 回归中立 `"New Scene"` + `.world`；`WorldDocument` 保持旧 `.world` 只读/测试兼容 | `SandboxEditor` |
| `SkyUsd.Core` | `SHARED` | `PUBLIC Core`, `PRIVATE 3rdParty::usd` | 保持唯一 OpenUSD SDK owner；升级底层读写封装支持 `UsdGeomMesh`/`UsdGeomSubset`/`UsdShadeMaterial`(`UsdPreviewSurface`/`UsdUVTexture`)/`UsdLuxSphereLight`+`ShapingAPI`/`UsdSkel`/`SdfReference` | `SandboxEditor`、`AssetTool`（`SKY_BUILD_USD=ON`） |
| `SkyUsd.Metadata` | `MODULE` | `SkyUsd.Core`, `Framework`, `Core` | 不变：校验 SDK manifest 并单次 `InitializeSdkResources` | `SandboxEditor`、`AssetTool`（`SKY_BUILD_USD=ON`） |
| `SkyUsd.Interchange.Static` / `SkyUsd.Interchange` | `STATIC` + `MODULE` | `Content.Assets.Static`, `Aurora.Assets.Static`, `Framework`, `SkyUsd.Core` | **替代原 `SkyUsd.Builder`**：不再实现 `AssetBuilder`；注册 `UsdSceneExporter` 与 `UsdSceneImporter` 到 `SceneInterchangeRegistry`，并提供跨 DLL 单例 `UsdSchemaExporterRegistry` | `SandboxEditor`、`AssetTool`（`SKY_BUILD_USD=ON`） |
| `SkyUsd.Editor.Static` / `SkyUsd.Editor` | `STATIC` + `MODULE` | `EditorCore`, `Content.Assets.Static`, `PRIVATE SkyUsd.Interchange.Static` | **移除 `UsdSceneDocument`**：仅经 `EditorActionRegistry` 注册 OpenUSD 导出/导入菜单动作，消费 `EditorHostServiceRegistry` 与 `SceneInterchangeRegistry` | 仅 `SandboxEditor`（`SKY_BUILD_USD=ON`） |

`configs/modules_editor.json`、`configs/modules_asset_tool.json`、`plugins/usd/plugin.json` 将 `SkyUsd.Builder` 替换为 `SkyUsd.Interchange`（保留 `buildOption: "SKY_BUILD_USD"`）；`configs/modules_game.json` 与 `configs/modules_asset_audit.json` 继续 100% 零 USD 模块。

## 3. 原生 OpenUSD-Inspired 分层场景与 Prefab 设计

### 3.1 文件布局与角色识别

```text
assets/
  levels/
    town.world                         # Assembly Root (role = "assembly", 仅含元数据与 subLayers，不写 Prim opinion)
    layers/town/
      base.layer.world                 # 基础层 (role = "sublayer", 最弱，默认初始 EditTarget)
      alice.layer.world                # 协作者工作子层 (强于 base)
      agent_lighting.layer.world       # AI Agent 灯光子层 (独立文件，零合并冲突)
  prefabs/
    street_lamp.prefab.world           # Prefab (role = "prefab", 可含子层级与嵌套引用)
```

- **角色判定（无须完整解析大文件）**：
  1. 路径命中 `layers/` 目录或后缀 `.layer.world` → `LayerRole::SUBLAYER`；后缀 `.prefab.world` → `LayerRole::PREFAB`；
  2. 读取前 4 KiB 头部 JSON 检查 `"skySceneVersion"` 与 `"role"` 字段（`"assembly"` / `"sublayer"` / `"prefab"`）；
  3. 不含 `"skySceneVersion"` 的 `.world` 文件识别为历史扁平 JSON（`LegacyFlat`）。

### 3.2 版本化 JSON Schema（`skySceneVersion: 1`）

- 顶层键：`skySceneVersion`（固定 `1`）、`role`（`"assembly" | "sublayer" | "prefab"`）、`defaultPrim`（默认 `"/World"`）、`upAxis`（`"Y"`）、`metersPerUnit`（`1.0`）、`subLayers`（有序相对路径数组，index `0` 最强）、`mutedLayers`（相对路径集合）、`prims`（按字典序排序的规范 Prim 路径映射）、`worldConfig`（按字典序排序的 World 子系统配置映射）。
- 单个 `ScenePrimSpec` 键（全部可选，缺省即“当前层无 opinion”）：
  - `specifier`：`"def"`（定义）或 `"over"`（稀疏覆写，缺省为 `"over"`）；
  - `type`：语义类型名（如 `"Actor"`）；
  - `uuid`：仅本地定义 Prim 写入稳定 UUID；
  - `displayName`：显示名称（改名不改 Prim 路径，保证跨层/跨 Prefab `over` 地址稳定）；
  - `active`：`bool`（`false` 为弱层/Prefab 删节点墓碑）；
  - `references`：有序列表 `[{"asset": "<rel-path>", "primPath": "<optional-root>"}]`（index `0` 最强）；
  - `payloads` / `variantSets` / `variantSelections`：结构预留位（v1 透传解析/保留，不破坏未来演进）；
  - `transform`：独立稀疏对象 `{ "translate"?: [x,y,z], "orient"?: [w,x,y,z], "scale"?: [x,y,z] }`，按通道独立覆写与清除；
  - `components`：按组件名索引的稀疏对象，含 `"present"?: bool` 与各反射字段：
    - 标量/向量/四元数/Color/Name/字符串直接映射为 JSON 基础类型或定长数组；
    - 枚举按白名单校验后的符号名字符串序列化；
    - 资产 `Uuid` 统一编码为 `{"$asset": "<relative-path-or-uuid>"}`（防与普通字符串歧义）；
    - 嵌套结构体编码为嵌套 JSON 对象，组合时按字段递归稀疏合并；
    - 标量/资产/结构体序列统一编码为原生 JSON 数组，强层整体原子替换弱层数组（天然杜绝跨层缩容残留旧元素）。
- 全部映射按 key 字典序序列化，通过 `WriteFileExclusive` + `FlushFile` + `ReplaceFileAtomic` 原子落盘。

### 3.3 LIVRPS 组合与 Prefab 引用语义

组合优先级（强 → 弱）：**L（Local LayerStack） > R（References / Prefabs）**（后续扩展 P / V 插入标准位置）：

1. **Local LayerStack**：`rootLayer` → 非 muted 的 `subLayers[0..N-1]`（递归展开子层的 `subLayers`，最大深度 16，环检测显式报错）。
2. **References（Prefab 实例化）**：
   - 当组合后的 Prim 带有 `references` 时，加载每个引用文件的 LayerStack，定位 `ref.primPath`（默认取目标 `defaultPrim` 或 `"/World"`）；
   - 将目标子树路径重映射至引用者路径之下（目标根 `/Lamp` → 引用者 `/World/Lamp_01`，子孙 `/Lamp/Bulb` → `/World/Lamp_01/Bulb`）；
   - 支持**嵌套 Prefab**（如 `Room.prefab.world` 引用 `Lamp.prefab.world`），最大嵌套深度 16，出现循环引用（`A -> B -> A`）时 `SceneStage::Open` / `CompileSceneStageToWorld` 显式返回 `Error::COMPOSITION_FAILED`；
   - **实例级稀疏覆写与 `ClearOpinion`**：在当前编辑层对 `/World/Lamp_01/Bulb` 写入 `over` 即可覆盖 Prefab 内部任意子节点的 Transform/组件/属性或用 `active: false` 屏蔽某个子节点；执行 `ClearOpinion` 清除当前层意见并剪枝空 `over` 后自动回落到 Prefab 原值；
   - **多实例无碰撞确定性 UUID**：引用者根 Prim 使用本地层 `uuid`（缺失则对规范路径 SHA-256 派生）；来自 Reference 展开的子孙 Prim **绝不直接复用 Prefab 内部原始 `uuid`**，除非本地层显式覆写了唯一 `uuid`，否则一律基于规范组合路径（如 `/World/Lamp_01/Bulb`）经 SHA-256 确定性派生 UUID。同一 Prefab 实例化 N 次永不发生 UUID 冲突，且跨机器/跨 Agent 稳定一致。
3. **Opinion 溯源**：`ReadProperty` / `ReadTransformChannel` 返回 `authoredInEditLayer`、`resolvedLayerPath` 与 `fromReference` 标记，精确驱动编辑器 `ClearOpinion` 状态。

### 3.4 增量 `World` 同步、精确 Undo 与 MCP 协作

- **增量同步**：`SceneStage` 每次提交变更返回 `SceneChangeList`（`addedPrims`、`removedPrims`、`reparentedPrims`、`transformChangedPrims`、`componentChangedPrims`、`worldConfigChanged`、`fullResync`）：
  - Transform / DisplayName 变更 → O(1) 原地更新 `TransformComponent` / `Actor::SetName`；
  - 单组件属性变更 / 单个组件增删 → 仅重解该组件持久化数据并原地更新目标 `Actor` 组件，不销毁 `World`；
  - 单个/少量 Actor 结构增删 → 仅局部增删受影响 Actor 与父子关系；
  - 仅在 `worldConfigChanged`、`fullResync`（如 `ReloadExternalChanges` / Layer 重排 / Mute）或增量同步无法满足不变量时执行候选全量 `RebuildWorldProjection`。
- **精确 Undo/Redo**：
  - 所有命令绑定创建时的 `targetLayerPath`（`ScopedEditLayer`）；
  - 属性编辑命令仅记录目标属性（或组件 present 标记）在 `targetLayer` 的前态（`hadOpinion` + `previousValue`），Undo 时仅恢复该属性并剪枝空 `over`，绝不覆写整个 Prim 子树；
  - Transform 命令按通道（`translate` / `orient` / `scale`）做差量写入，仅修改发生变化的通道，保持其他通道稀疏继承；
  - 仅 `DELETE_SUBTREE` / `MAKE_PREFAB` 保存子树 Spec 快照。
- **MCP 与宿主服务桥接**：
  - `EditorHostServices` 扩展中性场景编辑回调（由 `SandboxModule` 绑定至当前 `SceneDocument`），使 `McpEditorProvider` 的 `actor_create` / `actor_delete` / `actor_set_transform` 等工具在打开 `LayeredSceneDocument` 时经 `SceneDocument` 命令体系写入当前活跃编辑层并进入 Undo 栈，不再因 `AllowsDirectWorldEditing() == false` 报错；
  - `EditorHostServices::saveWorld` 调用 `worldDocument->Save()` 以确保 Assembly Root 与全部脏子层一致落盘；
  - 同步评估 `NavigationEditorService` 等非直接改 Actor 的世界服务：明确区分“只读文档”与“支持命令编辑的分层文档”。

## 4. OpenUSD 导出与导入插件设计（`plugins/usd`）

### 4.1 引擎侧中立交换接口（`SceneInterchangeRegistry`）

在 `Content.Assets.Static` 中定义：
- `SceneExportMode`（`LAYERED`, `FLATTENED`, `END`）
- `SceneExportOptions`：`outputPath`、`mode`、`exportMeshes`（默认 `true`）、`exportMaterials`（默认 `true`）、`exportCustomComponents`（默认 `true`）、`copyTextures`（默认 `true`）
- `ISceneExporter` / `ISceneImporter` + 跨 DLL `SceneInterchangeRegistry : public Singleton<SceneInterchangeRegistry>`
- `AssetTool` 新增 `--export-scene <world> --format usd --output <out.usda> [--flatten] [--no-meshes] [--no-materials]` 与 `--import-scene <in.usda> --format usd --output <out.world>`，完全经 `SceneInterchangeRegistry` 调度，零 `plugins/usd` 头文件或链接依赖。

### 4.2 保层导出与扁平导出

- **保层导出（`LAYERED`）**：
  - Assembly Root `<name>.world` → `<out>/<name>.usda`（`upAxis="Y"`, `metersPerUnit=1`, `defaultPrim="World"`, `subLayers` 按原顺序映射为 `.usda`）；
  - 每个本地 sublayer → 对应 `<out>/layers/<stem>/<sublayer>.usda`，保留 `def`/`over`、`active=false`、稀疏 `xformOp` 与组件覆写；
  - 每个引用 Prefab `*.prefab.world` → `<out>/prefabs/<rel>.usda`，在对应 Prim 上输出标准 `prepend references = @<rel>.usda@</Root>`；
  - 几何与材质库去重导出至 `<out>/assets/meshes/<stem>.usda` 与 `<out>/assets/materials/<stem>.usda`，由实例引用绑定。
- **扁平导出（`FLATTENED`）**：
  - 对组合后的 `SceneStage` 输出单文件 `.usda` / `.usd`（内联几何/材质与相对贴图路径），便于单文件交付。

### 4.3 标准 USD Schema 导出映射（DCC 直接可视预览）

通过跨 DLL `UsdSchemaExporterRegistry` 统一管理（允许外部插件扩展）：

| SkyEngine 数据 | 导出 OpenUSD Schema | 说明 |
| --- | --- | --- |
| `TransformComponent` | `UsdGeomXformable` | 稀疏写入 `xformOp:translate` / `xformOp:orient` / `xformOp:scale` 及规范 `xformOpOrder` |
| `CameraComponent` | `UsdGeomCamera` | `focalLength` / `horizontalAperture` / `verticalAperture` / `clippingRange` |
| `DirectLightComponent` | `UsdLuxDistantLight` | `inputs:color` / `inputs:intensity` + 附带 `sky:comp:DirectLightComponent:*` |
| `PointLightComponent` | `UsdLuxSphereLight` | `inputs:color` / `inputs:intensity` / `inputs:radius` + 附带 `sky:comp:PointLightComponent:*` |
| `SpotLightComponent` | `UsdLuxSphereLight` + `UsdLuxShapingAPI` | `shaping:cone:angle` / `shaping:cone:softness` + `inputs:color` / `inputs:intensity` + 附带 `sky:comp:SpotLightComponent:*` |
| `StaticMeshComponent` + `AuroraMesh` | `UsdGeomMesh` + `UsdGeomSubset` + `UsdShadeMaterialBindingAPI` | 从 `MeshAssetData`（`Aurora.Assets.Static`）解包 `POSITION`→`points`、`NORMAL`→`normals`、`UV1`→`primvars:st`、`COLOR`→`primvars:displayColor`、`indexData`→`faceVertexCounts`/`faceVertexIndices`、`bounds`→`extent`、`subMeshes`→`UsdGeomSubset` 并绑定材质槽（尊重组件 slot-0 `material` 覆盖）；同时保留 `sky:comp:StaticMeshComponent:*` |
| `SkeletalMeshComponent` + `AuroraMesh` / `SkinAssetData` | `UsdSkelRoot` + `UsdGeomMesh` + `UsdSkelBindingAPI` | 解包 `JOINTS`/`WEIGHTS` 至 `primvars:skel:jointIndices` / `primvars:skel:jointWeights` 与 `UsdSkelSkeleton`（骨架资产可用时），同时保留 `sky:comp:SkeletalMeshComponent:*` |
| `MaterialAssetData` / `MaterialInstanceAssetData` | `UsdShadeMaterial` + `UsdPreviewSurface` + `UsdUVTexture` | 映射 `tint`/`baseColor`/`albedo`→`diffuseColor`+`opacity`、`surface.x`/`roughness`→`roughness`、`surface.y`/`metallic`→`metallic`、`emissive`→`emissiveColor`、贴图槽经 `UsdUVTexture` + `UsdPrimvarReader_float2("st")` 连接（贴图源文件按选项复制或相对引用） |
| 其余反射组件 & `worldConfig` | `custom sky:comp:<Comp>:*` & `/__SkyWorldConfig` `sky:cfg:<Sub>:*` | 保证 SkyEngine 回导无损 |

注：当场景中同时存在多个需要不同 Prim 类型的组件（如同一 Actor 挂 Mesh + Camera 或 Light），采用**子 Prim 挂载策略**（主 Actor 保持 `UsdGeomXform`，Camera / Light / Mesh 必要时作为命名子 Prim 或无冲突主类型输出），彻底消除原实现中的 Prim `typeName` 抢占冲突。

### 4.4 外部 USD 导入（`UsdSceneImporter`）

- 仅作为一次性导入工具（`File -> Import -> Import OpenUSD Scene...` 或 `AssetTool --import-scene`），将外部 `.usda`/`.usd`（含 sublayers 与 references）转换为 SkyEngine 原生分层 `.world` + `layers/<stem>/*.layer.world` + `prefabs/*.prefab.world`。
- 还原 `UsdGeomXformable`、`UsdGeomCamera`、`UsdLuxDistantLight`、`UsdLuxSphereLight`（+ `ShapingAPI`）及 `sky:comp:*` / `sky:cfg:*`；对外部未知 Prim/Schema 生成清晰导入报告而不静默损坏场景。

## 5. 迁移与验证策略

- **Linux / `SKY_BUILD_USD=OFF` 主验证**：在当前 Linux Ninja 构建（`build_linux/`）全量编译并运行 `Content.AssetsTest`、`Content.BuilderTest`、`Content.EditorTest`、`EditorCoreTest`、`EditorShellTest`、`SandboxProjectTest`、`McpEditorTest`、`AssetTool` 端到端 Cook 与 Python 套件（`test_cmake_source_ownership.py`、`test_module_configuration.py`、`test_package_project.py`）。
- **OpenUSD 插件验证（`SKY_BUILD_USD=ON`）**：保持 `SkyUsd.{Core,Interchange,Editor}Test` 覆盖保层导出（含 Sublayer + Prefab Reference）、扁平导出、Mesh/Material/Lights/Camera USD Schema 校验与外部 `.usda` 导入回环；在支持 OpenUSD SDK 的 Windows/macOS 桌面环境执行实测验收并在 `tasks.md` 如实区分已验证与待平台验证项。
