## ADDED Requirements

### Requirement: Asset cache candidates use authoritative planning snapshots
AssetDataBase Load SHALL parse cached source records into unpublished candidates and reconcile them against fresh directory manifest snapshots acquired under the existing writable-directory locks. Planning lock failure SHALL precede catalog publication. Matching candidates SHALL retain legacy identity fallback, mount resolution, names and dependencies under the existing directory recovery rules.

#### Scenario: Busy planning lock
- **WHEN** a directory planning lock cannot be acquired
- **THEN** Load reports the failure and preserves the previously published catalog
- **AND** cached source rows have not become queryable through the failed load

#### Scenario: Commit before planning read
- **WHEN** another worker commits generated children before Load acquires the directory planning lock
- **THEN** that Load reads the committed manifest and exposes those children on successful publication
- **AND** a snapshot warmed by cache parsing cannot replace the locked authoritative read
