# physics Specification

## Purpose

Define SkyEngine's backend-neutral physics contracts (`engine/physics`: `Physics` and `Physics.SoftBody.Interface`), sole shipped rigid-body physics backend (`plugins/jolt`: pinned Jolt v5.6.0, bodies, shapes, constraints, character controller, queries, events, snapshots, Aurora collision-mesh bridge, and developer builder), and portable CPU XPBD softbody plugin (`plugins/softbody`: solver, completed-step rigid collision query, transactional bilateral batches, live tuning, diagnostics, and World/editor integration), governed by `SKY_BUILD_JOLT` and `SKY_BUILD_SOFTBODY`.

## Requirements

### Requirement: Backend-Neutral Physics Interfaces, Sole Jolt Provider & Lifetime Ownership

`engine/physics` (`Physics`, STATIC, linking only `Framework`) SHALL contain only interfaces, plain-data descriptors, and pure utilities (`IPhysicsBackend`, `IPhysicsWorld`, `IPhysicsSystem`, `Singleton<PhysicsBackendRegistry>` single active backend, generational `PhysicsObjectId` handles, `PhysicsBackendCaps`, `PhysicsStatus`, `PhysicsMathMode`) with zero backend, render, or plugin dependencies. `plugins/jolt` (`SKY_BUILD_JOLT`, pinning Jolt v5.6.0 `e77f175595e64cb44218cc9d9d56fc365ad0e36a` with float precision, exceptions disabled, and consumer-matched RTTI on desktop/macOS/iOS/Android) SHALL be the sole shipped rigid-body provider with zero Bullet dependency: `JoltPhysics.Adaptor.Static` / `JoltPhysicsModule` SHALL keep Jolt headers private, own process-wide reflection metadata once (`Physics` subsystem, `PhysicsBodyComponent`, `PhysicsSubSystemConfig`, preserving serialized identities and shape collections), retain per-image SDK initialization guards and world-owned leases across unregistration, and advertise `Fast` (`deterministic = false`) while explicitly rejecting reserved `Exact` requests (paired with `SKY_DETERMINISTIC_FP` disabling FP contraction). `JoltPhysics.Render.Static` / `JoltPhysicsRenderModule` SHALL independently convert cooked Aurora meshes (honoring stride, `POSITION` offset/format, U16/U32 indices, and submesh ranges), and `JoltPhysics.Builder` SHALL build only when `SKY_DEVELOP` or `SKY_BUILD_TEST` is enabled.

#### Scenario: Jolt backend registers cleanly, rejects Exact mode, and preserves world lifetime across unregistration

- **WHEN** `JoltPhysicsModule` starts, rejects an `Exact`-mode world request, and later unregisters while a live `IPhysicsWorld` remains referenced
- **THEN** `Exact` fails explicitly as unsupported, new world creation stops after unregistration, and the existing world retains its SDK state until all jobs, constraints, characters, bodies, shapes, and listeners are released

### Requirement: Shapes, Rigid Bodies, Materials, 32-Bit Filtering, Constraints & Character Controller

`IPhysicsWorld` and Jolt SHALL support static, dynamic, and kinematic bodies with mass/inertia, sleeping/wake, opt-in CCD, explicit finite native resource capacities (`CapacityExceeded` on exhaustion), transactional live mass/shape edits preserving body and connected constraint handles, and backend-neutral shapes (box, sphere, capsule, convex hull, triangle mesh, heightfield mapping `sample * heightScale + heightOffset` with automatic static-triangle fallback for unsupported grids, recursive compounds failing atomically on invalid children, and rejecting unsupported dynamic triangle meshes). Collision filtering SHALL preserve all 32 `CollisionFilterBit` group/mask bits bilaterally and invalidate live contacts on runtime filter edits; materials SHALL apply symmetric combine precedence (`Max > Multiply > Min > Average`) and isotropic body damping overriding material damping (rejecting unequal static/dynamic friction or directional damping as `Unsupported`). World-owned constraints (`Fixed`, `Hinge`, `Slider`, `Distance`, `Generic6DOF` with `Velocity`/`Position` motors, axis limits, and pair-specific `collideConnected=false` exclusion) and baseline capsule character controllers (`CharacterDesc` step height, slope limit, grounded state, handle-preserving capsule resize) SHALL be capability-gated and addressed uniformly by `PhysicsObjectId`.

#### Scenario: Transactional body edit, 32-bit filter change, material combine precedence, and constrained character simulation

- **WHEN** a live constrained body undergoes a valid or invalid shape/mass edit, upper filter bits change on an active contact, unequal combine modes meet, or a character moves across sloped geometry
- **THEN** invalid edits fail atomically without mutating live handles, filter changes end rejected contacts cleanly, contact combine obeys `Max > Multiply > Min > Average`, and the character resolves step/slope constraints and reports grounded state

### Requirement: Deterministic Fixed-Step Pipeline, Events, Queries, Snapshots & Debug Geometry

