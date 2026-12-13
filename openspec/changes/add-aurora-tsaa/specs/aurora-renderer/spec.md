## ADDED Requirements

### Requirement: Version-consistent temporal view snapshots
Each candidate SHALL freeze full ViewId/SceneId, device/context identity, reset generation, output signature, phase, current camera and an accepted parent. Parent color/depth, camera and object transforms/poses SHALL share one producer version. These generic contracts SHALL remain in existing renderer interfaces without Pipeline, Animation or Weather implementation dependencies.

#### Scenario: Shared world and independent views
- **WHEN** two views share a world or camera but render on different schedules
- **THEN** their history, previous poses, jitter phases and resets remain independent and generation reuse cannot expose an old view's history

#### Scenario: Prepared candidate overlaps a pending submission
- **WHEN** a candidate is built while another candidate has not been accepted
- **THEN** it selects a previously accepted parent and freezes all reprojection data against that parent rather than reading speculative images or newer unrelated CPU transforms

### Requirement: Accepted-only temporal publication
Candidates SHALL be keyed by packet sequence and View and published only through their existing accepted-submission notification. Publication SHALL atomically advance color/depth, camera, object snapshots and phase; older notifications SHALL NOT roll back the version. Build/Compile/encode success, PacketApplied, initialized state and presentation SHALL NOT substitute for acceptance.

#### Scenario: Multiple encoding frames
- **WHEN** several frames are being encoded and completion notifications arrive at different times
- **THEN** each accepted sequence publishes only its own actual view candidates and no single pending slot is overwritten by a later build

#### Scenario: Rejected or discarded work
- **WHEN** building, compiling, encoding, cancellation or submission fails before acceptance
- **THEN** the previous accepted history and sampling phase remain intact, candidate logical state is released through a verified failure path and GPU resources obey their actual lease lifetime

#### Scenario: Presentation failure after acceptance
- **WHEN** GPU submission was accepted but presentation fails
- **THEN** temporal publication follows accepted GPU work and any subsequent surface compatibility change independently resets history

### Requirement: Bounded temporal storage and safe retirement
History SHALL be imported per graph and retained through all CPU/GPU borrowers. Candidates SHALL NOT overwrite backing observed by any candidate or accepted-history reader. Explicit per-view/aggregate budgets SHALL cover in-flight work and retained history; exhaustion SHALL return backpressure/error without blocking GPU waits or unbounded allocation. No extra submit/poll owner or cross-queue history protocol SHALL be added.

#### Scenario: All history slots are borrowed
- **WHEN** all budgeted versions still have readers or writers
- **THEN** allocation reports bounded backpressure/error and preserves existing versions rather than cycling an unsafe two-image ping-pong

#### Scenario: Destroy while work is in flight
- **WHEN** a view, feature or renderer is destroyed with accepted work outstanding
- **THEN** its logical history becomes unavailable immediately but image/pose owners remain alive until actual borrowers retire

#### Scenario: View reassignment and old scene retirement in one packet
- **WHEN** a packet moves a surviving View to another Scene and destroys its previous Scene while the new candidate is already built
- **THEN** retirement removes only versions belonging to the destroyed full SceneId, preserves the new Scene's candidate or accepted version, and subsequent accepted frames advance its independent history normally

#### Scenario: Indeterminate submission
- **WHEN** submission becomes indeterminate or the device is lost
- **THEN** the existing terminal/drain protocol handles real resources and the affected context's history is not reused as a successful chain

### Requirement: Explicit temporal reset and stable auxiliary views
First use, cuts/resets, scene/view/context generation changes, enabling TSAA or incompatible extent/projection/output mapping/history format SHALL seed current-only history. Skipped, zero-size or unacquired Views SHALL NOT advance state; compatible continuous motion SHALL reproject. Authored cameras, shadows, picking and conservative visibility SHALL remain independent of raster jitter.

#### Scenario: Resize or camera cut
- **WHEN** a view changes extent/FOV/projection mapping or receives a cut revision
- **THEN** no old image contributes to the reset frame, current output seeds history only after acceptance and old backing retires safely

#### Scenario: Hidden viewport
- **WHEN** a viewport is minimized, not acquired or omitted from an update
- **THEN** it creates no temporal candidate and consumes no jitter phase

#### Scenario: Object at the view edge
- **WHEN** jitter moves a covered sample near the visibility boundary
- **THEN** conservative nonjittered culling includes the maximum jitter footprint and shadow/picking matrices remain stable

#### Scenario: Duplicate logical view
- **WHEN** a packet defines the same view twice or several outputs consume one valid view result
- **THEN** duplicate definitions fail validation while multiple consumers share one resolve without advancing history twice

### Requirement: Bounded asynchronous image statistics
`FrameGraphBuildContext::CollectImageStatistics` SHALL accept a graph-owned, single-sample, transferable RGBA8_UNORM image with matching nonzero 2D extent, nonempty feature name, valid full ViewId and owned named uint64 metadata. Limits SHALL be 64 requests/frame, 16 metadata entries/request, unique feature+View pairs and 64 MiB diagnostic readback/frame, additionally sharing the runtime budget with viewport readbacks. Graph pass capacity SHALL be checked before buffer allocation/import.

Accepted work SHALL retain buffers and frozen metadata until completion. Only successful GPU completion and mapping SHALL publish `FrameCompleted.imageStatistics`: feature/ViewId/extent, 256 uint64 raw-red bins, four uint64 raw-channel sums and owned named uint64 values. The existing graph-copy/completion owner SHALL handle this without synchronous GPU waits. Mapping failure SHALL report frame failure without partial statistics; diagnostic failure SHALL NOT revoke accepted temporal history.

#### Scenario: Failure before accepted completion
- **WHEN** Build/Compile/encode fails, a frame is cancelled or rejected, submission becomes indeterminate, or a View produces no work
- **THEN** no image statistics are published for that frame, and buffers follow the corresponding unsubmitted cleanup or actual GPU terminal/drain lifetime

#### Scenario: Full graph recovers without leaked diagnostic buffers
- **WHEN** the graph has no remaining pass capacity and a feature retries a statistics request
- **THEN** every attempt fails before importing a readback buffer, the graph and diagnostic budget remain unchanged, and a subsequent valid graph can collect the same feature/View request

#### Scenario: Metadata changes while GPU work is pending
- **WHEN** the caller changes its counters, View state or source request after building an accepted frame
- **THEN** the completion statistics retain the original values and extent associated with that submission rather than reading current mutable feature state

### Requirement: Explicit bounded transient pool configuration
`RendererInitInfo.transientPoolBytes` SHALL default to 256 MiB and accept only (0,4 GiB]. Session initialization SHALL pass it to every backend's native transient pool; invalid values SHALL fail before a usable renderer exists. This configuration SHALL NOT alter TSAA history/snapshot budgets, relax backing retirement or add a runtime setter.

#### Scenario: Invalid transient budget
- **WHEN** initialization receives zero, 4 GiB plus one, or a larger integer
- **THEN** it returns an explicit invalid-argument result without silently clamping or narrowing the value

#### Scenario: Session restart applies the declared native budget
- **WHEN** a renderer session is recreated with a different valid budget
- **THEN** its native pool enforces the new value, oversized allocations fail without poisoning later valid work, and the default remains 256 MiB for callers that do not override it
