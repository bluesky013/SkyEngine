## ADDED Requirements

### Requirement: GI geometry is independent of local asset units
Pipeline SHALL preserve world-space diffuse transport when finite local vertex scales are compensated by the instance transform. Valid nondegenerate triangles MUST NOT be discarded solely because local area, ray direction or transform determinant is small. Probe and VCT traversal SHALL preserve world ray parameters and finite surface normals. Singular/nonfinite transforms SHALL still fail explicitly. These numerical policies MUST NOT add GI semantics to Graph.

#### Scenario: Equivalent geometry with different local scales
- **WHEN** reference and rescaled rigid meshes describe the same world geometry under the same frame, camera and lights
- **THEN** Probe and VCT outputs agree within floating-point render tolerance for small, large, nonuniform and decimal local scales
- **AND** moving occluders, light changes and incremental VCT updates retain the same result as their reference geometry

#### Scenario: Invalid geometry remains invalid
- **WHEN** geometry is collinear, a ray is parallel, or the instance transform is singular/nonfinite
- **THEN** degeneracy/miss/error handling remains explicit and does not overwrite a previously valid output

### Requirement: Incremental GPU geometry and bounded VCT sampling quality
Pipeline SHALL retain accepted GPU geometry across frames using existing generic buffer imports/copies/exports. It SHALL upload only changed instance/TLAS/transform byte ranges for compatible layouts, upload new mesh versions only, and reuse unchanged mesh blocks on the GPU when repacking. Graph SHALL remain unaware of GI. VCT SHALL support validated 4-cone and 7-cone sampling, preserving spatial and hierarchy interpolation in both modes.

#### Scenario: Transform or material update
- **WHEN** an instance moves or changes material without changing the mesh layout
- **THEN** only differing top-level and instance data ranges are uploaded, and unchanged mesh BVHs and triangles remain resident

#### Scenario: Light-only or static frame
- **WHEN** geometry matches the accepted snapshot
- **THEN** no geometry bytes are uploaded, including frames that relight or force full voxel reconstruction

#### Scenario: Mesh replacement and failed upload
- **WHEN** a mesh version changes and the update submission is rejected
- **THEN** the retry uses the last accepted GPU contents, uploads the changed mesh, reuses unchanged meshes, and produces the same image as a cold rebuild

### Requirement: Incremental VCT comparison mode
Pipeline SHALL provide an opt-in bounded fixed-volume VCT prototype alongside the probe baseline, reusing generic scene geometry and graph resource/pass declarations. It SHALL update changed old/new geometry regions, preserve unchanged voxel contents, relight conservatively for shadow changes, and expose a forced-full-update reference mode.

#### Scenario: Moving or removing an overlapping contributor
- **WHEN** a contributor moves or is removed
- **THEN** its old and new affected cells are rebuilt from all remaining contributors, without erasing overlapping static surfaces

#### Scenario: Large-origin voxel rounding
- **WHEN** a supported large volume origin makes FP32 world-coordinate precision coarser than a voxel
- **THEN** dirty regions conservatively cover shader center and box-test rounding for both old and new bounds
- **AND** incremental movement and removal produce the same rendered result as forced full reconstruction

#### Scenario: Rejected update
- **WHEN** voxel or probe work is built but recording or submission fails
- **THEN** Pipeline does not commit the proposed snapshot, cursor or ping-pong selection, and retries from accepted contents

#### Scenario: Static VCT frame
- **WHEN** geometry, volume and lighting are unchanged
- **THEN** Pipeline reuses the accepted voxel hierarchy without geometry upload, voxelization or relighting

### Requirement: Incremental rigid geometry preparation
Pipeline SHALL cache immutable mesh-local acceleration data by exact mesh version and submesh, shared across instances and views. Transform-only and material-only updates MUST NOT rebuild mesh triangles or their BVHs. Geometry snapshots and staging MUST remain valid for in-flight frames. Generic Graph and scene geometry interfaces MUST NOT acquire GI semantics.

#### Scenario: Moving one instance
- **WHEN** a rigid instance changes its affine transform with unchanged mesh and material versions
- **THEN** Pipeline updates instance bounds and inverse transform, reuses mesh acceleration and staging, and does not resolve unchanged assets

#### Scenario: Editing material or mesh
- **WHEN** one instance selects a new material or mesh revision
- **THEN** only affected resources are resolved, material changes reuse mesh acceleration, and mesh changes build only missing mesh versions

