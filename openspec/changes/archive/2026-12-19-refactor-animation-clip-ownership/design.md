> Ownership successor (2026-11-27): [refactor-foundation-content](../refactor-foundation-content/design.md) owns the approved Core/Content consolidation. Historical implementation and validation below remain evidence for the earlier layout; current ownership follows that successor.

## Context

Content currently owns Clip persistence, conversion, source publication, builder and asset views. Animation owns the algorithms, Graph assets, World evaluation and Graph/character editing. `Animation.GraphAssets.Static` is already independent of Aurora, while `Animation.World` currently consumes the Skeleton provider published by Aurora. This change moves the Clip chain only; the existing Skeleton dependency remains visible until the successor change.

The user approved the target/module ownership adjustment and focused directory migration. Existing public include paths and persisted identities must remain compatible. There is no authorization to commit or archive.

## Goals / Non-Goals

**Goals:**
- Give Clip and Graph one persistent implementation target and metadata definition owner in Animation.
- Keep Animation algorithms Core-only, and make offline assets/cook usable independently of World startup.
- Make the World session own Clip provider registration, rollback and withdrawal with explicit errors.
- Leave Content responsible for World cooking.

**Non-Goals:**
- Removing the Aurora Skeleton dependency in this stage, changing animation math or product formats, adding a generic Resources DLL, introducing additional importer capabilities, or completing unrelated skeletal workflow visual acceptance.
- Audio restructuring, Aurora asset directory cleanup, Sample work, or automatic exposure.

## Decisions

### Unified asset target and stable external metadata entry

`Animation.Assets.Static` replaces the narrow Graph implementation target and contains Graph and Clip schema, serialization, validation and conversion. `Animation.GraphAssets` remains the external metadata module, to preserve known loader entry names while broadening its single-owner responsibility. Runtime, builders and editor link the appropriate static implementation and declare the metadata module dependency. Reflection runs only in process definition creation, never in session Init, constructors or repeated editor binding.

An additional Clip metadata DLL would preserve domain fragmentation and duplicate loader wiring, so it is not introduced. Old Content Clip-only registration entry points are removed after every consumer has migrated; forwarding headers do not register types.

### Domain implementation and World session separation

Move the Clip provider implementation under Animation adaptor. `Animation.World::Init` checks publication ownership, creates the provider and host, and publishes services only as a valid session. Partial initialization withdraws only registrations made by that session and leaves unrelated owners untouched. Shutdown stops new requests, unregisters owned services, drains accepted host work and releases source ownership. Outstanding requests/results retain their operation, asset and resource owners independently of registry availability; process-resident DLL code does not replace object ownership.

No Resources DLL or extra global metadata registry is added. The existing consumer interfaces stay in Animation and cross-DLL registries keep their Environment-backed singleton identity.

### Build boundaries and switch semantics

`Animation` remains the algorithm owner with Core and optional ACL dependencies. `Animation.Assets.Static` and `Animation.GraphAssets` are configured independently of `SKY_BUILD_ANIMATION`; that option selects World integration and its dependent editor functionality. Development Graph/Clip builders depend on Animation assets and Framework cook APIs, not Animation.World. Builder availability is controlled by the existing development/platform configuration rather than the World switch.

At the end of this stage, Animation.World may still require Aurora's published Skeleton provider, and renderer-facing pose contracts remain consumer-owned Aurora interfaces. The successor `decouple-animation-skeleton-lifecycle` owns removal of the Skeleton lifecycle dependency.

### Content and editor scope

Content retains WorldBuilder and the required builder module/target. Clip builder and Clip asset views move to Animation builder/editor; obsolete Content metadata/runtime/view targets are removed only when they no longer own functionality. Editor features continue to consume Sandbox framework, actions and reflected controls, and remain outside runtime dependencies.

Animation.Editor records successful initialization per module instance before allowing view cleanup. The Clip summary provider address is shared by sessions using the same resident DLL, so that address alone cannot prove the failed instance registered it. A conflicting session must leave active document and summary registrations intact; retry after the owner stops must reuse the existing metadata definitions.

### Compatibility and source ownership

Preserve Clip asset type IDs, reflection names, source extensions, versions, channel data, duration semantics and public includes. Legacy `content/...` public includes forward to the canonical Animation declarations where compatibility is needed; they must not duplicate schema, functions or compilation ownership. Each production translation unit has one owner. Build-target renaming is updated atomically with all in-repository consumers; persistent module name `Animation.GraphAssets` stays stable.

## Risks / Trade-offs

- Metadata registered by both old and new modules -> remove old registration and update manifests in the same migration; test mixed runtime/cook loading.
- World option disables assets used by cook -> test an OFF configuration and independent development builder loading.
- Partial module initialization leaks publication -> test conflicting owners, rollback, repeated sessions and retained requests.
- Header compatibility accidentally pulls Content back into Animation -> compatibility headers only forward; dependency checks inspect actual includes and link graph.
- Active `add-skeletal-animation-workflow` deltas still describe old ownership -> this change explicitly owns the successor seam; synchronize stale current references during implementation without claiming that workflow's unfinished functional acceptance is complete.

## Migration Plan

1. Establish the unified assets target and move Clip persistence/conversion with compatibility headers.
2. Transfer metadata ownership and provider lifecycle, then update all manifests and initialization owners.
3. Move Clip builder/editor integration and focused tests; leave Content WorldBuilder.
4. Remove obsolete Clip-only Content targets and wiring after reference scans.
5. Complete the successor Skeleton migration, then run concentrated validation for both changes. Intermediate compile checks are allowed when needed; do not run full suites after each edit.

Rollback is a coherent source/config rollback of this change before publishing a commit. No data migration or product recook is required solely by this restructuring.

Existing custom project manifests must replace `Content.Metadata` with `Animation.GraphAssets`, remove `Content.Module`, and enable `Animation.World` only when they need animation simulation. `Content.Views` is replaced by the optional `Animation.Editor` integration. `Content.Builder.Module` remains available for World cook; Clip/Graph and, after the successor change, standalone Skeleton cook use `Animation.Builder`. Shipped engine manifests and the project template are updated together; existing user projects are not rewritten automatically. C++ consumers link `Animation.Assets.Static` for persistence or `Animation.World.Static` for provider integration instead of the retired `Content.Adaptor` target; legacy public include paths remain valid through forwarding headers.

## Open Questions

None blocking. Exact retained compatibility headers and obsolete target removal are determined by current caller inventory, while the approved ownership and compatibility contract stay fixed.
