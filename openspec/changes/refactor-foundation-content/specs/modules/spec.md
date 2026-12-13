## ADDED Requirements

### Requirement: Foundation content metadata and World sessions
Content.Metadata SHALL uniquely register World and Curve reflection and handlers during process definition creation. Content.World SHALL implement a Framework-owned World loading interface and publish/revoke it during Init/Shutdown. Framework applications SHALL consume that interface without accessing Content schemas. Builder and editor modules SHALL depend on Content.Metadata; offline cook SHALL NOT require Content.World.

#### Scenario: Competing and repeated World sessions
- **WHEN** another World loader is already published or a Content.World session restarts
- **THEN** initialization SHALL reject a competing owner, failed-session cleanup SHALL preserve the active owner, and later retry SHALL not repeat metadata registration
