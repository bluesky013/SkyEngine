## ADDED Requirements

### Requirement: Live status-bar frame stats and Viewport Profiler HUD overlay

The editor SHALL wire `EditorShell::SetFrameStats(float fps)` from live `FrameCompleted` renderer telemetry so the status bar continuously reports real frame rate instead of `0 fps`. The editor SHALL activate `ViewportOverlayFlagBit::PROFILER` with a registered `EditorActionRegistry` toggle action and render a compact HUD overlay inside the active scene viewport using `UiSkin` and `UiTheme` tokens, displaying live FPS, CPU/GPU frame time, live vs culled passes, draw calls, active workers & parallel encode tasks, transient logical vs aliased physical VRAM (with savings percentage), and pipeline/framebuffer cache hit rates.

#### Scenario: Status bar and viewport profiler overlay update from FrameCompleted telemetry
- **WHEN** the editor renders frames and the user toggles the Profiler HUD overlay via `EditorActionRegistry`
- **THEN** the status bar displays smoothed live FPS, toggling the action flips `ViewportOverlayFlagBit::PROFILER`, and the viewport overlay renders up-to-date FrameGraph/memory/worker metrics styled exclusively with `UiTheme` and `UiSkin`

### Requirement: Docked FrameGraph Profiler panel with runtime GPU profiling toggle

The editor SHALL provide a docked FrameGraph Profiler panel registered via `EditorActionRegistry` and `DefaultPanels` that consumes `FrameCompleted` telemetry and `FrameGpuProfile` intervals. The panel SHALL display smoothed CPU phase breakdowns, per-pass GPU interval bars, full FrameGraph structural/parallelism/transient-aliasing/upload/cache counters, an interactive **GPU Timestamps** toggle invoking `IRenderer::SetGpuProfilingEnabled(bool)`, and an interactive **Aliasing Mode (`Object` / `Heap`)** toggle invoking `IRenderer::SetTransientAliasingMode(...)`, rendered strictly via `UiSkin` and `UiTheme` with no hardcoded pixel dimensions or colors.

#### Scenario: FrameGraph Profiler panel inspects live passes and toggles GPU timestamps at runtime
- **WHEN** the user opens the FrameGraph Profiler panel and toggles GPU Timestamps on and off while the viewport is rendering
- **THEN** enabling GPU Timestamps calls `IRenderer::SetGpuProfilingEnabled(true)` and populates per-pass GPU interval bars on subsequent frames without restarting the renderer, and disabling stops GPU timestamp collection cleanly
