## 1. Persistent ownership

- [x] 1.1 Move Clip schema, serialization and conversion into Animation assets with compatible public headers and unchanged persisted identities.
- [x] 1.2 Consolidate Clip/Graph production sources into Animation.Assets.Static and transfer unique metadata ownership to Animation.GraphAssets.
- [x] 1.3 Update dependent targets, metadata consumers and host/template manifests while retaining one compile owner per source.

## 2. Runtime and tools

- [x] 2.1 Move the Clip source into Animation adaptor and implement Animation.World-owned publication, conflict rejection, rollback, drain and repeated-session cleanup.
- [x] 2.2 Move Clip builder and editor integration into Animation; keep Content WorldBuilder and remove obsolete Clip-only Content targets and registration.
- [x] 2.3 Keep assets/metadata and development Graph/Clip builders available with SKY_BUILD_ANIMATION=OFF; gate World and its dependent editor integration separately.
- [x] 2.4 Update focused compatibility, metadata and configuration tests and reconcile stale active ownership references without completing unrelated workflow acceptance.

## 3. Concentrated validation

- [x] 3.1 After the planned migrations, run source ownership/configuration checks and build affected real libraries, modules and tests in the existing Windows build.
- [x] 3.2 Verify old Clip round trips/sampling, metadata-only cook, provider conflicts/rollback/restart and retained-request lifetime.
- [x] 3.3 Verify the OFF asset/cook configuration and ON World configuration; record remaining platform limitations and review the final diff without committing or archiving.
- [x] 3.4 Verify failed competing editor initialization and cleanup preserve the active Clip summary/document providers, then verify retry after the active session shuts down.
