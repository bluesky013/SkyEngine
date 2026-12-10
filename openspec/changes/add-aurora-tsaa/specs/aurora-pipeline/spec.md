## ADDED Requirements

### Requirement: Opt-in native-resolution TSAA settings
Aurora SHALL expose None/TSAA through existing reflected scene settings, defaulting missing fields to None. TSAA SHALL require HDR, single-sample, equal input/output resolution and exclusive scene-color ownership. Invalid raw enums (including END), nonfinite/out-of-range settings or unsupported combinations SHALL fail explicitly before jitter/history mutation and preserve prior settings. Editing SHALL use the existing metadata owner, reflected panels and undo commands.

#### Scenario: Legacy scene and disabled path
- **WHEN** a scene omits TSAA settings or selects None
- **THEN** the existing projection/output behavior is preserved and no TSAA passes or history resources are allocated

#### Scenario: Invalid or unsupported request
- **WHEN** an external integer equals END or overflows the enum range, a parameter is nonfinite, or TSAA is requested with MSAA or non-HDR output
- **THEN** validation fails explicitly without overwriting the active valid settings or introducing jitter

#### Scenario: Deterministic owned settings payload
- **WHEN** equivalent public settings have different object padding, or an owned payload contains an invalid statistics integer
- **THEN** encoding uses only explicit field values and produces identical bytes for equivalent settings, while decoding accepts only statistics values 0 or 1 and validates TSAA integers before enum or bool conversion

### Requirement: Stable-grid temporal reconstruction
TSAA SHALL reconstruct linear HDR on an unjittered grid. Top-left View-local UV SHALL use `u_j=u_0+jitterUV`, `motion=previousUnjitteredUV-currentUnjitteredUV`, current sample `u+currentJitterUV` and history sample `u+motion`. Accepted sampling SHALL follow a deterministic per-view sequence without accumulating jitter into the authored camera.

#### Scenario: Static view with nonzero jitter
- **WHEN** an unchanged surface and camera are rendered with different jitter samples
- **THEN** their unjittered motion is zero and reconstruction stays aligned with the stable output grid without applying previous jitter a second time

#### Scenario: Backend output mapping
- **WHEN** the same fixture runs with different supported clip mappings, surface transforms or nonsquare extents
- **THEN** a positive logical displacement reprojects consistently and the output contains no backend-dependent Y inversion

### Requirement: Validated motion and disocclusion
Motion, expected previous-camera linear depth and validity SHALL describe the current visible surface. Rigid/skinned motion SHALL use current and selected-history transforms/poses, matching color-pass coverage, deformation, alpha test and depth behavior. Missing previous data, incompatible topology/resources, resets or unsupported motion SHALL invalidate affected coverage. Validation SHALL compare expected and historical depth in the same space and reject incompatible or out-of-bounds samples.

#### Scenario: Material states cannot partially overwrite motion metadata
- **WHEN** a compatible motion technique is matched to an opaque draw by full Scene/Entity identity
- **THEN** the motion pass replaces all metadata channels without blending, duplicate motion identities fail explicitly, and blended or depth-incompatible opaque input uses conservative current-only fallback

#### Scenario: Moving skinned object after a skipped view update
- **WHEN** a skinned object has advanced while its view was not rendered
- **THEN** its motion uses the pose stored with the selected accepted history rather than the immediately preceding simulation pose

#### Scenario: Newly revealed or replaced surface
- **WHEN** a pixel becomes disoccluded, an object teleports, or topology is incompatible with its previous version
- **THEN** history contribution is zero for affected coverage and current reconstruction supplies the output

#### Scenario: Missing coverage-compatible motion program
- **WHEN** a visible draw cannot provide valid motion or a reliable invalid-coverage mask
- **THEN** the view rejects history for that frame and reports the reason instead of treating the surface as stationary

#### Scenario: Pure sky
- **WHEN** the view contains only background sky
- **THEN** all temporal inputs are initialized, infinite background reprojection uses camera rotation without translation and clear depth is not interpreted as a finite surface

### Requirement: HDR history filtering and finite output
TSAA SHALL hard-reject invalid history, then clip valid history to a finite current-neighborhood bound and reduce its weight for motion, luminance changes and reactive inputs. Stored history SHALL remain unsharpened scene-linear HDR; sharpening SHALL affect display only. Nonfinite data SHALL NOT propagate into future history; invalid current reconstruction without finite fallback SHALL produce finite black and invalid history status.

#### Scenario: Zero variance and extreme lighting
- **WHEN** a constant neighborhood or extreme/nonfinite lighting input reaches resolve
- **THEN** clipping avoids division by zero/NaN, produces finite output and hard-invalid pixels receive zero historical contribution

#### Scenario: Sharpening toggle
- **WHEN** sharpening changes while scene inputs remain the same
- **THEN** the stored temporal history remains unsharpened and the toggle cannot recursively amplify detail or ringing

