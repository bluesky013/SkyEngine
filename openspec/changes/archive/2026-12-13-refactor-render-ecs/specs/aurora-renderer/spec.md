## MODIFIED Requirements

### Requirement: CPU 命令预检与持久状态

CPU 场景状态 SHALL 持久保存 ECS 和 O(1) 外部 entity 槽映射，不因空包或多个 View 重建。渲染实体 SHALL 采用正交源组件（共享 `RenderTransform`/`RenderVisibility` 及按需挂载的 `RenderMesh`/`RenderSkinning`/`RenderLight`）与同步生命周期的派生组件（`PreparedMesh`/`PreparedLight`），并支持组件级增量更新与移除命令（`SetRenderTransform`/`SetRenderVisibility`/`SetRenderMesh`/`RemoveRenderMesh`/`SetRenderSkinning`/`RemoveRenderSkinning`/`SetRenderLight`/`RemoveRenderLight`）。命令 SHALL 按包内顺序预检，并在同一 generation 内使用严格递增的非零 revision，Create 基线为零。过期句柄、重复/迟到 revision、退休待确认复用 SHALL 跳过对应命令并报告其索引与原因，不阻断同包其它有效生命周期命令。格式无效或缺少处理器的 payload/extension SHALL 在业务状态修改前拒绝整包。

#### Scenario: 组件级增量更新只失效受影响的派生缓存
- **WHEN** 灯光实体收到 `SetRenderLight` 或网格实体收到 `SetRenderSkinning`
- **THEN** 仅受影响的派生组件（`PreparedLight` 或 `PreparedMesh`）失效，同场景中另一原型实体不受影响，且灯光实体不创建 `RenderMesh`/`PreparedMesh` 槽位

#### Scenario: 实体动态增删原型组件同步维护派生池与资源订阅
- **WHEN** 对存活实体执行 `SetRenderMesh` 与 `RemoveRenderMesh`（或 `SetRenderLight` 与 `RemoveRenderLight`）
- **THEN** 对应派生池条目同步创建与移除，`ResourceCatalog` 仅订阅含 `RenderMesh` 的实体并在移除后取消订阅

### Requirement: 派生组件的受限写入与成功发布

输入组件 SHALL 仅由 ApplyCommands 写入；派生组件（`PreparedMesh`、`PreparedLight` 及后续扩展原型派生组件）的池和实体项 SHALL 在冻结前随源组件同步维护，kernel SHALL 只通过声明的通用 `FrozenWriteView<DerivedT, ...>` 修改对应派生值，不取得可变 registry、任意实体写入入口或结构修改能力。只读与派生视图 SHALL 直接按区段切片零拷贝引用冻结 `SparseSet` 存储，SHALL NOT 为每个 system 或 chunk 重建全量实体行副本；写视图 SHALL 仅暂存脏/失效条目并在完整 system（含全部 chunks）成功后原子发布。派生组件的 Read/Write 权限 SHALL 限于该节点的同步 kernel 执行期和执行线程。

#### Scenario: Mesh 与 Light 准备并行执行且互不干扰
- **WHEN** 同一 Scene 同时包含网格实体与灯光实体并运行 Prepare DAG
- **THEN** `PrepareMeshes`（写 `PreparedMesh`）与 `PrepareLights`（写 `PreparedLight`）无写冲突且可并行分块执行，随后各 `ExtractView` 只读消费两者产出一致的 `PreparedFrame`

#### Scenario: 任意分块失败丢弃全部暂存派生写入
- **WHEN** 某分块在写入部分脏派生条目后调用 `context.Fail` 或发生越权访问
- **THEN** 对应派生池保留原已发布值与 stamp，下游依赖系统被跳过

### Requirement: 资产驱动组件

`RenderSceneBridge` SHALL 将 `StaticMeshComponent`、`SkeletalMeshComponent`、`LodGroupComponent`（解析其已加载 `LodGroupAsset` 的 level-0 网格与阴影标志）及 `DirectLightComponent`/`PointLightComponent`/`SpotLightComponent` 增量桥接至 Render ECS；当仅变换、蒙皮姿态或光源参数变化时，SHALL 仅发送对应组件级增量命令。废弃的旧 `aurora::RenderScene`、`SceneView`、`LocalLightSystem` 及重复 `RenderObjectPrepare` SHALL 移除，避免新旧两套 Render ECS 并存。

#### Scenario: 仅变换更新只发送 SetRenderTransform
- **WHEN** 场景中已有静态网格 Actor 仅修改世界变换
- **THEN** `RenderSceneBridge::Append` 只发送 `SetRenderTransform`，不重发 `SetRenderMesh` 或重复上传资源

#### Scenario: LodGroupComponent 接入场景桥接
- **WHEN** Actor 挂载已加载有效 level-0 网格的 `LodGroupComponent`
- **THEN** `RenderSceneBridge::Append` 创建并同步对应网格渲染实体及阴影属性
