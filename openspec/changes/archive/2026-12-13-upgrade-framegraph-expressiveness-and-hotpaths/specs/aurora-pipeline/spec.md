## ADDED Requirements

### Requirement: Cached per-shader material reflection and hoisted pass-invariant draw groups

`SceneRenderFeature` SHALL cache immutable per-shader material reflection slices and resolved parameter lookup indices instead of deep-copying `ShaderReflection` on every draw call, and SHALL pre-materialize pass-invariant binding groups (`global`, `pass`, `lighting`, `environment`, `gi`) once per compatible pass instead of re-materializing them inside per-draw loops. `SceneExtensionContext::ValidateAttachments` SHALL inspect all color attachments in MRT passes.

#### Scenario: Multi-draw scene reuses cached reflection slice and pass-invariant groups
- **WHEN** `SceneRenderFeature` binds opaque, shadow, and TSAA motion passes across multiple draws sharing shaders and pass-level uniforms
- **THEN** material reflection slicing reuses cached per-shader metadata, pass-invariant groups are materialized once per pass, and rendered output matches prior behavior identically

### Requirement: Per-frame skinning upload deduplication

`SceneRenderFeature` and `SceneTsaaRenderer` SHALL deduplicate `Upload()` calls for identical `const RenderSkinningData*` palettes within a frame so opaque, shadow, TSAA motion, and overlay-depth passes reuse a single uploaded `RasterBufferRange` per unique palette.

#### Scenario: Skinned entity rendered across opaque, shadow, and TSAA motion passes
- **WHEN** a skinned mesh is drawn in opaque, directional shadow, and TSAA motion passes during the same frame
- **THEN** its bone matrix palette is uploaded once into the shared upload buffer and reused across all consuming passes with identical rendered output

### Requirement: Single-pass MRT, read-only depth, and ClearImagePass adoption in scene renderers

`SceneTsaaRenderer::Resolve` SHALL render history color and history linear depth in a single 2-RT MRT pass (`SV_Target0` + `SV_Target1`), `SceneGiRenderer::BuildProbes` SHALL render octahedral irradiance and visibility moments in a single 2-RT MRT pass, and `EnvironmentRenderFeature::Build` SHALL render reduced-resolution volumetric transmittance and scattering in a single 2-RT MRT pass. `SceneTsaaRenderer::Motion` and `ParticleRenderFeature::Build` SHALL bind scene depth with `readOnly = true`. `SceneRenderFeature` and `SceneEnvironmentRenderer` SHALL replace zero-draw clear-only raster passes (TSAA reactive clear, fallback shadow clear, inactive LUT clears, and missing IBL clears) with `ClearImagePass`.

#### Scenario: Single-pass MRT TSAA resolve, GI probes, and reduced weather integration
- **WHEN** TSAA resolve, GI probe integration, and reduced-resolution physical weather execute on Vulkan Dynamic Rendering, Vulkan RenderPass, and DX12
- **THEN** each executes as a single 2-RT MRT pass producing readback results within existing parity tolerances and zero GPU validation errors
