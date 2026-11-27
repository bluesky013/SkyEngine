## ADDED Requirements

### Requirement: Content-owned foundation asset editors
World and Curve document/view implementations SHALL belong to Content editor targets. Sandbox SHALL own generic document, command, widget and shell contracts. Editor infrastructure SHALL consume World document and content-specific UI through consumer-owned interfaces, without linking Content.Editor. Existing undo, reflection-driven editing, deferred cook and provider lifetime behavior SHALL remain intact.

#### Scenario: Foundation asset editing
- **WHEN** Sandbox assembles Content editors
- **THEN** World and Curve views SHALL reuse the shared editor framework and preserve document history and provider cleanup