### Requirement: Scene extension temporal response
Extensions SHALL declare Stable, Reactive or Unknown behavior. Reactive response SHALL be bounded per pixel and combined conservatively; active Unknown contributors SHALL trigger a diagnostic current-only fallback. Particle/weather integration SHALL explicitly handle transparent precipitation, additive effects and changing media; opaque motion alone SHALL NOT establish their history validity.

#### Scenario: Transparent particle over stationary geometry
- **WHEN** a moving transparent/additive particle changes scene color without writing opaque depth
- **THEN** its response reduces or rejects history over its coverage while unrelated stable coverage can continue accumulating

#### Scenario: Unintegrated extension
- **WHEN** an active extension supplies neither valid temporal behavior nor a response mask
- **THEN** the view rejects history for the frame and exposes the fallback reason; this is not counted as completed particle/weather integration

### Requirement: Shared scene attachment preservation
Extension Build callbacks SHALL preserve prior contributions to borrowed color, depth and optional temporal response:
- Raster/Fullscreen attachments SHALL use LOAD/STORE.
- Shared inputs SHALL NOT be resolve or buffer-to-image copy destinations.
- Compute/Custom SHALL use READ or preserving READ_WRITE; WRITE SHALL fail.

READ_WRITE SHALL obey existing usage, format and backend checks without adding storage-image support. Violations SHALL fail construction without publishing the temporal candidate.

#### Scenario: Overlapping reactive contributors
- **WHEN** two extensions contribute responses over partially overlapping coverage
- **THEN** the combined mask preserves both contributors' exclusive coverage and their conservative overlap response, and a later extension cannot clear or discard that mask

#### Scenario: Resolve or copy bypass attempt
- **WHEN** an extension uses shared scene color, depth or temporal response as a color/depth resolve destination or buffer-to-image copy destination
- **THEN** construction rejects the operation even if its source and destination otherwise have compatible formats and extents

#### Scenario: Programmable preserving access
- **WHEN** an extension declares Compute/Custom access to a shared scene input
- **THEN** READ and preserving READ_WRITE continue through normal graph validation, while WRITE is rejected because it does not consume existing contents

#### Scenario: Recovery after destructive shared write
- **WHEN** a frame is rejected for clearing, discarding, resolving, copying or write-only overwriting a shared scene input and a later frame supplies valid contributions
- **THEN** the failed candidate does not advance accepted history or phase, and the valid frame preserves the complete combined response coverage

### Requirement: Exposure and editor composition isolation
TSAA SHALL follow scene-color extensions and precede exposure/tone mapping and editor overlays. `MeasureSceneColor` SHALL run after all matching Build callbacks only on HDR paths, reading current color/depth/optional response before TSAA and sharpening. Writes through Raster/Fullscreen, Copy, Compute or Custom, including resolve destinations and READ_WRITE, SHALL fail. The callback MAY create independent outputs but SHALL NOT retain borrowed context/stage or add a submit/wait owner. It SHALL NOT enable automatic exposure; Histogram, if provided by its owning change, SHALL meter this current HDR. Selection/gizmo/UI SHALL stay outside history; depth-tested overlays SHALL use matching unjittered depth/projection.

History SHALL preserve scene units. `TsaaParams.exposure.xy` SHALL hold Pcurrent and selected-history P. History SHALL receive Pcurrent/Pprevious exactly once before luminance comparison, clipping and blend; current color and stored output SHALL NOT receive the ratio again. Both P values SHALL be finite and positive and the ratio finite, otherwise history SHALL be hard-rejected. Production P=1 SHALL NOT imply dynamic pre-exposure support.

#### Scenario: Exposure changes with unchanged scene radiance
- **WHEN** manual EV or automatic adapted EV changes
- **THEN** TSAA keeps its compatible unexposed history, exposure is applied once at display, and the meter does not read accumulated or sharpened output

#### Scenario: Pre-exposure scaling
- **WHEN** equivalent physical radiance is stored with different valid current/previous pre-exposure multipliers
- **THEN** history is converted using Pcurrent/Pprevious before clipping/blending and physical reconstruction is unchanged within numerical tolerance

#### Scenario: Invalid pre-exposure metadata
- **WHEN** either multiplier is nonfinite/nonpositive or their ratio overflows
- **THEN** the pixel has zero historical contribution and reports INVALID_HISTORY unless an earlier hard rejection has already determined its reason

#### Scenario: Meter reads final current HDR
- **WHEN** multiple extensions contribute scene color while TSAA, sharpening or display exposure settings change
- **THEN** measurement reads the same current HDR after the last contributor, before temporal accumulation, sharpening and display exposure, and the None HDR path can use the same hook

#### Scenario: Meter attempts to modify temporal inputs
- **WHEN** a measurement callback declares a write to current scene color, depth or temporal response
- **THEN** frame construction fails explicitly without publishing its temporal candidate, and a subsequent valid frame resumes the accepted history and phase

#### Scenario: Non-HDR composition
- **WHEN** a View uses non-HDR None output
- **THEN** scene-extension Build callbacks still run but MeasureSceneColor is not invoked, and enabling a valid HDR path restores measurement

