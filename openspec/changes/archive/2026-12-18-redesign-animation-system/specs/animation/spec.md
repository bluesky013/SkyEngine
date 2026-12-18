## ADDED Requirements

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

`SocketAttachmentComponent` SHALL bind child or referenced Actors to a target Actor's `Socket` or `Bone` with `localOffset` and `SocketScaleRule`, resolved in acyclic topological order (covering socket targets and transform ancestors) during Phase C and committed via `PreparedTransformUpdates` without dirtying edit-mode USD opinions. `IAnimationPoseQuery` SHALL expose evaluated bone/socket transforms to non-renderer consumers, and `SkeletalMeshComponent` SHALL support `SkeletalPoseMode::FollowActorPose` with `poseTargetActor` to share a leader Actor's evaluated pose across multi-part follower meshes.

#### Scenario: Chained socket attachments and follower armor meshes update on the same frame

- **WHEN** an Actor attaches to a character's hand socket (with a secondary attachment chained to it) and a follower `SkeletalMeshComponent` uses `SkeletalPoseMode::FollowActorPose` targeting the same character
- **THEN** Phase C resolves attachment transforms topologically in the same frame via `PreparedTransformUpdates` (falling back to reference pose in edit mode without dirtying USD), and `RenderSceneBridge` drives the follower mesh from the leader's pose snapshot

## REMOVED Requirements

### Requirement: Runtime animation module boundary
**Reason**: Replaced by the clean-slate unified animation subsystem requirements.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Animation instance lifecycle
**Reason**: Replaced by the clean-slate unified animation subsystem requirements.
**Migration**: Use `CompiledAnimationProgram` + `AnimationInstanceWorkspace` and `AnimationWorldHost`.

### Requirement: Named animation parameters
**Reason**: Superseded by Graph v3 typed parameters (`Bool`/`Int`/`Float`/`Trigger`/`Vec3`).
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Node graph and layer weighting
**Reason**: Legacy OOP node graph stack removed.
**Migration**: Use Graph v3 `Blend2`/`LayeredBoneBlend`/`AdditiveBlend`/`BoneMask`.

### Requirement: Skeleton model
**Reason**: Superseded by `Skeleton` with sockets, `HumanoidRigMap`, and decoupled `boneTopologySignature`/`socketRevision`.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Pose representation
**Reason**: Superseded by unified `AnimPose` specification.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Clip channel data
**Reason**: Superseded by unified `AnimationClip` SoA TRS + float curves + events specification.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Channel sampling applies position, rotation, and scale
**Reason**: Consolidated into unified `AnimationClip` requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Sequence playback timing
**Reason**: Consolidated into unified `AnimationClip` / `AnimationSequencePlayer` requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Clip duration reflects key times
**Reason**: Consolidated into unified `AnimationClip` requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Pose blending uses the source pose
**Reason**: Legacy OOP `PoseBlendNode` removed.
**Migration**: Use Graph v3 blend nodes.

### Requirement: Pose blend nodes are weight-driven
**Reason**: Legacy OOP `PoseBlendNode` removed.
**Migration**: Use Graph v3 blend nodes.

### Requirement: Animation state machine
**Reason**: Legacy OOP `AnimStateMachine` and top-level `GraphDefinition::entryState` removed.
**Migration**: Use Graph v3 composable `StateMachine` nodes.

### Requirement: Clip node playback control
**Reason**: Legacy OOP `AnimationClipNode` removed.
**Migration**: Use Graph v3 `Clip` nodes and `AnimationInstanceWorkspace`.

### Requirement: Root-motion evaluation is non-destructive
**Reason**: Consolidated into unified `AnimationClip::ExtractRootDelta` and Graph v3 execution requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Renderer-neutral pose output
**Reason**: Consolidated into `ISkeletalPoseSource` and `IAnimationPoseQuery` requirements.
**Migration**: Use `Deterministic Parallel World Evaluation & Multi-Stage Pose Contributors` and `Rigid Socket Attachments & Multi-Part Follower Pose Sharing`.

### Requirement: Animation asset builder
**Reason**: Superseded by unified `.skeleton`/`.anim`/`.graph`/`.skinrig` pipeline.
**Migration**: Use `Unified .skeleton/.anim/.graph/.skinrig Asset & Cook Pipeline`.

