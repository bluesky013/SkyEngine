## ADDED Requirements

### Requirement: Streaming is driven by view focus and texel density

The texture streamer SHALL derive a desired residency level for every streamable texture from the active view focus, frustum visibility and the projected screen-space texel density. Density SHALL combine the submesh's baked UV0 area and local surface area with the texture's effective texel area, then correct for the object transform and project to screen space using the view/projection and viewport. UV0 is the default input, not a closed UV-set enumeration: a shader/material may override the UV channel or density through an extensible hint. Uniform object scale SHALL be corrected exactly; non-uniform scale SHALL use the submesh's area-weighted normal and SHALL prefer the conservative finer level. A bounds-based approximation SHALL be used only when valid UV/density data is unavailable. Distance alone SHALL NOT decide the mip when projected density is available. The streamer SHALL compute desired levels once per frame from immutable view and asset metadata and SHALL NOT read GPU state or live ECS on worker threads.

#### Scenario: Near texture requests full resolution

- **WHEN** a texture covers a large screen area close to the focus with projected texels exceeding the target density
- **THEN** the streamer requests the `FULL` residency level with the required mip at or near mip 0

#### Scenario: Far texture requests a coarse level

- **WHEN** the same texture is far away and its projected texel density is below the target
- **THEN** the streamer requests a coarser mip or the `FALLBACK` level instead of the full chain

#### Scenario: Different resolutions at the same distance

- **WHEN** a high-resolution and a low-resolution texture share a distance and screen coverage
- **THEN** their required mips are computed independently from their own extents rather than sharing one distance band

#### Scenario: Uniform object scale

- **WHEN** an instance is scaled uniformly by `s` while its mesh and texture are unchanged
- **THEN** the required mip is shifted by `log2(s)` relative to `s = 1` instead of using the unscaled density

#### Scenario: Non-uniform object scale

- **WHEN** an instance uses a non-uniform scale and the submesh has non-uniform UV mapping
- **THEN** the density uses the submesh's area-weighted transform factor and chooses the finer conservative level rather than assuming an average scale

#### Scenario: Several submeshes share one texture

- **WHEN** one texture is referenced by visible submeshes with different texel densities
- **THEN** the texture's desired quality uses the finest required level among those uses, while priority weights their screen coverage

#### Scenario: Bounds fallback

- **WHEN** a mesh has no valid baked density or no UV0 data
- **THEN** the streamer falls back to the bounds approximation and reports a one-time diagnostic for that mesh

#### Scenario: Non-UV texture shapes

- **WHEN** a streamable texture is a cube map, array, 3D texture or terrain layer array without a meaningful submesh UV0 mapping
- **THEN** the streamer uses an explicit asset hint, analytic density or the bounds fallback instead of per-submesh UV density

#### Scenario: Shader-declared UV or density override

- **WHEN** a shader/material declares a custom UV channel or density scale through the extensible hint
- **THEN** the streamer uses that override for the texture's density and does not assume UV0; an absent or invalid override falls back to UV0 or bounds

#### Scenario: Worker-safe selection input

- **WHEN** streaming selection runs on a worker thread
- **THEN** it consumes only the frozen view snapshot and immutable asset metadata and does not access live ECS, Device or GPU caches

### Requirement: Hysteresis prevents residency oscillation

The streamer SHALL upgrade residency immediately when a higher level is required but SHALL downgrade or unload only after the lower requirement has remained stable for a configured number of frames and the item is outside the unload margin. A version SHALL remain protected while it is pinned by a frozen frame, uploading, within its minimum residency age, or marked always-resident.

#### Scenario: Brief camera movement does not thrash

- **WHEN** the camera crosses a level boundary for fewer than the configured downgrade frames
- **THEN** the current level is retained and no unload request is issued

#### Scenario: Sustained distance releases memory

- **WHEN** a texture stays beyond the unload radius for the configured frames and is not pinned
- **THEN** the streamer releases it through the resource catalog and reclaims its resident budget

#### Scenario: Pinned version is protected

- **WHEN** a downgrade or eviction candidate is still pinned by a frozen packet or an in-flight upload
- **THEN** the streamer does not evict it until the pin retires

### Requirement: Residency levels are explicit and sampleable

The streamer SHALL use explicit residency levels `UNLOADED`, `FALLBACK` and `FULL`. `FALLBACK` SHALL be a smaller image containing a rebased coarse mip tail (mips `[k, N)` become levels `[0, N-k)` with extents shifted by `k`), not the full image with uninitialized low mips. The renderer SHALL expose only the mip range initialized for the resident level, and sampler LOD SHALL be clamped so shaders cannot sample uninitialized mips.

#### Scenario: Fallback is published first

- **WHEN** a streamable texture is first requested
- **THEN** the streamer publishes a complete `FALLBACK` version before the `FULL` version finishes uploading

#### Scenario: Full version replaces fallback

- **WHEN** the `FULL` version uploads completely and is adopted
- **THEN** subsequent frames bind the full version and the fallback is released after its pins retire

