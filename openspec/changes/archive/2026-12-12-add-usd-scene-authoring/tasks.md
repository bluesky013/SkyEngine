# OpenUSD 场景接入任务清单

## 本批已交付

- [x] 移除 `.sky/asset-versions` 历史库、`TransientSceneBuild`、单机 JSONL `AgentSessionRunner` / `SceneSessionHost` 与 `.usdscene` 定位格式，保留 `WorldAssetData` / `ComponentFactory` / `AssetManager` checked transient 基础能力
- [x] `Framework` 资产管线补充 `AssetBuilder::IsPrimarySource` 与 `CollectAdditionalInputFiles`，支持子层过滤与多文件增量指纹防脏发布
- [x] 重写纯 OpenUSD `SkyUsd.Core`：Assembly Root + Base Sublayer 创建、原子保存、`SaveEditLayer`、跨层 `Duplicate` / `Remove` / 稳定 `Rename`、空 `over` 剪枝、脏层冲突重载、SHA-256 确定性 UUID 与 `UsdNotice::ObjectsChanged`
- [x] 重写零 Aurora 链接依赖的 `SkyUsd.Builder`：完备 `UsdReflectionBridge`（标量/窄整型校验/符号名枚举/原生 `VtArray` 扩展数组含 `asset[]`/嵌套结构体/`:count`+`:i0:*` 复合序列与跨层缩容隔离/稀疏写入）、统一 `UsdComponentAdapterRegistry`、严格失败的 `UsdWorldCompiler` 与 `UsdSceneBuilder`
- [x] 重写 `SkyUsd.Editor` 与 `SandboxModule` 接入：层绑定 Undo/Redo、Adapter 驱动的 Inspector/Component 与 World Config 编辑（含嵌套结构体、数组与复合序列编辑及前缀 `ClearOpinion`）、完整 `Delete` Undo、保持世界变换的 `Reparent`、不篡改源文件的 `Load`、PIE 隔离、`File -> USD Layers` 统一菜单与协作文档 `docs/usd-scene-authoring.md`
- [x] 对齐模块配置（`configs/modules_asset_tool.json`、`configs/modules_editor.json`、`plugins/usd/plugin.json`）与 `python/package_project.py` 统一 Cook 链路，保证游戏运行时与审计工具零 USD 依赖
- [x] 完成 macOS 全量构建及 `SkyUsd.{Core,Builder,Editor}Test`、`FrameworkTest`、`EditorCoreTest`、`EditorShellTest`、`SandboxProjectTest` 与 Python 套件全绿验证，并完成真实 `AssetTool --cook-all` 端到端冒烟

## 后续独立 Change 规划（不阻塞本批归档）

- [ ] Windows (VS 2022) 全量构建、DLL 导出与单测验证
- [ ] 基于 `UsdNotice::ObjectsChanged` 的按 Prim 增量 World 投影同步与外部 Sublayer 文件监听提示
- [ ] Layer Stack 排序 / Mute / 移除面板及面向多 Agent 的薄 CLI / Skill 辅助工具
- [ ] 自定义 `ArResolver`（`sky://` 路径、Reference/Payload/VariantSet）与更多标准 USD Schema Adapter / DCC 互通
