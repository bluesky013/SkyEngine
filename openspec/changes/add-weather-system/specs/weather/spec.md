## ADDED Requirements

### Requirement: Engine-owned headless weather foundation
Weather SHALL live under engine/weather with separate core/assets/adaptor targets. CPU algorithms SHALL depend only on Core; no plugin, Aurora, editor or builder dependency SHALL enter the CPU target.

Shared snapshot sampling and pure validation SHALL be independently linkable through Weather.Interface without the Weather simulation implementation. Read-only snapshot headers SHALL NOT include session control or checkpoint declarations. Contract, asset and public World-adaptor include interfaces SHALL NOT expose the concrete simulation host header; asset code SHALL NOT link the simulation implementation.

#### Scenario: Independent value consumer
- **WHEN** a client links Weather.Interface and constructs a snapshot from authored values
- **THEN** sampling and physical validation work without constructing or linking a Weather session, Framework or Aurora

#### Scenario: Public integration headers
- **WHEN** an asset consumer or World-adaptor consumer uses its target's public includes
- **THEN** the concrete WeatherSession header is unavailable; the World implementation alone retains its required simulation-host dependency

#### Scenario: Integration disabled
- **WHEN** SKY_BUILD_WEATHER is disabled
- **THEN** the CPU library and its tests remain buildable and no Weather integration module is selected

### Requirement: Validated immutable weather publication
Weather SHALL validate finite physical channels, publish owning immutable global snapshots and reject invalid inputs without overwriting valid state or query output.

#### Scenario: Retained snapshot
- **WHEN** a client retains a snapshot while the session advances or stops
- **THEN** the retained values and stamp remain unchanged and finite-position batch queries use that same revision

### Requirement: Bounded stepping and continuous transitions
Weather SHALL use bounded fixed steps with visible remaining debt, publish before actors, and start an interrupted transition from the current evaluated state. Pause SHALL stop time advancement while control processing remains available.

#### Scenario: Interrupted rain transition
- **WHEN** a clear-to-rain transition is interrupted halfway by snow
- **THEN** the next transition begins at the current rain/snow/wind values without a discontinuity

#### Scenario: Oversized update
- **WHEN** elapsed time exceeds the per-update fixed-step allowance
- **THEN** only the allowed steps run and the unapplied time remains in diagnostics

### Requirement: Explicit command lifecycle
Weather SHALL reject invalid or over-capacity commands explicitly and preserve an Applied or Cancelled completion for every admitted command. Stop SHALL revoke mutation and cancel pending commands.

#### Scenario: Completion backpressure
- **WHEN** pending and undrained command outcomes consume the configured capacity
- **THEN** a new command is rejected until outcomes are drained

### Requirement: Transactional checkpoint and preset codecs
Weather SHALL validate versioned preset/checkpoint data before publication, reject truncated/invalid payloads and invalid enum boundaries, and retain the caller's previous output on failure. Checkpoints SHALL restore active transitions without serializing runtime pointers or World identity.

#### Scenario: Save during a transition
- **WHEN** a drained session is saved and restored into another initialized session
- **THEN** future equal steps produce equivalent weather while retaining the destination World's identity

### Requirement: World-scoped service lifetime and metadata
Weather SHALL expose typed World sessions without RTTI downcasts, isolate World/PIE instances and revoke stale generations. Shared reflection SHALL have one definition owner and service registration SHALL be symmetric across Init/Shutdown.

#### Scenario: Reset and retained handle
- **WHEN** the World resets or detaches
- **THEN** the previous binding is unavailable, the retained session rejects mutation, and a reset World obtains a fresh session before its actors tick
