## ADDED Requirements

### Requirement: Deterministic PIE Stepping and No-Camera Viewport Fallback
`PlaySession` SHALL provide bounded deterministic `Step(seconds, fixedDt)` execution that enters Play-In-Editor if currently `Editing`, advances `World::Tick` in fixed sub-steps, and leaves the session `Paused`. `EditorHostServices` SHALL expose an optional async `stepPlaySession` hook, `pie_control` SHALL support `action: "step"` with safe teardown cancellation, and `EditorRenderer` SHALL fall back to `EditorCamera` during PIE when no scene `CameraComponent` is active.

#### Scenario: pie_control step advances simulation deterministically and freezes for capture
- **WHEN** a client invokes `pie_control` with `action: "step"`, `seconds` in `(0, 10]`, `fixedDt` in `[1/240, 0.25]`, and total step count `<= 600`
- **THEN** the runtime world advances deterministically by `seconds` (using host frame-paced stepping when `stepPlaySession` is bound so async asset loads and render views settle) and transitions to `Paused` so subsequent `viewport_capture` captures the stepped frame; out-of-range `seconds`, `fixedDt`, or excessive step count SHALL return `McpErrorCode::INVALID_REQUEST`

#### Scenario: PIE without CameraComponent renders from EditorCamera
- **WHEN** Play-In-Editor is active on a scene containing no active `CameraComponent`
- **THEN** `EditorRenderer` renders using the fallback `EditorCamera` (including updates from `viewport_set_camera`) instead of a hardcoded origin camera, while scenes with an explicit `CameraComponent` continue to prioritize the scene camera
