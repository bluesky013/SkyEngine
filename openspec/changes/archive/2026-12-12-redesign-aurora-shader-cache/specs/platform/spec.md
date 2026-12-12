## ADDED Requirements

### Requirement: Machine-local platform cache path

`PlatformBase` and `Platform` SHALL provide `GetCachePath()` returning a writable, machine-local, non-roaming cache root directory (distinct from `GetUserConfigPath()`, from iCloud-backed user documents, and from ephemeral build output directories), creating the directory when writable. Windows SHALL resolve under `FOLDERID_LocalAppData\SkyEngine\Cache`, macOS and iOS SHALL resolve under `NSCachesDirectory/SkyEngine`, Linux SHALL resolve under `$XDG_CACHE_HOME/SkyEngine` (falling back to `$HOME/.cache/SkyEngine`), and Android/HarmonyOS/fallback platforms SHALL resolve under `<GetInternalPath()>/cache`.

#### Scenario: Windows uses LocalAppData instead of RoamingAppData
- **WHEN** `Platform::Get()->GetCachePath()` is queried on Windows
- **THEN** it returns a writable path under `FOLDERID_LocalAppData` (not `FOLDERID_RoamingAppData` and not the executable binary directory)

#### Scenario: iOS uses NSCachesDirectory instead of NSDocumentDirectory
- **WHEN** `Platform::Get()->GetCachePath()` is queried on iOS
- **THEN** it returns a writable path under `NSCachesDirectory` (not `NSDocumentDirectory`), suitable for rebuildable shader caches that the OS may purge

#### Scenario: Fallback when platform override is absent
- **WHEN** a platform backend does not override `GetCachePath()`
- **THEN** `PlatformBase::GetCachePath()` derives `<GetInternalPath()>/cache` when `GetInternalPath()` is non-empty, or returns empty string when unavailable
