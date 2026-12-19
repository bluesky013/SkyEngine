## Why

Aurora currently lights surfaces with direct lights and environment IBL, without transport between scene surfaces. The PC renderer needs dynamic diffuse interreflection, including surfaces outside the camera frustum, without requiring hardware ray tracing.

## What Changes

- Add an opt-in world-space irradiance probe volume with GPU software BVH tracing, distance moments, bounded updates and temporal accumulation.
- Add a fixed-volume VCT comparison path sharing geometry and lighting, with incremental dirty-region voxelization, 4/7-cone sampling and a forced-full-update reference.
- Add an optional VCT-driven irradiance probe cache sharing probe visibility/integration, with accepted budgeted refresh and three-method Sponza comparison.
- Transport one diffuse bounce from dynamic directional, point and spot lights through opaque triangle geometry; retain existing specular IBL.
- Extract unculled geometry and lights only for views requesting GI, preserving exact resource versions and frame ownership.
- Keep the geometry resolver and submission/timing contracts generic; keep GI/Lit semantics, accepted history and incremental GPU geometry in Pipeline.
- Expose validated volume and quality controls through the existing reflected Environment data and component UI.
- Add CPU, shader and Windows Vulkan/DX12 native regression coverage and a reproducible visual acceptance scene.
- First delivery supports static mesh topology with moving rigid transforms and uniform diffuse material parameters. Hardware RT, skinned/deformed GI geometry, textured/emissive bounce, multiple volumes and mobile acceptance remain follow-up work.

## Capabilities

### New Capabilities

None; GI belongs to the existing Aurora domains.

### Modified Capabilities

- `aurora-renderer`: owned unculled geometry extraction and immutable triangle queries.
- `aurora-pipeline`: dynamic diffuse GI volume, visibility, lighting composition, controls and PC acceptance.

## Impact

Existing `Aurora.Core.Static`, `Aurora.Pipeline.Static` and `Aurora.Adaptor.Static`, their tests, shared shader declarations and Aurora resource inventory. Core BVH receives read-only traversal export access. No new module, target, plugin or loading entry is introduced. Existing scenes default to GI disabled. No automatic commit or OpenSpec archive.
