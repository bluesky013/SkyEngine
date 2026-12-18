# Proposal: Clean-Slate Animation Subsystem Redesign

## Why

The prior `engine/animation` stack carried three overlapping graph/runtime systems (legacy OOP `AnimNode`/`Animation`/`SkeletonAnimation`/`AnimStateMachine`, test-only `AnimationPlanRuntime`, and `GraphDefinition` v2 / `GraphInstance`), legacy dual-mode top-level state machines, unwired ACL2 compression, binary-only `.clip` v2/v3 source files, 9 cross-domain forwarding shims, single-threaded world evaluation with double pose-contributor calls and idle `poseRevision` churn, zero bone/socket attachment or multi-part follower pose sharing, and no MCP authoring surface.

Following the clean-slate standard established by `engine/particle`, we unify `engine/animation` around one data-oriented, parallel-capable, reflection-and-MCP-first architecture with zero legacy runtime/source compatibility baggage.

## What Changes

- **Remove Redundant & Legacy Code**:
  - Delete all legacy OOP runtime/graph/plan/stub classes (`Animation`, `SkeletonAnimation`, `AnimationController`, `AnimationCondition`, `AnimationChannel`, `AnimationNodeChannel`, `AnimationInput`, `AnimationUtils`, `AnimationConfigs`, `AnimationTrackData`, `AnimNode`, `AnimationClipNode`, `PoseBlendNode`, `AnimStateMachine`, `AnimationPlan`, `AnimationPlanRuntime`, `MotionDatabase`, `MotionMacher`) and the zero-production-caller `GraphInstance` wrapper.
  - Drop legacy top-level state machine dual-mode (`GraphDefinition::entryState` / `ownerMachine == Uuid{}`): every executable graph has one root `Output` node, and every `GraphState` belongs to a composable `StateMachine` node.
  - Drop legacy binary `.clip` v2/v3 source codec (`SaveBinarySource`/`LoadBinarySource` and `.clip` builder registration); standardize strictly on human/AI-readable `.anim` JSON sources and v4 cooked binary products.
  - Remove all 9 legacy `aurora/adaptor/*` and `content/*` forwarding shim headers and consolidate `ContentEditorExtension`/`ClipAssetViews` into `sky::animation::editor`.
- **Unified Runtime & Offline Authoring Core (`engine/animation/core`)**:
  - Split `Animation` (runtime Core + optional ACL2 decompression) from `Animation.Authoring.Static` (`core/authoring/`, offline ACL2 compressor, `AutoSkinning`, `ClipAuthoring`).
  - Extend `Skeleton` with `SocketData` (`socketRevision` decoupled from `boneTopologySignature`) and `HumanoidRigMap`; unify `AnimationClip` (SoA TRS + float curves + events + `ExtractRootDelta` + hierarchical ACL2 with reusable scratch); add `IkSolvers` (`TwoBoneIK`, `LookAt`, `FABRIK`, `ApplyFootPlantLock`).
  - Implement Graph v3 (`GraphDefinition` -> immutable `CompiledAnimationProgram` + preallocated `AnimationInstanceWorkspace` + per-worker `AnimationWorkerScratch`) with `Bool`/`Int`/`Float`/`Trigger`/`Vec3` parameters, `BoneMask`, `BlendSpace1D`/`2D`, `LayeredBoneBlend`, `AdditiveBlend`, `SaveCachedPose`/`UseCachedPose`, `Slot`, `ModifyBone`, IK nodes, composable/nested `StateMachine`s, `AnyState`, `Inertialization`, and `SyncGroup`s.
  - Add `IAnimationPoseQuery` and multi-stage `IAnimationPoseContributor` (`PreIK`/`IK`/`PostIK`/`PhysicsSecondary`/`FinalOverride` with `MainThreadOnly`/`WorkerThreadSafe` contracts).
- **Assets, Builders, Parallel World Adaptor & Aurora/Sandbox Integration**:
  - Upgrade `SkeletonAsset` v2 (`.skeleton`), `AnimationAsset` v4 (`.anim` + ACL2 + per-asset caching), `GraphAsset` v3 (`.graph`), `SkinRigRecipe` (`.skinrig`), and `SocketAttachmentComponentData`.
  - Split `AnimationWorldHost` into `AnimationWorldSystem` (Phase A snapshot + Phase B adaptive `ThreadPool` parallel evaluation with `ThreadContext` scratch + Phase C deterministic UUID-sorted commit, topological `SocketAttachmentResolver`, zero idle `poseRevision` churn) and thin 4-interface host facade.
  - Add `SkeletalPoseMode::FollowActorPose` in Aurora, `.skymesh` rig tags + `AuroraSkinRigBuilder` (`.skinrig`) + glTF/FBX `aiScene::mAnimations` take import in `Aurora.Cook`, and high-density crowd descriptor budgets/CLI flags in Sandbox.
- **Editor & Consolidated Animation MCP (`engine/animation/editor` + `editor/mcp`)**:
  - Update `GraphDocument`/`GraphProperties`/`GraphEditor` for the unified `StateMachine` model and fix skeleton tree / undo-stack bugs.
  - Add UI-free `Animation.Editor.Mcp.Static` registered symmetrically on `McpRegistry::Get()`, exposing 6 read-only `sky://animation/...` Resources and 7 orthogonal Tools (`animation_skeleton`, `animation_skin`, `animation_clip`, `animation_clip_inspect`, `animation_graph`, `animation_scene_edit`, `animation_preview`).

## Non-Goals

- No backward compatibility for removed legacy OOP runtime classes, `GraphInstance`, top-level `GraphDefinition::entryState`, or binary `.clip` v2/v3 source files.

## Impact

- `engine/animation/{core,assets,adaptor,builder,editor}` (clean-slate redesign + `editor/mcp`)
- `engine/aurora/{adaptor,cook,editor}` (shim cleanup, `FollowActorPose`, `.skymesh` rig tags, `.skinrig` builder, animation take import)
- `engine/sandbox/{module,render}` (crowd descriptor budgets + `--aurora-*-descriptors` / `--aurora-descriptor-sets` overrides)
- `plugins/softbody` (shim cleanup + `IAnimationPoseContributor` defaults)
