## ADDED Requirements

### Requirement: Streaming bulk reads are prioritized and droppable

The asset executor SHALL provide a streaming read path distinct from header deserialization and cook submission. Streaming reads SHALL accept a priority, carry the pinned product generation, run off the main thread, and expose a way to discard a pending or completed result whose request is no longer desired. Dropping a result SHALL NOT cancel or corrupt an already-pinned generation, SHALL NOT block the loader pool, and SHALL be covered by the wait-for-all used before flushing persistent state. In-flight work SHALL NOT be preempted; a stale result is discarded at the consumer.

#### Scenario: Priority ordering

- **WHEN** two streaming reads are pending with different priorities
- **THEN** the higher-priority read is started first when capacity becomes available

#### Scenario: Dropped result does not publish

- **WHEN** a streaming read result is discarded before the consumer applies it
- **THEN** no payload is published and the pinned generation is released when its references retire

#### Scenario: Loader pool is not blocked

- **WHEN** streaming reads saturate their lane
- **THEN** header deserialization on the loader pool and cook on the cook pool continue to progress

#### Scenario: Drain includes streaming

- **WHEN** persistent state is flushed while streaming reads are in flight
- **THEN** wait-for-all waits for the accepted streaming work before the flush completes

#### Scenario: Generation is stable

- **WHEN** a streaming read is accepted against a product snapshot
- **THEN** the snapshot remains pinned until the read completes or is discarded, independent of later product transactions
