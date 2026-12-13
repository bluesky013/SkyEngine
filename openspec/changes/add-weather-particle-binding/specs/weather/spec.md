## ADDED Requirements

### Requirement: Pure precipitation presentation mapping
Weather SHALL evaluate selected rain or snow rate, authored exposure and wind influence into independent presentation values without modifying simulation or authored settings. The evaluation SHALL reject invalid values and preserve the committed source stamp.

#### Scenario: Rain and snow bindings
- **WHEN** rain and snow emitters sample a transitioning World
- **THEN** their rates use the selected channel and authored reference rate from one committed snapshot

### Requirement: Particle bridge without implementation coupling
The Weather Particle bridge SHALL implement Particle's input interface without linking Particle World or rendering implementations. It SHALL acquire one snapshot per World batch, validate World identity/readiness, return all results transactionally and release session ownership after evaluation. Component detachment, World reset and module shutdown SHALL revoke the appropriate bindings/services.

#### Scenario: Source loss and module restart
- **WHEN** Weather is unavailable or the bridge service stops
- **THEN** required Particle inputs fail explicitly while Weather CPU simulation remains independent of rendering
- **AND WHEN** the bridge restarts with live components and a ready Weather source
- **THEN** the bindings resolve current values without duplicate reflection
