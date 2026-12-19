## MODIFIED Requirements

### Requirement: Content 模块与 adaptor / builder 分层

Animation SHALL own the Clip schema, serialization, validation, conversion and source implementation in its assets/adaptor targets using Animation and Framework interfaces. `Animation.Assets.Static` SHALL contain Clip and Graph persistent implementations, and the existing `Animation.GraphAssets` module SHALL be their unique process metadata and asset-handler owner. `Animation.Builder` SHALL own Clip and Graph builders and SHALL NOT depend on the World runtime service. `Animation.World` SHALL publish and revoke `IAnimationClipSource` through Init/Shutdown without repeating reflection. Content SHALL retain WorldBuilder and its required offline builder/module targets and SHALL NOT retain Clip schema, builder, source or view ownership. Animation core SHALL remain independent of rendering and Framework implementation.

#### Scenario: Offline cook without runtime service
- **WHEN** Animation.GraphAssets and Animation.Builder load without Animation.World or a Content Clip runtime module
- **THEN** Clip and Graph schema, handlers and builders SHALL be available without starting a runtime Clip provider

#### Scenario: Runtime session restart
- **WHEN** Animation.World shuts down and initializes again
- **THEN** its Clip service SHALL be revoked and republished while the same metadata definition remains registered

#### Scenario: Content world cooking
- **WHEN** the Content builder module is loaded after Clip migration
- **THEN** WorldBuilder SHALL remain available and Content SHALL NOT register a second Clip handler or builder

## ADDED Requirements

### Requirement: Clip ownership migration preserves persisted identity

Moving Clip implementation SHALL preserve existing public includes through declarations or forwarding headers, asset type IDs, reflection names, source extensions, cooked versions and binary field semantics. A forwarding header SHALL NOT introduce another implementation or metadata registration owner.

#### Scenario: Existing Clip consumer and product
- **WHEN** a consumer uses an existing public Clip include and loads an existing valid Clip product
- **THEN** it SHALL compile against the Animation owner and retain the same channel, duration and sampling behavior
