# Tasks: Clean-Slate Animation Subsystem Redesign

## 1. Core Runtime & Authoring Split (`engine/animation/core`)
- [x] 1.1 Remove legacy OOP runtime/graph/plan/stub files, `GraphInstance` wrapper, and top-level `GraphDefinition::entryState` dual-mode.
- [x] 1.2 Implement `AnimationStatus`, `AnimationTypes` (exclusive `END` sentinels), `AnimationMath`, `Skeleton` (`SocketData`, `HumanoidRigMap`, decoupled `boneTopologySignature`/`socketRevision`), `AnimationPose`, `AnimationEvent`, `AnimationClip` + `AnimationSequencePlayer`, and `AnimationCompressedClip` (hierarchical ACL2 with reusable scratch).
- [x] 1.3 Separate `Animation.Authoring.Static` (`core/authoring/`) for `AnimationClipCompressor`, `AutoSkinning` (`RigidPart`/`BoneCapsule`/`GeodesicVoxel`), and `ClipAuthoring`, alongside runtime `rig/IkSolvers`.
- [x] 1.4 Implement Graph v3 (`GraphDefinition` single-`Output` / composable `StateMachine` validator) and split `CompiledProgram.cpp` (lowering to immutable `CompiledAnimationProgram`) from `AnimationWorkspace.cpp` (allocation-free `AnimationInstanceWorkspace` + `AnimationWorkerScratch`), plus `IAnimationPoseQuery` and multi-stage `IAnimationPoseContributor`.

## 2. Assets & Builders (`engine/animation/{assets,builder}`)
- [x] 2.1 Remove all 9 legacy forwarding shim headers and migrate includes in `engine/aurora` and `plugins/softbody`.
- [x] 2.2 Upgrade `SkeletonAsset` v2 (`.skeleton`), `AnimationAsset` v4 (`.anim` JSON source + v4 cooked binary product, dropping legacy binary `.clip` v2/v3), `GraphAsset` v3 (`.graph`), streamlined `SkinRigRecipe` (`.skinrig`), and `SocketAttachmentComponentData`.
- [x] 2.3 Harden `SkeletonBuilder`, `ClipBuilder` (`.anim` + ACL2), and `GraphBuilder` (v3).

## 3. Parallel World Adaptor & Aurora/Sandbox Integration (`engine/animation/adaptor`, `engine/aurora`, `engine/sandbox`)
- [x] 3.1 Split `AnimationWorldSystem.cpp` (Phase A/B/C `ThreadPool` parallel evaluation, `ThreadContext` scratch, `AnimationWorldConfig`, topological `SocketAttachmentResolver`, cached lookup, zero idle `poseRevision` churn) from thin `AnimationWorldHost.cpp` 4-interface facade.
- [x] 3.2 Add `SkeletalPoseMode::FollowActorPose`, `.skymesh` rig tags, `AuroraSkinRigBuilder` (`.skinrig`), and `AuroraMeshBuilder` `aiScene::mAnimations` take import in Aurora, plus crowd descriptor budgets/CLI flags in Sandbox.

## 4. Editor & Consolidated Animation MCP (`engine/animation/editor`, `editor/mcp`)
- [x] 4.1 Consolidate `AnimationEditorExtension`/`AnimationAssetViews`, update `GraphDocument`/`GraphProperties`/`GraphEditor` for unified `StateMachine` authoring, and fix skeleton tree / undo bugs.
- [x] 4.2 Implement UI-free `Animation.Editor.Mcp.Static` exposing 6 Resources and 7 orthogonal Tools (`animation_skeleton`, `animation_skin`, `animation_clip`, `animation_clip_inspect`, `animation_graph`, `animation_scene_edit`, `animation_preview`) registered symmetrically in `AnimationEditorModule`.

## 5. Performance, Code Review & Verification
- [x] 5.1 Profile 100-character crowd and land hot-path optimizations (zero-alloc model matrices & sampling, NLerp fast blend, cached attachment indices, deferred param sync).
- [x] 5.2 Complete full review hardening, streamlining pass, `CMakeSourceOwnership` audit (`test_cmake_source_ownership.py`), full 13-target build, and 11-suite gtest verification.
