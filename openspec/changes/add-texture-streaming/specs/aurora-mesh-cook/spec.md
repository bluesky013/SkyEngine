## ADDED Requirements

### Requirement: Mesh products bake local texel-density inputs

The mesh cook SHALL bump `MeshAssetData` to version 7 and SHALL store, per submesh, `uvArea` (sum of triangle UV0 area in the unit square), `localSurfaceArea` (sum of triangle area in mesh-local space) and a validity flag. The values SHALL be computed from the cooked geometry after optimization, accumulated in double precision in a fixed triangle/index order, and SHALL be deterministic for the same source and settings. The bake SHALL use UV0 as the default input and SHALL NOT introduce a closed per-UV-channel field set; custom UV channels stay a shader/material hint. The cook SHALL NOT store world-space density, texture resolution or per-instance scale. Meshes without UV0 SHALL write an invalid density flag instead of fabricating values. Version 6 products SHALL be rejected with a recook diagnostic.

#### Scenario: Density bake matches geometry

- **WHEN** a mesh with UV0 is cooked
- **THEN** each submesh stores positive `uvArea` and `localSurfaceArea` values matching a reference triangle-area sum, and the validity flag is true

#### Scenario: Missing UV0

- **WHEN** a mesh has no UV0 attribute
- **THEN** the submesh density flag is false and no fake area values are written

#### Scenario: Deterministic bake

- **WHEN** the same source and settings are cooked twice
- **THEN** the density values are identical

#### Scenario: Old mesh product

- **WHEN** a version 6 mesh product is loaded
- **THEN** loading fails with an explicit recook-required error

#### Scenario: Local space only

- **WHEN** the mesh is instanced with different transforms
- **THEN** the baked density remains unchanged and the runtime applies the transform correction