`PhysicsSystem` SHALL advance simulation on a bounded fixed-timestep accumulator shared by `Tick` and editor `SingleStep` (applying actor input before stepping and publishing interpolated dynamic transforms in `PostTick` without transform feedback), dispatch job-backed phases with single-threaded fallback in deterministic object order, fault the world cleanly on native capacity/update errors without publishing partial frames, reduce worker contact callbacks on the host thread into deterministically ordered contact and trigger event streams (preserving sleeping persistent contacts and bounding polling batches to one host frame), implement filtered skip-and-continue `Raycast`, `Sweep`, and `Overlap` queries returning ascending-distance and handle-sorted `PhysicsObjectId` results, capture and restore `PhysicsObjectId`-keyed snapshots for replay and rollback (without claiming `Exact` re-simulation), and emit plain categorized `PhysicsDebugGeometry` (shapes, contacts, AABBs, constraints, character) and step stats with zero render dependency.

#### Scenario: Fixed-step queries, contact reduction, snapshot restore, and render-free debug geometry

- **WHEN** multi-subshape compound contacts occur under fixed stepping, a filtered raycast skips a closer rejected blocker, a buffered snapshot is restored, or the editor requests categorized debug geometry
- **THEN** compound subshapes reduce to one logical begin/stay/end pair per object pair, the raycast returns the closest accepted hit, snapshot restore preserves live `PhysicsObjectId` handles and step counter, and debug geometry returns plain primitives without render headers

### Requirement: World Assembly Safety & Undoable Editor Integration

World loading and Play transitions SHALL instantiate only registered component types via `ComponentFactory`, keep loaded actors detached until subsystem validation and collision-product attachment succeed (auditing collision-only mesh products in World `assetRoots`), and roll back failed candidates without corrupting the active document. Editor physics configuration edits, component subsystem requirements, and plugin actor presets (`EditorActorCreation` / `EditorActionRegistry`) SHALL resolve live document storage across reallocations or reloads as atomic undoable commands.

#### Scenario: Failed collision mesh rolls back Play and component requirements bundle undoably

- **WHEN** Play fails to resolve a body's cooked collision mesh product, or an editor user adds a component requiring the `Physics` subsystem
- **THEN** Play rolls back attachments cleanly and stays in edit mode, and adding the component enables its required subsystem in a single undoable operation (or fails if no provider is available)

### Requirement: Portable CPU XPBD Softbody Solver & Rigid Collision Contract

`engine/physics/softbody` (`Physics.SoftBody.Interface`, linking `Physics`) SHALL define backend-neutral softbody descriptors (`SoftBodyDesc`, `SoftBodySnapshot`, `SoftBodyRuntimeParameters`), `ISoftBodyCollisionQuery` (completed rigid-step sphere-sweep and penetration contacts carrying object/feature identity, TOI, outward normal, step-end plane, and surface velocity with bilateral filters and explicit rejection of unsupported rotating-obstacle/two-way-dynamic/CCD modes), `ISoftBodyWorldControl`, and `IMeshAuthoringCompiler`. `plugins/softbody` (`SKY_BUILD_SOFTBODY`, requiring `SKY_BUILD_ANIMATION`, split across `SoftBody.Solver.Static`, `SoftBody.Authoring.Static`, `SoftBody.Assets`, `SoftBody.World`, `SoftBody.Builder`, and `SoftBody.Editor`) SHALL execute a backend-independent CPU XPBD solver portable across desktop, Android, iOS, and OHOS with no CUDA dependency, supporting dynamic, world-fixed, and root-kinematic vertices, finite-positive-compliance XPBD root following (accumulating multipliers across iterations), tetrahedral volume compliance (rejecting unsupported nonzero gas pressure), and preserving the previous complete snapshot on inverted tetrahedra or non-finite state.

#### Scenario: CPU XPBD cage simulates against moving kinematic obstacle and rejects invalid compliance

- **WHEN** an all-dynamic tetrahedral cage with finite compliant root following encounters a translating kinematic obstacle from the completed rigid step, or receives invalid/non-positive compliance
- **THEN** the solver resolves swept obstacle contact with surface velocity while restoring edge/volume constraints, and invalid inputs fail explicitly preserving the prior valid solver and snapshot

### Requirement: Transactional Bilateral Softbody Batch, Live Tuning & Owned Diagnostics

`SoftBody.World` SHALL coordinate live softbodies per World in stable actor-identity order through one `IPhysicsStepListener` (sampling root input before the rigid step and advancing softbodies afterward), projecting internal constraints and optional bilateral soft-soft surface contacts with bounded contact refinement and committing snapshots atomically only after every batch candidate passes geometry and boundary-crossing validation. `ISoftBodyWorldControl` SHALL support atomic live compliance/damping patching (preserving positions, velocities, rest geometry, and rig assets), owned debug cage snapshots (published/committed particles, edges, collision triangles), and opt-in bounded fixed-step `SoftBodyStepMetrics` profiling that reads zero clocks when disabled.

#### Scenario: Bilateral softbody batch commits atomically, supports live parameter patching, and retains step diagnostics

- **WHEN** two closed dynamic cages collide bilaterally in a multi-step catch-up loop, a host patches compliance/damping between steps, or one batch candidate fails validation
- **THEN** bilateral projection distributes opposite corrections atomically (publishing no newer snapshots if any member fails), valid patches update live tuning without rebuilding bodies, and enabled diagnostics retain every fixed-step outcome in bounded history
