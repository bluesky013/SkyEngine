# Design: Clean-Slate Animation Subsystem Redesign

## Architecture & Module Boundaries

Strict bottom-up ownership obeying `AGENTS.md` (no `engine` -> `plugin` links; no reverse links from runtime to authoring/builder/editor):

- **`engine/animation/core`**:
  - **`Animation` (`STATIC`, Runtime)**: Links `Core` + optional ACL2 **decompression** only.
    - Foundation: `AnimationStatus`, `AnimationTypes` (exclusive `END` sentinels), `AnimationMath`.
    - Data & Solvers: `Skeleton` (`SocketData`, `HumanoidRigMap`, decoupled `boneTopologySignature` / `socketRevision`), `AnimationEvent`, `AnimationPose` (zero-alloc model matrices, NLerp blend, masked/layered/additive blend), `AnimationCompressedClip` (reusable scratch), `AnimationClip` + `AnimationSequencePlayer`, `rig/IkSolvers`.
    - Graph v3: `GraphDefinition` (pure data + validator: single root `Output` node, all `GraphState`s owned by composable `StateMachine` nodes) -> `CompiledProgram.cpp` (lowering to immutable `CompiledAnimationProgram`) + `AnimationWorkspace.cpp` (allocation-free `AnimationInstanceWorkspace` + `AnimationWorkerScratch`).
    - Interfaces: `IAnimationClipSource`, `IAnimationSkeletonSource`, `IAnimationInstanceControl`, `IAnimationPoseQuery`, `IAnimationPoseContributor`.
  - **`Animation.Authoring.Static` (`STATIC`, Offline/Cook/MCP)**: Lives under `core/authoring/` and links `Animation` + `Core` + optional ACL2 **compressor**. Houses `AnimationClipCompressor`, `AutoSkinning` (`RigidPart`, `BoneCapsule`, `GeodesicVoxel`), and `ClipAuthoring` so runtime targets never link offline rigging or compression code.
- **`engine/animation/assets` (`Animation.Assets.Static` + `Animation.GraphAssets`)**: Sole metadata/handler owner (`GraphAssetsModule::RegisterMeta()`). Houses `SkeletonAsset` v2 (`.skeleton`), `AnimationAsset` v4 (`.anim` JSON source + v4 cooked binary product), `GraphAsset` v3 (`.graph`), `SkinRigRecipe` (`.skinrig`), `AnimationComponentData`, and `SocketAttachmentComponentData`.
- **`engine/animation/adaptor` (`Animation.World.Static` + `Animation.World`)**: Links `Animation.Assets.Static`, `Framework`, `Aurora.Renderer.Interface` (never `Animation.Authoring.Static`).
  - `AnimationWorldSystem.cpp`: Phase A/B/C scheduling (`AnimationEvalScheduler` over `Core::ThreadPool` + `ThreadContext` scratch), async asset polling, `SocketAttachmentResolver` (`PreparedTransformUpdates` with cached bone/socket indices), and deterministic UUID-sorted commit.
  - `AnimationWorldHost.cpp`: Thin 4-interface host facade (`ISkeletalPoseSource`, `IAnimationPoseQuery`, `IAnimationInstanceControl`, `IAnimationPoseContributionRegistry`), paired with `ISkeletalRigSource` in `AnimationSkeletonSource.cpp` so Aurora runtime/adaptor targets stay zero-dependency on `Animation`.
- **`engine/animation/builder` (`Animation.Builder.Static` + `Animation.Builder`)**: Links `Animation.Authoring.Static`, `Animation.Assets.Static`, `Framework`. Provides `SkeletonBuilder` (`.skeleton`), `ClipBuilder` (`.anim` -> ACL2 v4 product), and `GraphBuilder` (`.graph` v3).
- **`engine/aurora/cook`**: Consumes `Animation.Authoring.Static` and `Animation.Assets.Static` for `.skymesh` optional `rig`/`skinning`, `AuroraSkinRigBuilder` (`.skinrig` -> `AuroraMesh` + `AuroraSkin` + optional `AuroraSkeleton`), and `AuroraMeshBuilder` (`aiScene::mAnimations` take import).
- **`engine/animation/editor` (`Animation.Editor.Static` + `Animation.Editor.Mcp.Static` + `Animation.Editor`)**:
  - `Animation.Editor.Static` (UI) and `Animation.Editor.Mcp.Static` (`PIC ON`, UI-free) are sibling targets that never link each other or `Animation.World.Static`.
  - `Animation.Editor.Mcp.Static` registers symmetrically on `McpRegistry::Get()` from `AnimationEditorModule` and exposes 6 read-only `sky://animation/...` Resources and 7 orthogonal Tools (`animation_skeleton`, `animation_skin`, `animation_clip`, `animation_clip_inspect`, `animation_graph`, `animation_scene_edit`, `animation_preview`).

## Parallel Execution Model

1. **Phase A (Main Thread Snapshot)**: Reconcile bindings, poll async requests, pin immutable `CounterPtr` leases (`Skeleton`, `Clip`, `CompiledAnimationProgram`), sync changed parameter overrides, apply URO/LOD policy, emit immutable `AnimEvalJob[]`.
2. **Phase B (Parallel Worker Evaluation)**: Governed by `AnimationWorldConfig` (`parallelEval`, `serialThreshold`, `itemsPerChunk`). When active count exceeds `serialThreshold` (default 4) and `parallelEval` is true, dispatch chunked jobs onto `Core::ThreadPool` (`ScheduleBatch` + `WaitIdle`). Workers use `ThreadContext`-owned `AnimationWorkerScratch` (16-byte aligned ACL context + pose scratch) and write solely to their target `AnimationInstanceWorkspace` (zero heap allocation, zero locks, zero `World`/`AssetManager` calls). `WorkerThreadSafe` contributors preceding the first `MainThreadOnly` contributor run inline on workers.
3. **Phase C (Deterministic Main-Thread Commit)**: Run remaining contributors in strict `PoseContributionStage` order, freeze `poseRevision` (no bump when paused/unchanged), propagate `SocketAttachmentComponent` chains topologically via `PreparedTransformUpdates` (preserving edit-mode USD cleanliness), and dispatch collected `AnimationEvent`s sorted by Actor UUID.
4. **Teardown Safety**: World reset, simulation stop, actor detach, hot-reload, or module shutdown drains in-flight jobs and clears query bindings before mutating or releasing workspaces.

## Error Handling & Invariants

- Zero `throw`, zero `try/catch`, zero `dynamic_cast`; all contiguous enums define exclusive `END` sentinels checked before casting.
- All MCP tools pre-validate schemas, budgets, writable mounts, and scene editability before disk writes; `animation_scene_edit` commits `skeletalMesh`, `animation`, and `attachment` updates through `SceneDocument` + one `CommandService` undo transaction with local rollback on error.