#### Scenario: Rejected geometry update
- **WHEN** a parallel mesh build or transform validation fails
- **THEN** all accepted CPU work is collected, the update returns an explicit error, and the previous immutable snapshot remains usable

### Requirement: PC software dynamic diffuse GI
The scene pipeline SHALL provide opt-in world-space diffuse GI using software triangle visibility without hardware RT. It SHALL respond to changing supported lights and rigid transforms and include off-screen surface transport. The initial supported contributor contract SHALL be opaque static mesh topology and uniform Lit diffuse material parameters; unsupported contributors MUST be reported explicitly.

#### Scenario: Colored bounce and dynamic light
- **WHEN** a lit colored surface faces a diffuse receiver inside the GI volume and its light changes
- **THEN** indirect color on the receiver changes without an offline bake or camera visibility requirement

#### Scenario: Occluder movement
- **WHEN** an opaque rigid occluder moves between a light and bounce surface
- **THEN** updated geometry visibility changes the probe lighting

### Requirement: Bounded visible irradiance field
GI SHALL use bounded volume, geometry, ray and update budgets, distance-aware probe interpolation and finite validated settings. Outside-volume queries SHALL add zero GI. Metalness SHALL suppress diffuse GI and the existing specular IBL SHALL remain separately evaluated.

#### Scenario: Invalid settings
- **WHEN** a volume dimension, range, enum or floating parameter is invalid or exceeds budget
- **THEN** validation returns an explicit error before graph construction and preserves valid settings

#### Scenario: Thin separating wall
- **WHEN** nearby probes lie on opposite sides of opaque geometry
- **THEN** distance visibility reduces interpolation from occluded probes rather than using trilinear irradiance alone

### Requirement: GI history ownership
GI history SHALL be bounded per view generation and renderer device epoch. First use and incompatible volume changes SHALL initialize history. Only accepted initialized resources SHALL be sampled; graph declaration alone MUST NOT publish usable history. In-flight resources SHALL survive feature removal until GPU retirement.

#### Scenario: Abandoned graph
- **WHEN** a graph updating previously uninitialized probe textures is abandoned
- **THEN** the next graph initializes those textures instead of sampling uninitialized history

#### Scenario: Rejected settings rollback
- **WHEN** a frame proposing disabled GI or incompatible settings fails before submission acceptance, then the previous settings are restored
- **THEN** accepted per-view settings, resources and progress remain available and rendering matches skipping the rejected frame
- **AND** history clearing, replacement and eviction are published only with the matching accepted sequence

### Requirement: Reflected GI authoring and PC acceptance
GI settings SHALL be authored through the existing reflected Environment data and component view, with legacy scenes defaulting to disabled. Verification SHALL include CPU boundaries, shared shader exports, actual Vulkan/DX12 rendering, disabled equivalence, off-screen color bounce, dynamic occlusion and view/history isolation. Unexecuted platform or performance checks MUST remain explicitly unverified.

#### Scenario: Legacy environment
- **WHEN** an environment without GI fields is loaded
- **THEN** GI remains disabled and the existing lighting behavior is preserved

#### Scenario: Indirect debug mode
- **WHEN** indirect-only display is selected
- **THEN** the view exposes the GI term for comparison with the normal composed result

### Requirement: Optional VCT-driven irradiance probe cache
The Pipeline SHALL offer an opt-in VCT-driven probe cache that reuses VCT radiance, software geometry visibility and existing probe integration/query resources. Cache semantics SHALL remain outside the generic Graph/RHI.

#### Scenario: Budgeted dynamic refresh
- **WHEN** geometry, material or lighting changes in cached VCT mode
- **THEN** Pipeline SHALL conservatively refresh all probes over a bounded sweep using the configured per-frame budget, without blending stale values into updated probes
- **AND** a rejected frame SHALL NOT advance the accepted cache cursor or refresh progress

#### Scenario: Disabled cache and method switch
- **WHEN** GI is disabled or its method/volume changes
- **THEN** incompatible cache state SHALL be discarded and disabled frames SHALL schedule no GI update work

#### Scenario: Attribution and correctness
- **WHEN** cached VCT is evaluated on Vulkan or DX12
- **THEN** visibility tracing, cone sampling into the cache, irradiance integration and visibility integration SHALL have distinct GPU intervals
- **AND** world-equivalent geometry expressed in different local units SHALL preserve rendered output within the existing numerical tolerance
