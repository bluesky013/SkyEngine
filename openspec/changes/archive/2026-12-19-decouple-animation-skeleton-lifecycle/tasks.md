## 1. Prerequisite and persistent ownership

- [x] 1.1 Confirm the implemented Animation.Assets.Static, Animation.GraphAssets and Animation.World Clip contract from refactor-animation-clip-ownership.
- [x] 1.2 Move Skeleton schema, serialization and conversion into Animation assets while preserving AuroraSkeleton identity, product layout and legacy public includes.
- [x] 1.3 Transfer Skeleton handler/metadata registration to Animation.GraphAssets and update all Aurora asset/cook/editor consumers and module dependencies.

## 2. Runtime and cook boundaries

- [x] 2.1 Move the Skeleton source and its session lifecycle to Animation.World, with duplicate-owner rejection, partial rollback, retry and retained-request ownership.
- [x] 2.2 Remove Skeleton source management from Aurora runtime assembly and preserve renderer-only startup/shutdown behavior.
- [x] 2.3 Move standalone Skeleton cooking to Animation.Builder and retain the combined Aurora Mesh/Skin/Skeleton candidate validation/publication path.
- [x] 2.4 Update static/dynamic manifests, tests and current ownership references; preserve OFF-mode assets/metadata/development cooking and Core-only animation algorithms.

## 3. Concentrated validation

- [x] 3.1 Build affected production targets and run source ownership checks after both migrations rather than repeating full suites per edit.
- [x] 3.2 Verify metadata-only Graph/Clip/Skeleton cook and pure CPU World evaluation from real Clip/Skeleton assets without Aurora.Render, IRenderer or a device.
- [x] 3.3 Verify provider conflict, rollback, retry, shutdown and retained request/result cases, including renderer startup failure preserving Animation services.
- [x] 3.4 Verify Skeleton compatibility, invalid standalone/combined cook rejection, stable generated Mesh/Skin/Skeleton identities and relevant renderer regression coverage.
- [x] 3.5 Record OFF/ON configuration and regression results, validate both OpenSpec changes and review the final diff; do not commit or archive.
