## MODIFIED Requirements

### Requirement: Framework test helpers move with FrameworkTest
`FrameworkTest` helper executables (such as `ProcessHelper`) SHALL build and deploy alongside `FrameworkTest`; the retired out-of-process cook stub `CookWorkerStub` is removed.

#### Scenario: FrameworkTest builds and deploys without CookWorkerStub
- **WHEN** `FrameworkTest` is configured and built
- **THEN** `ProcessHelper` builds cleanly and no `CookWorkerStub` target is defined

### Requirement: Existing test target names remain stable
Core and Framework unit test target names (`CoreTest`, `FrameworkTest`, `ProcessHelper`, `EditorCoreTest`, `EditorShellTest`, `Aurora.CookTest`, `Aurora.AdaptorTest`) SHALL remain stable after removing retired `CookWorkerStub`.

#### Scenario: Active test targets remain addressable by existing CMake names
- **WHEN** CI or developers build the standard test targets
- **THEN** all active test targets configure and build without referencing retired `CookWorkerStub`
