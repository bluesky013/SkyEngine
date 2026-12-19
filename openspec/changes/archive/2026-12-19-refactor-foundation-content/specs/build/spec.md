## ADDED Requirements

### Requirement: Foundation content build boundaries
Curve algorithm sources SHALL compile only in Core. World/Curve asset, builder and editor production sources SHALL each have one Content implementation target owner. Framework SHALL NOT link Content, and editor infrastructure SHALL NOT link Content.Editor. Runtime foundation targets SHALL NOT depend on builder/editor implementation targets.

#### Scenario: Independent foundation build
- **WHEN** Framework and Core are built without Content tools
- **THEN** their production include/link dependencies SHALL remain independent of Content implementations and editor/cook targets
