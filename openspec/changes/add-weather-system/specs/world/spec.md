## ADDED Requirements

### Requirement: Pre-actor subsystem publication
IWorldSubSystem SHALL provide a default-empty PreTick hook. World SHALL dispatch it after streaming and before actor Tick, followed by the existing ordinary subsystem Tick and actor PostTick order. PreTick traversal SHALL NOT imply an order among subsystems.

#### Scenario: Weather read by actors
- **WHEN** World Tick advances a Weather subsystem and an actor queries it
- **THEN** the actor observes that update's committed weather revision before any ordinary subsystem Tick

#### Scenario: Existing subsystem
- **WHEN** a subsystem does not override PreTick
- **THEN** its existing Tick behavior remains unchanged

### Requirement: Retained subsystem reset notification
IWorldSubSystem SHALL provide a default-empty OnWorldReset hook. World Reset SHALL invoke it after changing runtime identity and detaching actors, so retained subsystems can synchronously revoke state associated with the previous identity.

#### Scenario: Retained Weather session
- **WHEN** World Reset returns before another World Tick
- **THEN** the previous Weather session already rejects mutation and reports cancellation for its pending commands