#### Scenario: No sampling beyond initialized mips

- **WHEN** a draw samples a texture resident at the `FALLBACK` level
- **THEN** the bound view and sampler LOD are limited to the fallback mip range and no uninitialized mip is read

#### Scenario: Upgrade does not stall the frame

- **WHEN** the `FULL` upload is still in flight
- **THEN** the frame continues drawing with the compatible `FALLBACK` version rather than blocking on the upload

### Requirement: Texture reads are asynchronous, prioritized and droppable

Texture payload reads SHALL execute off the bridge/main thread on a dedicated streaming path with a defined priority order. Each read SHALL carry the pinned product generation and the requested residency level. Results SHALL be applied on the main thread, and a result whose desired level, asset revision or device epoch changed before application SHALL be dropped without publishing. Streaming reads SHALL NOT block the asset loader pool or the cook pool.

#### Scenario: Required upgrade outranks prefetch

- **WHEN** an immediately visible texture needs `FULL` while a prefetch texture is queued
- **THEN** the visible upgrade is read before the prefetch

#### Scenario: Stale result is discarded

- **WHEN** a read completes after the view moved away or the asset revision changed
- **THEN** the result is dropped on apply and no residency version is published

#### Scenario: Header load is not starved

- **WHEN** many large texture reads are queued
- **THEN** asset header deserialization on the loader pool continues to make progress and is not blocked behind streaming reads

#### Scenario: Pinned generation is stable

- **WHEN** a background read spans a product group generation change
- **THEN** it reads from the generation pinned at request time and does not mix bytes from different generations

### Requirement: Streaming enforces read, upload and resident budgets

The streamer SHALL enforce separate budgets for CPU read bytes per frame, concurrent reads, staging/inflight upload bytes, image creates per frame, a hard resident GPU byte cap and resident texture count. The cap SHALL be derived in order: an explicit project override; otherwise the device memory query (`availableBytes * fraction`, clamped to min/max and never above `availableBytes`); otherwise the platform fallback. The device query SHALL be low-frequency and the last valid snapshot reused; an invalid query SHALL use the fallback and report the cap source. Admission SHALL defer work rather than exceed a budget, and the resident cap SHALL NOT be overshot. When the resident budget is exceeded, the streamer SHALL evict eligible versions using least-recently-used order with priority and reclaimable-size tie-breakers.

#### Scenario: Read budget defers work

- **WHEN** admitting the next texture read would exceed the read bytes budget for the frame
- **THEN** the read is deferred to a later frame and the deferral is recorded in statistics

#### Scenario: Resident budget triggers eviction

- **WHEN** publishing a newly resident texture would exceed the resident GPU budget
- **THEN** the streamer evicts eligible unpinned versions until the new version fits, or defers the new residency if no candidate exists

#### Scenario: Cap derives from device memory

- **WHEN** no project override is set and `Device::QueryMemoryInfo` returns a valid budget
- **THEN** the cap is clamped to min/max, never exceeds `availableBytes`, and statistics report the memory source and available bytes

#### Scenario: Project override wins

- **WHEN** a project sets an explicit resident cap override
- **THEN** that cap is used regardless of the device query, within the documented hard-ceiling semantics

#### Scenario: Memory query unavailable

- **WHEN** the device memory query is unsupported or invalid
- **THEN** the streamer uses the platform fallback cap, reports the fallback source, and still enforces the hard ceiling

#### Scenario: Unified memory device

- **WHEN** the device reports unified memory
- **THEN** the streamer uses the lower UMA fraction rather than the discrete-GPU fraction

#### Scenario: Memory query is not per-frame

- **WHEN** the streamer needs the cap on a steady-state frame
- **THEN** it reuses the last valid memory snapshot and refreshes only at startup, device restore or the configured interval

#### Scenario: No silent overshoot

- **WHEN** no eviction candidate is eligible and the resident budget is full
- **THEN** the streamer defers the new residency and reports pressure instead of exceeding the configured budget

#### Scenario: Over-quality version frees memory

- **WHEN** the desired level is `FALLBACK`, a compatible `FULL` version is resident, the budget is full, and the full version is unpinned
- **THEN** the streamer evicts the `FULL` version after its pins retire and keeps the `FALLBACK` version

#### Scenario: Needed version is protected

- **WHEN** the only compatible version satisfying a visible draw is a candidate for eviction
- **THEN** the streamer keeps it and defers other admissions instead of removing the only usable version

#### Scenario: Upload budgets are shared with the renderer

- **WHEN** fallback and full uploads compete with other resource uploads
- **THEN** they use the existing renderer upload budgets and defer reasons rather than a parallel unbudgeted upload path

### Requirement: Non-streamable textures remain fully resident

UI textures, font atlases, icons, textures below the configured size threshold and assets marked always-resident SHALL bypass streaming and use the existing full-payload load path. Per-asset streaming hints SHALL be validated; an invalid hint SHALL fall back to defaults and report a diagnostic rather than failing the load. A shader/material UV-channel or density override MAY be supplied through the extensible hint and is used when present; no fixed material schema or editor UI is required in the first slice.

