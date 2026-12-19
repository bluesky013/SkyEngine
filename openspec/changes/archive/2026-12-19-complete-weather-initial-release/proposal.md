## Why

The user selected a runnable initial release: sky, atmosphere, height fog, volumetric fog/clouds, precipitation and day-cycle lighting, verified on the existing Windows backends. W1/E1/W2a/W2b already supply independent simulation, static rendering and scene-emitter controls; the remaining visual paths must now be connected and tested.

## What Changes

- Add opaque Particle view identities, independent camera-relative emitter storage, bounded spawn regions and output filtering.
- Add pure celestial evaluation and an explicit scene-light override bridge without mutating authored light/transform data.
- Add physical atmospheric and cloud multiple scattering, height/volumetric fog and cloud transport, with bounded samples and the same transport for Particle transparency.
- Add photometric surface lighting, dynamic sky IBL, fixed EV100 exposure and calibrated display transforms; align height-fog inputs and composition with the UE reference scene.
- Cache invariant atmosphere/cloud LUTs and DFG in Aurora, share packet-scoped World evaluation, and decode shader parameters through one named access layer without coupling Weather core to rendering.
- Centralize domain/consumer limits and exported medium layout, inject host shader resources, and validate renderer-owned quality with independent lookup and transport-resolution policies.
- Validate component edits and JSON/cook atomically, preserve optional numeric bounds and editor history, and include Weather in shared project shader discovery and development/shipping staging.
- Complete template startup declarations, reconcile unpublished asset-cache candidates against locked manifests, reject component removal that breaks surviving bindings, preserve image content state across graphs and complete valid controls independently of rejected time advancement.
- Add opt-in actual-World GPU pass profiling and paired native motion/update measurements; compare the UE default scene and a separately calibrated physical-input copy with explicit quality and timing limits.
- Retain static/analytic modes and reflected authoring, add native numerical/isolation/occlusion validation and document actual supported limits.

## Capabilities

### New Capabilities
None.

### Modified Capabilities
- `weather`: Runnable initial visual release and explicit quality limits.
- `particle`: Camera-relative per-view simulation and scoped presentation.
- `aurora-pipeline`: Generic validated medium transport and explicit directional light input overrides.
- `world`: Opt-in reflected enum bounds and explicit defaults for newly introduced persisted lighting fields.
- `assets`: Reconcile unpublished cache candidates against authoritative directory planning snapshots before catalog publication.

## Impact

Continues the four active Weather changes and add-particle-system. Uses existing engine targets and module owners, no plugin or directory relocation. The current renderer combines bounded direct integration, renderer-owned lighting LUTs and reduced-resolution transport with depth-aware reconstruction. Physical light units and Weather core dependencies remain unchanged. Temporal history/froxel tiers, regional gameplay and Weather-state replication remain separate extensions. Recorded UE comparisons establish measured costs, visible differences and the next optimization priorities; they do not certify performance or visual parity. The desktop interaction walkthrough and source-cook compatibility checks are complete. Post-rebase repairs, atomic authoring and project delivery, shared contracts, renderer quality and independent review corrections in task sections 13-18 pass focused validation. All 80 initial-release tasks are complete. At the user's request, the local Sample project is excluded from submission; regression fixtures generate their own inputs. Automatic exposure remains a separate planned change; commit and archive are explicitly deferred by the user and still require confirmation.
