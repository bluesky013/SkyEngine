## Why

Skeleton persistence, standalone cooking and source publication currently sit in Aurora even though the data and consumers belong to Animation. Animation therefore needs Aurora lifecycle assembly for CPU asset evaluation. After Clip ownership is unified, moving Skeleton completes the domain boundary while preserving Aurora's mesh and skin responsibilities.

## What Changes

- Depend on the implemented Clip ownership contract in `refactor-animation-clip-ownership`; extend its `Animation.Assets.Static` and `Animation.GraphAssets` metadata owner with Skeleton schema, serialization and conversion.
- Move the Skeleton source and its Init/Shutdown registration to `Animation.World`, alongside the Clip source. Remove Skeleton source management from Aurora runtime assembly; do not create a Resources DLL.
- Move the standalone `.skeleton` builder to Animation. Development Graph, Clip and Skeleton cooking stays available when Animation World integration is disabled.
- Keep Mesh, Skin, inverse bind data, renderer components and GPU palettes in Aurora. Mesh import continues to coordinate its existing joint Mesh/Skin/Skeleton cook candidate and publication contract through the Animation asset representation.
- Preserve the `AuroraSkeleton` asset type ID, binary/source formats, layout signatures, generated identities and old public include paths through compatibility headers.
- Preserve request/result ownership across service withdrawal and renderer behavior; remove implementation/lifecycle coupling without changing physical lighting or animation evaluation.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `animation`: own persistent Skeleton data, conversion and provider lifetime.
- `aurora-renderer`: replace Skeleton bridge/runtime ownership while retaining independent renderer lifecycle.
- `aurora-resources`: clarify that Skeleton persistence belongs to Animation while mesh-side Skin and GPU data remain Aurora responsibilities.
- `asset-cook`: move standalone Skeleton cooking while preserving the combined mesh import validation/publication contract.
- `modules`: extend the same unique Animation metadata owner to Skeleton, independent of renderer startup.

## Impact

Affected code includes Animation assets/adaptor/builder and module assembly, Aurora Skeleton asset/source/runtime/cook consumers, host/module manifests, compatibility headers and focused tests. Aurora core and RHI ownership remain unchanged. This is a structural and lifecycle change, not a new rendering or animation feature.

Status: implementation and concentrated Windows validation complete; see validation.md. The predecessor `refactor-animation-clip-ownership` is implemented and remains a separate active change. This change supersedes the Skeleton ownership portion of the current `aurora-renderer` contract; `add-skeletal-animation-workflow` keeps its unrelated feature/visual acceptance. Neither change is committed or archived.
