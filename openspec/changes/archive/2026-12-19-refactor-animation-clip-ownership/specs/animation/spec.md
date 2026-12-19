## ADDED Requirements

### Requirement: Clip provider belongs to the animation World session

Animation SHALL own the complete Clip asset, source, cook and editor chain. Animation.World SHALL own the Clip provider session without adding a separate resource-provider DLL. Initialization SHALL reject a conflicting provider explicitly, roll back only its own publications on failure, and preserve external owners. Shutdown SHALL withdraw its services and drain accepted work before releasing providers. Retained requests/results SHALL keep their actual operation, asset and resource owners alive after service withdrawal; DLL code residency SHALL NOT substitute for data ownership. Animation algorithms SHALL NOT depend on assets, World, builder, editor or concrete renderer implementations.

Animation.Editor SHALL only revoke view registrations acquired by its own successfully initialized session; failed initialization SHALL preserve another session's document and Clip summary providers.

#### Scenario: Conflicting Clip source
- **WHEN** Animation.World initializes while another owner already publishes the Clip interface
- **THEN** initialization SHALL fail explicitly without overwriting or unregistering the active provider

#### Scenario: Partial initialization failure
- **WHEN** World host setup fails after this session publishes the Clip source
- **THEN** this session SHALL withdraw its source and release its partial state while preserving services owned by others

#### Scenario: Retained Clip request
- **WHEN** a request or result outlives Animation.World shutdown
- **THEN** the global source SHALL be unavailable and the retained object's required data SHALL remain owned through its final use

#### Scenario: Failed editor session preserves active views
- **WHEN** a second Animation.Editor session fails initialization because another session owns the document providers
- **THEN** cleanup SHALL preserve the active session's document and Clip summary providers; after that owner shuts down, the failed session SHALL be able to retry without repeating metadata registration

#### Scenario: Stage boundary remains explicit
- **WHEN** Clip migration is complete but Skeleton migration has not been implemented
- **THEN** the remaining Aurora Skeleton provider dependency SHALL remain explicit rather than being represented as completed renderer independence