#### Scenario: UI texture is not streamed

- **WHEN** a UI or font texture is referenced
- **THEN** it is loaded fully and is never selected for streaming eviction

#### Scenario: Always-resident override

- **WHEN** an asset marks a texture as always-resident
- **THEN** the texture bypasses distance/mip streaming and remains resident for the process lifetime

#### Scenario: Invalid hint does not fail the asset

- **WHEN** an asset declares an unsupported streaming hint
- **THEN** the streamer uses the default policy and reports a diagnostic without failing the texture load

### Requirement: Streaming validates format and platform support

Before admitting a texture, the streamer SHALL validate that the cooked product format is supported by the active device and backend. A product whose format is unsupported (for example ASTC on a device/backend without ASTC support) SHALL produce an explicit unsupported error and SHALL NOT be uploaded or silently converted.

#### Scenario: Compressed product is admitted

- **WHEN** the mounted product is BC7 on a supporting desktop device or ASTC on a supporting mobile device
- **THEN** the streamer admits it and the renderer uploads the block-compressed image

#### Scenario: Unsupported format is rejected

- **WHEN** the mounted product uses ASTC while the active device reports no ASTC support
- **THEN** the load fails with an explicit unsupported-format error and no partial residency is published

### Requirement: Streaming failures degrade safely

A missing product, read failure or upload failure SHALL transition the texture to an explicit failed state, preserve any previously resident compatible version, and report the error. The streamer SHALL NOT crash, spin, or silently substitute a different asset or format. Retry SHALL be bounded and driven by an explicit request or asset change.

#### Scenario: Read failure keeps the fallback

- **WHEN** reading the `FULL` payload fails after a `FALLBACK` version is resident
- **THEN** the fallback remains bound and the failure is reported

#### Scenario: Missing product fails explicitly

- **WHEN** a referenced texture has no product in the mounted bundles
- **THEN** the texture reports a failed state with the asset identity and no residency is published

### Requirement: Streaming is observable and configurable

The streamer SHALL expose a statistics snapshot (resident bytes, budget, fallback/full counts, pending reads and uploads, evictions, dropped stale results, deferrals and read latency) and a configuration object for budgets, thresholds, hysteresis frames, fallback fraction and priority weights. Configuration SHALL be registered through the engine reflection metadata and edited through the generic reflected form; runtime overrides SHALL be available through named CVars.

#### Scenario: Debug overlay reads statistics

- **WHEN** the editor debug overlay requests streaming statistics
- **THEN** it receives a consistent snapshot without touching worker threads or GPU state

#### Scenario: Config is editable through reflection

- **WHEN** streaming configuration is edited in the editor
- **THEN** the form is generated from reflected properties and changes are applied through the command service

#### Scenario: Runtime tuning

- **WHEN** a streaming CVar is changed at runtime
- **THEN** the new value is observed by the streamer at the next frame boundary without recreating the renderer

### Requirement: Residency mechanism is backend-replaceable

The streamer SHALL separate desired-set, priority and budget policy from the residency mechanism through an `ITextureResidencyBackend` that reports a `ResidencyGranularity`. This change SHALL implement `WHOLE_TEXTURE` only; `PAGE` is reserved for the separate virtual-texturing change. The policy, catalog, budget and statistics SHALL remain backend-agnostic so a page backend can be added without rewriting them. This change SHALL NOT set `sparseBinding` or create sparse images.

#### Scenario: Whole-texture backend

- **WHEN** the streamer starts with the shipped backend
- **THEN** `ResidencyGranularity::WHOLE_TEXTURE` is reported and residency uses fallback/full images through the catalog

#### Scenario: Page backend is a seam

- **WHEN** a test substitutes a fake `PAGE` backend
- **THEN** desired-set selection, priority, budget and catalog behavior remain unchanged and only the residency mechanism differs

#### Scenario: Granularity is observable

- **WHEN** streaming statistics are requested
- **THEN** the active residency granularity and backend are reported

#### Scenario: No sparse path in this change

- **WHEN** the shipped backend runs
- **THEN** it does not set `sparseBinding` and does not create sparse images; those belong to the separate VT change

### Requirement: Ownership and threading are explicit

Selection and result application SHALL occur on the main thread. GPU images and catalog entries SHALL be created and modified only by the renderer coordinator. Worker tasks SHALL hold pinned product snapshots and immutable metadata only. Release SHALL go through the resource catalog and SHALL wait for frame pins and GPU retirement before memory is reclaimed.

#### Scenario: Apply on the main thread

- **WHEN** a background read completes
- **THEN** its result is enqueued and applied by the main thread before any GPU upload is requested

#### Scenario: Release respects GPU lifetime

- **WHEN** an evicted version is still referenced by an in-flight submission
- **THEN** the catalog keeps it alive until the submission retires even though it is no longer desired
