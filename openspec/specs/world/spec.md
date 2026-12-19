# world Specification

## Purpose

Define SkyEngine's object-oriented `World`/`Actor`/`Component` ownership and lifecycle contracts, local-authoritative `TransformComponent` hierarchy propagation, declarative `WorldDesc` construction through `WorldSubSystemRegistry`, the zero-coupling Framework-to-Content `IWorldAssetLoader` seam, and the render-independent `PVS.Core` conservative potential-visibility culling and serialization subsystem.

## Requirements

### Requirement: Exclusive Actor Ownership, Symmetric Component Lifecycle & Layer Boundaries

`World` SHALL be the sole exclusive owner of its `Actor`s, storing them in a packed dense array with O(1) identity lookup and removal, exposing only non-owning public references, and transferring ownership explicitly on attach/detach (destroying detached actors when no caller retains ownership). `engine/framework/world` SHALL retain an object-oriented component model (leaving data-oriented ECS in `engine/core/ecs` for render/simulation backends) with deterministic per-actor component tick and serialization ordering. Adding or removing a component on a world-attached actor SHALL symmetrically invoke attach/detach hooks before destruction (silent when detached), and `ComponentFactory` SHALL reject unknown or non-constructible type IDs without null dereference. Persisted component data SHALL contain only plain data, `Uuid`, and engine value types (runtime caches non-authoritative and reconstructible; GPU/render state owned render-side), and framework component headers SHALL NOT include adaptor, renderer, or network implementation headers.

#### Scenario: Exclusive Actor ownership, symmetric component hooks, and safe unknown-type rejection

- **WHEN** an `Actor` is attached, queried, detached, and reattached, components are added/removed on attached vs detached actors, and an unregistered or non-constructible component type ID is requested
- **THEN** actor storage stays densely packed with non-owning lookups, attached component removal runs its detach hook before destruction, component tick/save order remains deterministic, and invalid type IDs fail safely without crashing

### Requirement: Local-Authoritative Transform Hierarchy & Change Propagation

`TransformComponent` SHALL treat its local transform as the serialized authoritative source of truth and derive its world transform as `parent world * local` without compounding across repeated local updates. Resolving hierarchy on load SHALL preserve every component's serialized local transform, modifying an ancestor transform SHALL recursively recompute all descendants' world transforms, and reparenting SHALL support both preserving local transform and recomputing local transform to preserve world transform while reporting the previous parent to parent-changed listeners.

#### Scenario: Transform derivation, descendant propagation, and world-preserving reparenting

- **WHEN** a parent `TransformComponent` moves, a child's local transform is updated repeatedly, and the child is reparented with world-transform preservation
- **THEN** repeated local sets never compound, descendant world transforms update recursively, reparenting keeps the child's world transform unchanged by recomputing local transform, and the prior parent is reported

### Requirement: Declarative WorldSubSystemRegistry & Framework-Content Loading Boundary

Cross-DLL `Singleton<WorldSubSystemRegistry>` SHALL register subsystem factories under stable names with optional reflected config types, default config instances, and validators (re-registration overrides with logging; rejected configs assert in debug/develop builds and skip with logged reasons in release builds). `World` SHALL support declarative construction from `WorldDesc` (instantiating and attaching enabled subsystems in declared order alongside manual attach) while Sandbox's project-level `WorldConfigPanel` inspects and edits reflected subsystem configs via `ReflectedFormView` and persists them with the project/world document rather than user `Preferences`. `Framework` SHALL retain `World`/`Actor`/`Component` and generic assembly without including or linking `Content` implementations, consuming `IWorldAssetLoader` (`LoadWorldAsset`) published and revoked symmetrically by `Content.World` during `Init`/`Shutdown` (preserving any prior valid `World` on load failure and rejecting competing loader owners).

#### Scenario: Declarative WorldDesc construction and Framework-side loading via IWorldAssetLoader

- **WHEN** a `World` is built from `WorldDesc` or loaded through `LoadWorldAsset` while `Content.World` is active, and project-level subsystem settings are edited in Sandbox
- **THEN** enabled subsystems instantiate in declared order with validated configs, `Framework` invokes `IWorldAssetLoader` without linking `Content`, failed loads preserve the caller's existing `World`, and Sandbox persists subsystem overrides in the world/project document

### Requirement: Render-Independent PVS Coordinate Math, Hysteresis Streaming & Fail-Safe Visibility

`PVS.Core` (`plugins/pvs`) SHALL map world positions to cells and sectors via `PVSConfig` using floor division (correct for negative coordinates and exact round-trip through cell world minimums). `PVSLoader` SHALL stream sectors around the viewer using separate load and larger unload Chebyshev radii to prevent boundary thrashing while recording missing sector files without aborting updates. Visibility queries SHALL read loaded containing and neighbor sectors, return safe reference-counted (`CounterPtr`) view data even when uninitialized, reject reserved invalid object IDs, and fail safe by treating any object with unavailable sector/cell/bitset data as visible rather than culled.

#### Scenario: Negative-coordinate floor mapping, hysteresis streaming, and fail-safe neighbor queries

- **WHEN** a viewer oscillates across a negative-coordinate sector boundary, queries objects inside loaded neighbor or missing sectors, and moves beyond `loadRadius + unloadMargin`
- **THEN** floor-based coordinates round-trip accurately, sectors inside the hysteresis band stay loaded while distant sectors unload, valid cleared bits cull objects, and missing or out-of-range visibility data fails safe as visible

### Requirement: Core-Owned PVS Serialization & Plugin Build Hygiene

`PVS.Core` SHALL own bidirectional on-disk serialization and deserialization for `PVSConfig` and `PVSSector` (version, chunk size, cell table, chunk bytes) through a core-provided `IPVSSectorWriter` sink without depending on render, Aurora RHI, or editor layers. `plugins/pvs` SHALL configure and ship only `PVS.Core` and `PVSTest`, keeping all includes within plugin and engine contract boundaries so PVS coordinate math, streaming, visibility queries, and serialization round-trips test headlessly without render or editor targets.

#### Scenario: Headless PVS serialization round-trip and build hygiene

- **WHEN** `PVS.Core` and `PVSTest` build and execute without Aurora RHI or editor targets
- **THEN** `PVSConfig` and `PVSSector` round-trip bit-for-bit through `IPVSSectorWriter` and reader providers, and no unshipped render/visualizer targets or plugin-escaping relative includes exist
