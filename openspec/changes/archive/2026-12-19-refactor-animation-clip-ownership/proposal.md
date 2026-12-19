> Ownership successor (2026-11-27): [refactor-foundation-content](../refactor-foundation-content/design.md) owns the approved Core/Content consolidation. Historical implementation and validation below remain evidence for the earlier layout; current ownership follows that successor.

## Why

Clip assets, conversion, providers, cook and editor integration currently belong to Content while Graph and animation evaluation belong to Animation. This splits one domain across unrelated implementation owners and forces Content runtime loading to supply a Clip provider. The approved restructuring moves the Clip chain into Animation without changing playback or asset formats.

## What Changes

- Move Clip schema, serialization, source conversion, runtime source, builder and editor integration from Content to the corresponding Animation assets/adaptor/builder/editor owners. Content retains WorldBuilder and its required module entry.
- Consolidate Clip and Graph persistent implementations into `Animation.Assets.Static`; retain `Animation.GraphAssets` as the existing external metadata module name and unique owner. Remove obsolete Content Clip-only targets/entries after consumers migrate.
- Publish and withdraw the Clip provider through the `Animation.World` session; do not add an Animation.Resources DLL.
- Keep public include compatibility, asset IDs, reflection identities, product versions, source formats and runtime behavior unchanged.
- Make asset implementations, metadata and development Graph/Clip builders available independently of the `SKY_BUILD_ANIMATION` World integration switch.
- Keep Skeleton in its current Aurora owner during this stage. The existing Aurora dependency is removed only by the separately scoped successor `decouple-animation-skeleton-lifecycle`.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `assets`: replace Content ownership of Clip persistence with the unified Animation asset owner; retain World cooking in Content.
- `modules`: move Clip metadata and runtime service publication to their Animation owners while preserving one process metadata definition.
- `build`: separate asset/cook availability from the Animation World option and preserve one production source owner.
- `animation`: define the complete Clip chain and its compatible provider session boundary.

## Impact

Affected paths are `engine/content`, `engine/animation`, their consumers, host/module manifests, project templates and focused tests. Public includes may use forwarding headers for source compatibility; no duplicate definitions or implementation compilation is allowed.

Status: implementation and concentrated Windows validation complete; see validation.md. Not committed or archived. This change owns Clip responsibility migration. `add-skeletal-animation-workflow` retains unfinished functional/visual acceptance; its historical Content ownership is superseded only for this migration. No commit, archive, Sample changes or automatic-exposure changes are authorized by this change.
