## MODIFIED Requirements

### Requirement: Engine animation integration remains independently selectable

The build SHALL declare SKY_BUILD_ANIMATION as an engine option defaulting to ON independently of plugins/plugins.json. The Animation algorithm library SHALL contain both the existing algorithms and pure Graph definition/evaluation code under engine/animation/core, depend only on Core and optional ACL, and remain available when this option is OFF. Its tests SHALL be unified in AnimationTest. Separate Animation.Graph.Static and Animation.GraphTest targets SHALL remain absent. Animation.Assets.Static and the existing Animation.GraphAssets metadata module SHALL be configured independently of the World integration option. Animation.World SHALL require SKY_BUILD_ANIMATION; its dependent Animation.Editor functionality SHALL additionally require SKY_DEVELOP and SKY_BUILD_SANDBOX. Development Graph and Clip builders SHALL be independently consumable under the supported development/platform configuration without requiring Animation.World. Targets SHALL be configured after their dependencies and before host dependency binding. Each production source SHALL retain exactly one compilation owner.

#### Scenario: Animation integration enabled
- **WHEN** animation integration, developer facilities and Sandbox are enabled
- **THEN** Animation.Assets.Static, Animation.GraphAssets, Animation.World, Animation.Builder and Animation.Editor SHALL be configured from engine/animation with compatible public includes and the existing external module names

#### Scenario: Algorithm without integration
- **WHEN** SKY_BUILD_ANIMATION is OFF
- **THEN** Animation and AnimationTest SHALL remain available, Animation assets/metadata SHALL remain available, supported development builders SHALL remain independently consumable, and the World integration and its dependent editor functionality SHALL be absent

#### Scenario: Engine option survives plugin manifest changes
- **WHEN** a build is configured with SKY_BUILD_ANIMATION=OFF and the plugin manifest subsequently changes
- **THEN** the explicit engine option SHALL remain OFF and ModuleManager::GetBuildOption SHALL report false for SKY_BUILD_ANIMATION rather than an unknown option

#### Scenario: Module packaging remains stable
- **WHEN** an enabled animation module is packaged statically or dynamically
- **THEN** the existing Animation.GraphAssets, Animation.World, Animation.Builder and Animation.Editor entry names SHALL remain usable, updated metadata/runtime dependencies SHALL match the new owners, and no animation plugin registration SHALL be required
