## Why

The independently consumable Weather contracts in add-weather-system are ready, but scenes have no Weather environment presentation. Static authoring must work without a simulation session, and future renderer refactors must not affect simulation or save data.

## What Changes

- Add engine-owned Weather render and render-adaptor targets for authored gradient sky, procedural 2D cloud layer and analytic height fog.
- Add reflected environment authoring and a World component that freezes per-view inputs through the existing scene-source registry.
- Extend existing Aurora scene contracts with sampled-depth requirements and a read-only analytic medium input; no new Aurora target or Weather dependency enters Aurora.
- Apply the same medium to existing transparent Particle sprites at their fragment positions, preserving blend-mode semantics.
- Verify numerical, ownership, shader and native Vulkan/DX12 behavior. Atmosphere LUTs, volumetric effects, dynamic IBL and weather-driven precipitation remain later stages.

## Capabilities

### New Capabilities
None; reuse the canonical domains established by the current changes.

### Modified Capabilities
- `weather`: Static environment authoring, frozen inputs and render lifecycle independent of simulation.
- `aurora-pipeline`: Explicit sampled scene depth and per-view analytic medium sharing.
- `particle`: Medium-aware transparent sprite composition.

## Impact

New implementation stays in engine/weather/render and engine/weather/adaptor/render. Shared physical authoring and reflection use Weather.Interface/Weather.Metadata. Aurora changes stay in existing core/pipeline targets; Particle changes stay in its existing render target. No plugin, source relocation, commit or archive.
