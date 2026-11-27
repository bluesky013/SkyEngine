## MODIFIED Requirements

### Requirement: Content 模块与 adaptor / builder 分层
Content SHALL own World and Curve asset schemas, source/product codecs, conversion and persistent handlers. Core SHALL own generic Curve data and evaluation. Framework SHALL retain World entities and asset infrastructure without including or linking Content implementations. Existing World/Curve asset identities and serialized layouts SHALL remain unchanged. Content SHALL separate asset, World adaptor, builder and editor targets; builder SHALL NOT depend on World sessions or editor. Animation SHALL retain Clip/Graph/Skeleton assets and providers in its own assets/adaptor targets, independently of Content.

#### Scenario: Foundation asset consumers
- **WHEN** a consumer loads World or Curve products
- **THEN** it SHALL consume Content assets with Content.Metadata activated, without requiring builder or editor targets

#### Scenario: Invalid World reconstruction
- **WHEN** World source decoding or product instantiation fails
- **THEN** the operation SHALL report an explicit diagnostic and preserve the caller's previous valid World
