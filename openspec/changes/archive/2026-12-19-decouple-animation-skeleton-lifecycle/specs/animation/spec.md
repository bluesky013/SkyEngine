## ADDED Requirements

### Requirement: Animation owns persistent Skeleton resources

Animation.Assets.Static SHALL own Skeleton schema, serialization, validation and conversion, and Animation.GraphAssets SHALL be the unique metadata and persistent handler owner. The Skeleton source implementation SHALL belong to Animation adaptor and its session SHALL be composed by Animation.World with the Clip provider. Asset/metadata and supported development cooking SHALL remain available independently of the World integration switch. Algorithm code SHALL remain Core-only with optional ACL and SHALL NOT depend on assets or renderer implementations.

#### Scenario: CPU animation without renderer startup
- **WHEN** Animation metadata and World modules load without Aurora.Render, IRenderer or a GPU device
- **THEN** valid Clip and Skeleton assets SHALL load, AnimationComponent SHALL evaluate a pose, and shutdown SHALL release the session cleanly

#### Scenario: World integration disabled
- **WHEN** SKY_BUILD_ANIMATION is OFF in a supported development build
- **THEN** Graph, Clip and Skeleton asset metadata and standalone builders SHALL remain usable while Animation.World is absent

#### Scenario: Compatible legacy Skeleton consumer
- **WHEN** an existing public Skeleton asset include or an existing AuroraSkeleton product is consumed
- **THEN** it SHALL resolve to the Animation owner and preserve identity, version, hierarchy, reference pose and layout signature
