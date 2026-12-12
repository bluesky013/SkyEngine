# OpenUSD 编辑态接入与运行时二进制场景设计

## 数据与执行边界

| 数据 | 编辑态 | 运行态 |
| --- | --- | --- |
| 场景层级、TRS、Camera/Light、组件、World Config | 标准 `.usda` / `.usd`（Assembly Root + `layers/<stem>/*.usda` Sublayers） | 二进制 `WorldAssetData`（`AssetProduct` v1 + `product.index`） |
| Mesh / Material / Texture 等独立资产 | 各领域原源格式，场景内通过 `@<relative_path>@` 或 UUID 引用 | 各领域原二进制产品，`AssetTool --cook-all` 统一烘焙 |
| 多人 / 多 Agent 协作 | OpenUSD 原生 Sublayers（LIVRPS，各协作者独立子层 + 原子保存 + `ReloadExternalChanges` + Git/P4） | 不进入运行包 |
| Play-In-Editor（PIE） | 从编辑 `World` 执行 `CaptureWorldAsset` → `InstantiateWorldAsset` 隔离运行 | 独立运行时 `ProductsOnly` 加载 |

## 模块归属与依赖边界

| target | 依赖与职责 | 宿主 |
| --- | --- | --- |
| `SkyUsd.Core`（SHARED） | 仅依赖 `PUBLIC Core` + `PRIVATE 3rdParty::usd`（零 Framework / Aurora 概念）；提供纯 OpenUSD `UsdSceneStage`、Assembly Root + Base Sublayer 创建、原子保存、跨层 Prim 操作、SHA-256 确定性 UUID 与 `UsdNotice::ObjectsChanged` | `SandboxEditor`、`AssetTool` |
| `SkyUsd.Metadata` | 校验编译期 SDK Manifest 并执行唯一一次 `InitializeSdkResources` | `SandboxEditor`、`AssetTool` |
| `SkyUsd.Builder.Static` / `SkyUsd.Builder` | 仅依赖 `Framework` + `SkyUsd.Core`（零 `EditorCore`、零 `Aurora.Assets.Static`）；包含 `UsdReflectionBridge`、跨 DLL 单例 `UsdComponentAdapterRegistry`、`UsdWorldCompiler` 与 `UsdSceneBuilder` | `SandboxEditor`、`AssetTool` |
| `SkyUsd.Editor.Static` / `SkyUsd.Editor` | 依赖 `EditorCore` + 私有 `SkyUsd.Core` / `SkyUsd.Builder.Static`；实现 `UsdSceneDocument`（层绑定 Undo/Redo、Adapter 驱动 Inspector/Component 编辑、结构编辑、PIE 与旧 `.world` 导入） | 仅 `SandboxEditor` |
| `GameApplication` / `AssetTool --audit-products` | 100% 零 USD 依赖，以 `ProductsOnly` 加载 cooked 二进制 `World` | 游戏运行时 / 打包审计 |

## 分层布局与可读 USD 契约

完整协作者与多 Agent 使用规范见 `docs/usd-scene-authoring.md`：

- **Assembly Root + Base Sublayer**：`<scene>.usda` 仅声明 `upAxis = "Y"`、`metersPerUnit = 1`、`defaultPrim = "World"` 与 `subLayers = [@layers/<stem>/base.usda@]`，避免 Root Layer 在 LIVRPS 中遮蔽后续协作者子层；子层标记 `customLayerData = { string skyRole = "sublayer" }`。
- **稳定身份**：Prim 路径作为跨层稳定地址，改名仅写 `custom string sky:displayName`；外部 USD 缺失 `custom string sky:uuid` 时按规范 Prim 路径以 SHA-256 确定性派生，打开文件绝不隐式篡改磁盘图层。
- **统一 Schema Adapter 与完备反射映射**：`TransformComponent` ↔ `UsdGeomXformable`、`CameraComponent` ↔ `UsdGeomCamera`、`DirectLightComponent` ↔ `UsdLuxDistantLight`（稀疏单属性覆写 + 独立 `sky:comp:DirectLightComponent:castShadow`）；其余所有持久化反射组件（含 `StaticMeshComponent`、`SkeletalMeshComponent`、`PointLightComponent`、`SimpleRotateComponent`、Particle、Physics 等）统一走 `sky:comp:<ComponentName>:{present,<Field>}`，World 子系统配置置于 `/__SkyWorldConfig` Scope 下 `sky:cfg:<SubSystemName>:{present,enabled,<Field>}`。标量/数学/窄整型/枚举/`Color`/`Name`/`Uuid` 序列映射为原生 OpenUSD `VtArray`（`asset[]`、`string[]`、`float4[]`、`bool[]` 等）；嵌套结构体与复合序列按前缀递归展开（`<attr>:<field>`、`<attr>:count` + `<attr>:i0:*`），并支持编辑态 Inspector 全路径编辑、前缀 `ClearOpinion` 与无损 Undo。
- **多文件增量 Cook**：`AssetBuilder::IsPrimarySource` 在扫描期过滤 Sublayer，避免子层被当作独立 `World` Cook；`AssetBuilder::CollectAdditionalInputFiles` 将本地 LayerStack 所有子层内容哈希并入 `AssetBuildRequest::inputFingerprint` 与 `ConfigGuard`。