#### Scenario: Editor selection and picking
- **WHEN** a selected object is displayed while TSAA jitter changes
- **THEN** its outline/gizmo/UI do not enter history, depth-tested overlays use matching stable depth, and picking retains its existing unjittered snapshot/token contract

### Requirement: TSAA evidence and diagnostics
Diagnostics SHALL expose jitter/phase, motion validity, depth rejection, reactive response, history weight and reset/fallback reason. `SceneTsaaDebug::REJECTION_REASON=7` SHALL preserve modes 0–6. The following reason values and tone-map-input RGB palette SHALL remain stable; END=9 SHALL be invalid, and display colors SHALL still pass through the display transform.

| Value | Reason | RGB |
| --- | --- | --- |
| 0 | ACCEPTED | (0,0.5,0) |
| 1 | NO_HISTORY | (0,0,0) |
| 2 | INVALID_CURRENT | (1,0,1) |
| 3 | INVALID_MOTION | (1,1,0) |
| 4 | OUT_OF_BOUNDS | (0,0,1) |
| 5 | INVALID_HISTORY | (0,1,1) |
| 6 | DEPTH_MISMATCH | (1,0,0) |
| 7 | REACTIVE | (1,0.5,0) |
| 8 | UNKNOWN_RESPONSE | (1,1,1) |

Each pixel SHALL report its first hard rejection in this order: INVALID_CURRENT, NO_HISTORY, UNKNOWN_RESPONSE, INVALID_MOTION, OUT_OF_BOUNDS, INVALID_HISTORY, DEPTH_MISMATCH, REACTIVE. INVALID_CURRENT SHALL include nonfinite values in current-footprint color or reduced response. All four bilinear taps, including zero-weight taps, SHALL be checked; nonfinite historical color, nonfinite/negative historical depth or invalid pre-exposure SHALL precede depth mismatch. Background/geometry class mismatches SHALL report DEPTH_MISMATCH. Reactive=1 SHALL reject only after earlier checks; partial response MAY reduce weight while reporting ACCEPTED. ACCEPTED SHALL mean hard checks passed, not positive weight. Whole-View fallback for missing coverage-compatible motion SHALL report UNKNOWN_RESPONSE once compatible history exists.

`settings.tsaa.statistics`, default false, SHALL request an independent RGBA8_UNORM image encoding (reason/255, final history weight, finite-valid motion as 0/1, 1), bypassing tone mapping and history. Completion SHALL identify `feature=Name("scene.tsaa")`, full ViewId and actual extent. Its 256 raw-red bins SHALL sum to width*height; raw-byte channel sums SHALL yield approximate weight mean Gsum/(255*width*height), motion count Bsum/255 and alpha sum 255*width*height. Motion validity SHALL remain independent of history acceptance. Frozen uint64 metadata SHALL include historyBytes, historySlots, snapshotBytes, phase, resetReason, historyBudgetBytes, snapshotBudgetBytes, historyBytesHighWater, historySlotsHighWater and snapshotBytesHighWater. Pool/snapshot counters SHALL represent Scene-feature aggregate logical resources, never a sum across View samples or physical GPU memory.

High-water counters SHALL update on every growth, including when statistics are disabled: color allocation counts bytes before depth succeeds; only complete color/depth pairs count slots; each inserted candidate object counts snapshot storage even if the candidate later fails. Release/discard/Reset/context replacement SHALL NOT lower peaks; only a new SceneTsaaRenderer starts at zero. Peaks SHALL obey 512 MiB history/64 MiB snapshot budgets and SHALL NOT imply cumulative allocations, mode-exclusive peaks or physical residency.

Acceptance SHALL record numerical/lifecycle tests, actual native paths, reproducible static/dynamic images and per-pass/total incremental GPU and memory cost. Timed samples SHALL exclude diagnostic image/copy/readback work. Unavailable platforms SHALL remain unverified.

#### Scenario: Overlapping rejection conditions
- **WHEN** a pixel has no accepted history and also has unknown response or invalid motion, or a history footprint contains both nonfinite data and mismatching depth
- **THEN** the first pixel reports NO_HISTORY and the second reports INVALID_HISTORY, while both have zero historical contribution

#### Scenario: Raw diagnostic data is independent of display
- **WHEN** rejection display, sharpening or exposure changes while the same resolve inputs are measured
- **THEN** completion histogram and channel sums describe the raw diagnostic encoding rather than tone-mapped display colors, and the metadata remains the value frozen for that frame

#### Scenario: Unsampled allocation and failed candidate remain observable
- **WHEN** allocations grow during frames without statistics, or a candidate fails after allocating color or adding snapshot objects and the renderer later resets
- **THEN** a subsequent diagnostic sample retains the reached logical byte and snapshot peaks, while incomplete color/depth pairs do not inflate the complete-slot peak

#### Scenario: Quality and cost report
- **WHEN** TSAA implementation is proposed for acceptance
- **THEN** evidence includes None/TSAA/reference sequences, disocclusion and ghosting/sharpness checks, warm median/p95 GPU costs and bounded multi-view memory at declared resolutions/backends