### Requirement: Cook-time curve compression
**Reason**: Consolidated into unified `.anim` + hierarchical ACL2 pipeline.
**Migration**: Use `Unified .skeleton/.anim/.graph/.skinrig Asset & Cook Pipeline`.

### Requirement: Runtime decompression
**Reason**: Consolidated into unified `AnimationClip` + reusable decompression scratch requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: ACL2 third-party dependency
**Reason**: Consolidated into core runtime/authoring split requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Animation asset versioning and compression metadata
**Reason**: Superseded by `SkeletonAsset` v2, `AnimationAsset` v4, and `GraphAsset` v3.
**Migration**: Use `Unified .skeleton/.anim/.graph/.skinrig Asset & Cook Pipeline`.

### Requirement: Data-oriented evaluation plan
**Reason**: Legacy test-only `AnimationPlan`/`AnimationPlanRuntime` removed.
**Migration**: Use `CompiledAnimationProgram` + `AnimationInstanceWorkspace`.

### Requirement: Control plane and data plane separation
**Reason**: Superseded by `CompiledAnimationProgram` / `AnimationInstanceWorkspace` / `AnimationWorldSystem` Phase A/B/C.
**Migration**: Use `Deterministic Parallel World Evaluation & Multi-Stage Pose Contributors`.

### Requirement: Allocation-free evaluation
**Reason**: Consolidated into Graph v3 `AnimationInstanceWorkspace` + `AnimationWorkerScratch` requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Index-based bone and channel resolution
**Reason**: Consolidated into `CompiledAnimationProgram` and `AnimationClip` binding requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Structure-of-arrays keyframe layout
**Reason**: Consolidated into unified `AnimationClip` requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Pointer-free serializable graph data
**Reason**: Consolidated into Graph v3 `GraphDefinition` requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Graph compilation and validation
**Reason**: Consolidated into Graph v3 compilation requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Authoring API preserved
**Reason**: Legacy OOP authoring API intentionally removed in clean-slate redesign.
**Migration**: Use `GraphDefinition` v3, `ClipAuthoring`, and `Animation.Editor.Mcp.Static`.

### Requirement: Plan supports bone masking
**Reason**: Legacy `AnimationPlan` removed; bone masks are first-class in Graph v3.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Plan exposes the consumed root-motion delta
**Reason**: Legacy `AnimationPlan` removed; root-motion delta is exposed by `AnimationInstanceWorkspace`.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Plan blend weights are runtime-driven
**Reason**: Legacy `AnimationPlan` removed; Graph v3 parameters drive runtime blend weights.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Plan supports additive blending
**Reason**: Legacy `AnimationPlan` removed; Graph v3 provides `AdditiveBlend`.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Layer weight semantics
**Reason**: Legacy OOP layer weights removed; Graph v3 provides `LayeredBoneBlend` with named `BoneMask`s.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Node lowering extension point
**Reason**: Legacy `AnimationPlan` lowering removed in favor of Graph v3 `CompiledProgram`.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Inactive state operations are skipped
**Reason**: Consolidated into Graph v3 `StateMachine` evaluation in `AnimationWorkspace`.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Comparative performance benchmark
**Reason**: Legacy OOP vs `AnimationPlan` comparison is obsolete after OOP removal.
**Migration**: Profile `AnimationWorldSystem` parallel vs serial execution directly.

### Requirement: ACL2 third-party packaging
**Reason**: Consolidated into core runtime/authoring split requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Optional ACL dependency
**Reason**: Consolidated into core runtime/authoring split requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Cook-time clip compression API
**Reason**: Consolidated into `Animation.Authoring.Static` (`AnimationClipCompressor`) requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Runtime decompression path
**Reason**: Consolidated into `AnimationCompressedClip` reusable scratch requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Runtime animation data construction reports validation failures
**Reason**: Consolidated into strict `AnimationStatus` validation across `Skeleton`, `AnimationClip`, and `GraphDefinition`.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Sampling restores unanimated reference channels
**Reason**: Consolidated into `AnimationClip` sampling and `AnimPose` requirement.
**Migration**: Use `Unified Core Runtime, Offline Authoring Split & Graph v3 Execution`.

### Requirement: Physics deformation composes through the pose owner
**Reason**: Superseded by multi-stage `IAnimationPoseContributor` (`PhysicsSecondary` stage) requirement.
**Migration**: Use `Deterministic Parallel World Evaluation & Multi-Stage Pose Contributors`.
