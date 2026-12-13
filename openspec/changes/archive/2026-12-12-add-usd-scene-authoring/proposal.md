## Why

SkyEngine 需要把编辑态场景（OpenUSD）与运行态场景（Cooked 二进制 `WorldAssetData`）清晰分离：编辑态直接使用标准 OpenUSD 文件与 Sublayer 分层组合（LIVRPS），天然支持多人与多 Agent 无冲突协同编辑；运行态由离线 Cook 产出二进制 `World` 产品，游戏运行时以 `ProductsOnly` 加载且保持 100% 零 USD 依赖。

## What Changes

- 编辑态采用标准 `.usda` / `.usd` **Assembly Root + Base Sublayer** 布局置于项目 `assets/` 下（根层仅作总装清单，初始编辑层为 `layers/<stem>/base.usda`，协作者与 AI Agent 各自写入独立强子层），通过 OpenUSD LIVRPS 组合并支持原子落盘与外部变更热重载；旧 `.world` 保持只读并支持显式导入为分层 `.usda`。
- 通用反射组件与 World SubSystem Config 经 `SerializationContext` 双向映射为可读 USD 属性（`sky:comp:<Component>:<Field>` / `sky:cfg:<SubSystem>:<Field>`），支持标量、窄整型范围校验、符号名枚举白名单、递归嵌套结构体、数组及相对资产路径；通过跨 DLL 单例 `UsdComponentAdapterRegistry` 统一编译、导出与编辑器 Inspector/Component 写路径，`plugins/usd` 零 Aurora 头文件与链接依赖。
- 独立资产（Mesh / Material / Texture 等）维持原领域与 `AssetManager` 边界，不引入 `.sky/asset-versions` 历史库、`.sky/usd-scenes` 自研数据库或单机 JSONL 守护进程。
- 离线 Cook 统一收口至 `AssetTool`（按 `SKY_BUILD_USD` 可选加载 `SkyUsd.Metadata` + `SkyUsd.Builder`）；`AssetBuilder` 提供 `IsPrimarySource`（过滤子层）与 `CollectAdditionalInputFiles`（子层内容哈希并入 `inputFingerprint`）；`python/package_project.py` 统一走 `AssetTool --cook-all` 产出二进制 `WorldAssetData`，游戏运行时与产品审计工具保持零 USD 依赖。
- 编辑态 `UsdSceneDocument` 持有单一活跃 `UsdSceneStage`，所有 Undo/Redo 命令绑定目标 Layer，支持跨层复制/删除/稳定改名、保持世界变换的 Reparent、完整 Delete Undo、稀疏组件写入、脏层冲突感知重载与隔离 PIE，图层菜单经 `EditorActionRegistry` 统一接入。

## Capabilities

### Modified Capabilities

- `assets`：编辑态标准 `.usda` 分层源码契约、稳定身份（SHA-256 派生 UUID）、可读反射映射与运行态零 USD 隔离。
- `asset-cook`：`AssetTool` 统一 USD → 二进制 `World` Cook、`AssetBuilder` 多文件源过滤与增量指纹、严格失败诊断与 SDK 单实例分发边界。
- `editor-core`：`SceneDocument` 通用编辑接口与 Sublayer 协作钩子、`UsdSceneDocument` 层绑定历史/结构/属性编辑、PIE 隔离与 `EditorActionRegistry` 图层菜单。
