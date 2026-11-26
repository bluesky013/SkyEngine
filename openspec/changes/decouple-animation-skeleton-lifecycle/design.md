## Context

This change depends on the implemented contract of `refactor-animation-clip-ownership`. The predecessor supplies Animation.Assets.Static, the stable Animation.GraphAssets metadata entry and an Animation.World-owned Clip provider. Skeleton schema/conversion, the asynchronous source, standalone builder and runtime publication currently remain in Aurora. The main spec explicitly assigns that old runtime assembly ownership, so this change modifies those requirements under their existing identities.

`add-skeletal-animation-workflow` remains the owner of unrelated functional and visual acceptance. The archived runtime-service refactor established valid request/object lifetime guarantees; this change preserves them while moving the owner.

## Goals / Non-Goals

**Goals:**
- Make CPU Skeleton persistence, conversion, standalone cook and provider lifecycle Animation responsibilities.
- Let Animation.World initialize without loading Aurora.Render or a renderer device solely to obtain Skeleton resources.
- Preserve Skin/Mesh geometry and rendering ownership and the existing combined import validation/publication behavior.
- Keep old products, identity, public include paths and request/result lifetime compatible.

**Non-Goals:**
- Removing Aurora's consumer-owned pose interface from Animation integration, changing skinning/palette/lighting algorithms, replacing model importers, renaming public asset IDs, adding another resource DLL, or broad Aurora directory cleanup.

## Decisions

### Persistent owner extends the predecessor

Move SkeletonAssetData, AssetTraits<Skeleton>, field-wise serialization, layout validation and FetchOrCreateSkeletonByAsset to Animation assets. Extend Animation.Assets.Static and Animation.GraphAssets rather than add a second metadata module. The literal asset type remains `AuroraSkeleton`; implementation location does not justify a format or identity migration. The legacy aurora/adaptor/assets/SkeletonAsset.h path forwards to canonical Animation declarations without registering a second handler.

Aurora.Metadata continues to own Mesh, Skin and other renderer assets. Aurora consumers link the Animation asset contract where needed; Aurora.Core.Static remains independent of Animation and Framework assets.

### Provider lifetime belongs to Animation.World

Move the Skeleton source implementation under Animation adaptor. Animation.World initializes the Clip/Skeleton sources and host as one session, with explicit duplicate-owner and partial-initialization failure paths. The host consumes its interfaces, not Aurora implementations. Shutdown withdraws new service acquisition, stops/drains the host and accepted work, then releases session-owned sources. Requests/results retain the actual operations/assets/resources they need after withdrawal.

Aurora runtime assembly only manages rendering. Both direct adaptor initialization and Aurora.Render provider-only startup leave external Skeleton services untouched. Renderer shutdown no longer controls availability of CPU Skeleton resources. Loader-owned code residency and real object ownership remain separate; no per-object DLL code lease is introduced.

### Standalone cook and combined mesh cook remain distinct

Move the .skeleton parser/builder to Animation.Builder and share the same Skeleton validation/product representation with model import. Graph, Clip and standalone Skeleton builders use assets and Framework cook APIs and remain available under supported development configuration with SKY_BUILD_ANIMATION=OFF.

Aurora mesh cook retains the source importer and coordination of the Mesh/Skin/Skeleton candidate. It consumes Animation's persistent Skeleton representation without linking Animation.World. Existing stable generated identities, rig/helper hierarchy, binding/layout checks and atomic candidate validation/publication contract remain unchanged. The move must not split a validated combined cook into independently reported success paths or introduce a second importer.

### Compatibility and switches

Keep the `AuroraSkeleton` type ID, binary version/field ordering, source .skeleton format, layout signatures, generated IDs and legacy public includes. Update module manifests, embedded/static metadata tables, packaging templates and tests together. Asset/metadata declarations must not be filtered by the World integration build option. The retained Animation.GraphAssets module becomes the unique persistent owner for Graph, Clip and Skeleton.

## Risks / Trade-offs

- Duplicate Skeleton handlers across Aurora and Animation -> remove Aurora registration while transferring all consumers to the unique metadata owner.
- A combined cook becomes partially publishable -> preserve the existing candidate validation/publication entry and add a malformed Skeleton regression proving no partial success.
- A provider request loses data at World shutdown -> retain operation/asset ownership and test requests/results across shutdown and module-manager destruction.
- Legacy include paths retain an Aurora implementation link -> use forwarding headers and verify Animation asset/World link graphs without Aurora implementation libraries.
- Static and dynamic hosts disagree on module ordering -> update both forms and validate provider-only startup and metadata-only cook paths.

## Migration Plan

1. Confirm predecessor target/provider contract; do not independently recreate its asset or metadata owner.
2. Move Skeleton persistence and conversion with forwarding headers, remove old Aurora registration, and update consumers.
3. Move the source/session ownership to Animation.World; simplify Aurora runtime assembly and update manifests.
4. Move standalone cook, adapt combined mesh cook to the new asset owner, and preserve combined publication behavior.
5. Concentrate boundary, lifetime, asset/cook and relevant renderer regressions after both migrations. Record real platform coverage and keep unrelated acceptance pending.

Rollback is a coherent source/config rollback after reverting this successor before its predecessor. No product migration or recook is required solely by ownership changes.

## Open Questions

None blocking. Any newly discovered behavior defect remains explicit; migration must not silently change asset format, sampling or renderer behavior to hide it.
