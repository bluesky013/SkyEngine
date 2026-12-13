## MODIFIED Requirements

### Requirement: aurora 不定义 Skeleton

Aurora SHALL NOT define Skeleton/Bone types or introduce an aurora/animation directory or module. Animation rigs SHALL belong to engine/animation, whose Animation algorithm target depends only on Core and optional ACL. Persistent Skeleton schema, conversion, metadata and source implementation SHALL also belong to Animation assets/adaptor. Aurora.Core.Static SHALL NOT depend on Animation. Mesh geometry, Skin input slots/inverse binds, render components and per-instance/per-frame GPU palettes SHALL remain in Aurora and consume validated animation results through existing consumer interfaces.

#### Scenario: 无 aurora Skeleton
- **WHEN** the sky::aurora namespace and public includes are inspected
- **THEN** there SHALL be no Aurora Skeleton/Bone type or aurora/animation header, and the legacy Skeleton asset include SHALL only forward to the Animation owner

#### Scenario: Mesh-side binding remains renderer-owned
- **WHEN** a Skeleton owner is moved to Animation
- **THEN** immutable Skin data, Mesh geometry and GPU palette/bounds handling SHALL remain Aurora responsibilities with unchanged rendering behavior
