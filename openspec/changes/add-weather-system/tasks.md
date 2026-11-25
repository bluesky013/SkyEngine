## 1. CPU foundation

- [x] 1.1 Add interface/data validation and isolated Weather build targets.
- [x] 1.2 Implement bounded command lifecycle, fixed stepping, immutable snapshots and interruptible transitions.
- [x] 1.3 Implement transactional checkpoints and meaningful CPU regression tests.

## 2. Assets and metadata

- [x] 2.1 Add versioned validated preset/checkpoint codecs with truncation and boundary tests.
- [x] 2.2 Register shared reflected config/state through the sole Weather.Metadata definition owner.

## 3. World integration

- [x] 3.1 Add default-empty pre-actor subsystem publication and ordering tests.
- [x] 3.2 Add Weather World host, typed provider, reset/detach/shutdown behavior and integration tests.
- [x] 3.3 Add engine module manifests and test real module restart/shared discovery.

## 4. Verification and delivery

- [x] 4.1 Configure existing VS build, build actual Weather libraries/modules/tests and affected Framework targets.
- [x] 4.2 Run Weather CPU/assets/World/module tests, affected Framework tests and CMakeSourceOwnership.
- [x] 4.3 Validate OpenSpec, source/include/ownership rules and record implementation status and remaining render prerequisites.

## 5. Independent contract consumption

- [x] 5.1 Separate the read-only snapshot header and give shared pure helpers a single Weather.Interface compilation owner.
- [x] 5.2 Isolate simulation host headers, narrow asset dependencies and keep the concrete World host dependency private.
- [x] 5.3 Test interface-only/asset/World consumers and real modules; build and run CPU tests with integration OFF, then restore the original cache option and verify affected modules.
- [x] 5.4 Update the decoupling audit and verification with implemented boundaries and remaining rendering work.
