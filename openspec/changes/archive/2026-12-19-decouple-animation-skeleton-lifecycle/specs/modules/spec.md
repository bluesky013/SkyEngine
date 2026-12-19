## MODIFIED Requirements

### Requirement: Shared metadata module consumers

Aurora.Metadata and Animation.GraphAssets SHALL own their respective shared reflection and persistent asset handlers. Animation.GraphAssets SHALL uniquely own Graph, Clip and Skeleton metadata through Animation.Assets.Static; Aurora.Metadata SHALL retain Mesh/Skin and other renderer asset metadata without registering Skeleton again, and Content SHALL no longer own Clip metadata. Runtime, builder and editor modules SHALL declare dependencies on the matching owner. Animation.World SHALL publish Clip and Skeleton source services through Init/Shutdown without repeating metadata registration. Builder registration SHALL have one process definition owner and retain its callback code; runtime sessions SHALL NOT repeat registration. Content's remaining World builder SHALL retain its own single builder definition owner without depending on an animation runtime service.

#### Scenario: Content runtime and cook coexist
- **WHEN** the remaining Content builder, Animation.World and Animation.Builder load in one process
- **THEN** Animation.GraphAssets SHALL register Graph, Clip and Skeleton schema and handlers once, while each builder module registers its owned builders once through RegisterMeta

#### Scenario: Metadata without runtime
- **WHEN** an offline host loads Animation.GraphAssets and Animation.Builder
- **THEN** it SHALL obtain Graph, Clip and Skeleton persistence/cook support without constructing a World, starting a renderer or publishing animation asset sources

#### Scenario: Aurora consumes the Skeleton owner
- **WHEN** an Aurora metadata/cook/editor consumer requires Skeleton schema
- **THEN** its declared module dependencies SHALL include the Animation.GraphAssets owner rather than duplicate reflection or depend on Animation.World
