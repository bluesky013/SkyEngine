# animation Specification

## Purpose

Define SkyEngine's unified animation subsystem architecture: Core-only runtime (`Skeleton` with sockets and `HumanoidRigMap`, `AnimPose`, `AnimationClip` with SoA TRS/curves/events/ACL2, `IkSolvers`, Graph v3 immutable `CompiledAnimationProgram` + allocation-free `AnimationInstanceWorkspace`), offline authoring split (`Animation.Authoring.Static`), `.skeleton`/`.anim`/`.graph`/`.skinrig` asset and cook pipelines, three-phase parallel `AnimationWorldSystem` evaluation with multi-stage pose contributors, rigid socket attachments, and multi-part follower skeletal pose sharing.
## Requirements
### Requirement: Unified Core Runtime, Offline Authoring Split & Graph v3 Execution

`engine/animation/core` SHALL expose a single runtime target `Animation` (linking only `Core` and optional ACL2 decompression) defining `Skeleton` (1..256 validated parent-first bones, named `SocketData` tracked by `socketRevision` independent of `boneTopologySignature`, and optional `HumanoidRigMap`), `AnimPose`, `AnimationClip` (SoA TRS `Step`/`Linear`/`CubicSpline` tracks, scalar float curves, `AnimEventMarker`s, `ExtractRootDelta`, and optional hierarchical ACL2 payloads with reusable decompression scratch), `IkSolvers` (`TwoBoneIK`, `LookAt`, `FABRIK`, `ApplyFootPlantLock`), and Graph v3 (`GraphDefinition` -> immutable shareable `CompiledAnimationProgram` + allocation-free `AnimationInstanceWorkspace` + per-worker `AnimationWorkerScratch`), and SHALL isolate offline rigging/compression (`AnimationClipCompressor`, `AutoSkinning`, `ClipAuthoring`) in sibling `Animation.Authoring.Static`. All contiguous enums SHALL define an exclusive `END` sentinel, and every executable graph SHALL have exactly one root `Output` node with all `GraphState`s owned by composable `StateMachine` nodes.

#### Scenario: Shared compiled graph evaluates BlendSpace, layered/additive blends, cached poses, Slot, IK, and StateMachine transitions without heap allocation

- **WHEN** a Graph v3 asset combining `StateMachine` (with `AnyState`, `Trigger`, `Crossfade`/`Inertialization` transitions, and `SyncGroup`s), `BlendSpace1D`/`2D`, `LayeredBoneBlend`, `AdditiveBlend`, `SaveCachedPose`/`UseCachedPose`, `Slot`, and IK nodes compiles into a `CompiledAnimationProgram` and ticks multiple `AnimationInstanceWorkspace`s with a `AnimationWorkerScratch`
- **THEN** compilation produces deterministic canonical indices and dependencies (preserving prior output on validation error), independent workspaces advance without mutating the shared program or allocating heap memory during evaluation, and adding or editing skeleton sockets bumps `socketRevision` without changing `boneTopologySignature`

### Requirement: Unified `.skeleton`/`.anim`/`.graph`/`.skinrig` Asset & Cook Pipeline

`Animation.Assets.Static` (with sole metadata owner `Animation.GraphAssets`) and `Animation.Builder.Static` SHALL standardize on human/AI-readable `.skeleton` (v2), `.anim` (v4 JSON source -> v4 ACL2/raw cooked binary product), `.graph` (v3), and `.skinrig` JSON recipes with strict enum/UUID/schema validation and per-asset immutable clip/graph caching; `Aurora.Cook` SHALL support `.skymesh` optional `rig`/`skinning` recipes, `AuroraSkinRigBuilder` (`.skinrig` -> atomic `AuroraMesh` + `AuroraSkin` + optional `AuroraSkeleton`), and `AuroraMeshBuilder` `aiScene::mAnimations` clip extraction.

#### Scenario: `.anim` JSON cooks through hierarchical ACL2 and `.skinrig` builds normalized <=4-weight skinned meshes

- **WHEN** `ClipBuilder` builds an `.anim` source (rejecting legacy `.clip` extensions) with ACL2 enabled, or `AuroraSkinRigBuilder` builds a `.skinrig` recipe (`RigidPart`/`BoneCapsule`/`GeodesicVoxel` with overrides, mirroring, and smoothing)
- **THEN** `ClipBuilder` emits a v4 cooked binary with hierarchical ACL2 payload that decompresses via reusable scratch within tolerance, and `AuroraSkinRigBuilder` produces normalized `<= 4`-weight skinning data bound to the target skeleton

### Requirement: Deterministic Parallel World Evaluation & Multi-Stage Pose Contributors

`Animation.World.Static` (`AnimationWorldSystem` + thin 4-interface `AnimationWorldHost`) SHALL execute active animation instances in three phases: Phase A main-thread snapshot and `CounterPtr` lease pinning, Phase B adaptive chunked `Core::ThreadPool` worker evaluation using `ThreadContext`-owned `AnimationWorkerScratch` (governed by `AnimationWorldConfig` with serial fallback below threshold and inline execution of leading `WorkerThreadSafe` contributors), and Phase C deterministic Actor-UUID-sorted main-thread commit running remaining `IAnimationPoseContributor` stages (`PreIK`, `IK`, `PostIK`, `PhysicsSecondary`, `FinalOverride`), freezing `poseRevision`, and dispatching `AnimationEvent`s.

#### Scenario: Parallel crowd evaluation matches serial determinism and suppresses idle revision churn

- **WHEN** an animation world evaluates active instances exceeding `AnimationWorldConfig::serialThreshold` with `parallelEval` enabled and pauses idle instances
- **THEN** worker threads evaluate workspaces concurrently without locks or `World`/`AssetManager` calls, `Describe`/`Query` read frozen snapshots without re-running contributors, paused unchanged instances do not increment `poseRevision`, and teardown/hot-reload drains in-flight work before mutating or freeing workspaces

### Requirement: Rigid Socket Attachments & Multi-Part Follower Pose Sharing

`SocketAttachmentComponent` SHALL bind child or referenced Actors to a target Actor's `Socket` or `Bone` with `localOffset` and `SocketScaleRule`, resolved in acyclic topological order (covering socket targets and transform ancestors) during Phase C and committed via `PreparedTransformUpdates` without dirtying edit-mode USD opinions. `IAnimationPoseQuery` SHALL expose evaluated bone/socket transforms to non-renderer consumers, `SkeletalMeshComponent` SHALL support `SkeletalPoseMode::FollowActorPose` with `poseTargetActor` to share a leader Actor's evaluated pose across multi-part follower meshes, and Aurora runtime/adaptor targets (`Aurora.Core`, `Aurora.Assets`, `Aurora.Adaptor`, `Aurora.Metadata`, `Aurora.Render`) SHALL remain zero-dependency on `Animation` by consuming `ISkeletalRigSource` and `ISkeletalPoseSource` defined in `Aurora.Renderer.Interface` and implemented by `Animation.World`.

#### Scenario: Chained socket attachments and follower armor meshes update on the same frame

- **WHEN** an Actor attaches to a character's hand socket (with a secondary attachment chained to it) and a follower `SkeletalMeshComponent` uses `SkeletalPoseMode::FollowActorPose` targeting the same character
- **THEN** Phase C resolves attachment transforms topologically in the same frame via `PreparedTransformUpdates` (falling back to reference pose in edit mode without dirtying USD), and `RenderSceneBridge` drives the follower mesh from the leader's pose snapshot

