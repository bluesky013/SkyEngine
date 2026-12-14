## MODIFIED Requirements

### Requirement: SVG icon rasterization through the DDC
Editor SVG icon rasterization SHALL use the private Sandbox `UiIconCache` (`sky::Singleton<UiIconCache>` in `EditorCore`) paired with `UiIconBuilder` (`SandboxModule` / `nanosvg`) instead of Framework `DerivedDataCache`. `UiIconCache` SHALL key entries by SHA-256 of `(version, width, height, svgBytes)`, guard state with a mutex, reuse a cached `NativeFileSystemPtr`, enforce `MAX_ICON_DIM = 2048`, preserve aspect ratio when rasterizing, and persist entries via exclusive temp-file write plus atomic replace.

#### Scenario: Rasterized SVG icon hits Sandbox UiIconCache on second load
- **WHEN** the editor requests the same SVG icon bytes and dimensions twice
- **THEN** the first request rasterizes via `UiIconBuilder` and writes atomically to `ui-icons/<prefix>/<sha256>.rgba`, and the second request loads directly from `UiIconCache`

### Requirement: Resource-backed icon bake in the editor
Editor resource-backed icons SHALL be rasterized and cached through `UiIconCache` without depending on any Framework derived-data cache service.

#### Scenario: Editor icons build without Framework DerivedDataCache
- **WHEN** `SandboxModule` initializes editor icons
- **THEN** `UiIconCache` serves rasterized icons from the Sandbox private cache directory
