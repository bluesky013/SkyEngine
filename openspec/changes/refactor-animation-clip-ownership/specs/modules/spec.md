## MODIFIED Requirements

### Requirement: Shared metadata module consumers

Aurora.Metadata and Animation.GraphAssets SHALL own their respective shared reflection and persistent asset handlers. Animation.GraphAssets SHALL uniquely own Clip and Graph metadata through Animation.Assets.Static; Content SHALL no longer own Clip metadata. Runtime, builder and editor modules SHALL declare dependencies on the matching owner. Animation.World SHALL publish the Clip source service through Init/Shutdown and SHALL NOT repeat metadata registration. Builder registration SHALL have one process definition owner and retain its callback code; runtime sessions SHALL NOT repeat registration. Content's remaining World builder SHALL retain its own single builder definition owner without depending on a Clip runtime service.

#### Scenario: Content runtime and cook coexist
- **WHEN** the remaining Content builder, Animation.World and Animation.Builder load in one process
- **THEN** Animation.GraphAssets SHALL register Clip and Graph schema and handlers once, while each builder module registers its owned builders once through RegisterMeta

#### Scenario: Metadata without runtime
- **WHEN** an offline host loads Animation.GraphAssets and Animation.Builder
- **THEN** it SHALL obtain Clip and Graph persistence/cook support without constructing a World or publishing a Clip source
