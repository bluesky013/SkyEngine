## MODIFIED Requirements

### Requirement: Shared metadata module consumers

Animation.GraphAssets SHALL uniquely own Clip/Graph/Skeleton reflection and persistent asset handlers. Aurora.Metadata SHALL own the remaining Aurora asset metadata and declare its Animation.GraphAssets dependency. Runtime, builder and editor modules SHALL declare dependencies on their metadata owner. Animation.World SHALL publish and revoke the Clip/Skeleton source services through Init/Shutdown without repeating metadata registration. Animation.Builder SHALL register its Clip/Graph/Skeleton builders once per process definition; Content.Builder.Module SHALL retain only WorldBuilder. Runtime sessions SHALL NOT repeat builder registration.

#### Scenario: Animation runtime and cook coexist
- **WHEN** Animation.World and Animation.Builder load in one process
- **THEN** Animation.GraphAssets registers the shared Clip/Graph/Skeleton schema and handlers once, while Animation.Builder registers its builders once through RegisterMeta
