## ADDED Requirements

### Requirement: Mesh texel density combines baked local areas with texture resolution and transform

The adaptor SHALL consume the `MeshAssetData` version 7 `uvArea`/`localSurfaceArea` fields and SHALL compute texture streaming density per visible submesh from them, the referenced texture's effective texel area and the object transform. It SHALL cache resolution-independent per-submesh density inputs on the resolved mesh and evaluate the transform correction per instance; it SHALL NOT bake or cache world-space density. A version 6 mesh product SHALL be rejected with a recook diagnostic. Uniform scale SHALL divide density by the scale exactly. Non-uniform scale SHALL use the area-weighted surface-normal factor of the submesh and SHALL prefer the conservative finer result; per-cluster density is out of scope for this change. A shader/material MAY override the default UV0 channel or density scale through an extensible hint; the engine SHALL NOT hard-code a closed UV-set enumeration. Textures that do not sample UV0, cube/array/3D textures, terrain layer arrays, and meshes without valid density data or UV0 SHALL use the hint, analytic density or the bounds fallback and report a one-time diagnostic where applicable.

#### Scenario: Uniformly scaled instance

- **WHEN** a resolved mesh is drawn with a uniform scale `s`
- **THEN** density is corrected by `1/s` and the required mip shifts by `log2(s)` without recomputing UV areas

#### Scenario: Non-uniformly scaled instance

- **WHEN** an instance uses non-uniform scale
- **THEN** the adaptor applies an orientation-aware area-weighted factor and does not reuse a single world-space density

#### Scenario: Multiple textures on one submesh

- **WHEN** a submesh's material references textures with different resolutions or UV sets
- **THEN** each texture's density is computed from its own effective texel area and declared UV set/hint

#### Scenario: Missing density data

- **WHEN** a mesh product has no valid density flag or no UV0
- **THEN** the adaptor uses the bounds fallback and reports the diagnostic once per mesh

#### Scenario: Degenerate transform

- **WHEN** an instance transform has a zero or non-finite scale
- **THEN** the adaptor uses the bounds fallback and reports a diagnostic instead of dividing by an invalid factor

#### Scenario: Cache ownership

- **WHEN** density inputs are cached on a resolved mesh
- **THEN** the cache is immutable and shared by instances; per-instance state contains only the transform correction

### Requirement: Texture residency is implemented behind an adaptor backend seam

The adaptor SHALL expose an `ITextureResidencyBackend` contract carrying `ResidencyRequest` and `ResidencyGranularity { WHOLE_TEXTURE, PAGE }`. `WholeTextureResidencyBackend` SHALL implement fallback/full residency through the resource catalog for this change. `PAGE` SHALL remain reserved for the separate virtual-texturing change and SHALL NOT create sparse images here. The streaming manager SHALL drive the backend through requests/releases and SHALL NOT depend on whole-texture internals, so a page backend can replace the mechanism without changing policy, budget or catalog contracts.

#### Scenario: Whole-texture backend

- **WHEN** the manager requests a residency level
- **THEN** the whole-texture backend reads the product, uploads fallback/full images and adopts them through the catalog

#### Scenario: Backend replacement seam

- **WHEN** a future page backend implements the same interface
- **THEN** the manager's desired-set, priority and budget code is reused unchanged

#### Scenario: Release is backend-controlled

- **WHEN** the manager releases a texture
- **THEN** the backend releases the corresponding residency versions through the catalog and respects pins/GPU retirement

#### Scenario: No sparse implementation here

- **WHEN** the shipped backend runs
- **THEN** it does not create sparse images or enable `sparseBinding`; those belong to the VT change
