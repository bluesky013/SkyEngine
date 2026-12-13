## ADDED Requirements

### Requirement: Export preset selects asset packaging mode

The export preset SHALL provide `assetPackaging` (`loose` default / `pkg`), `assetPackagingVolumeBytes` (0 = single volume, positive = per-volume byte limit), and `shaderCachePackaging` (`embedded` default / `separate`), listed in the manifest, modeled/reflected by the C++ export preset type, and validated by the packaging CLI, without reusing the existing `packing` field.

#### Scenario: Default remains loose
- **WHEN** a preset does not specify `assetPackaging`
- **THEN** packaging SHALL produce the existing loose layout

#### Scenario: pkg mode selected
- **WHEN** a preset specifies `assetPackaging: "pkg"`
- **THEN** packaging SHALL produce a single runtime `.pkg` instead of loose runtime files

#### Scenario: Schema conformance
- **WHEN** the manifest, the C++ reflected field set, and the CLI's preset accesses are checked
- **THEN** all three SHALL agree on `assetPackaging`

### Requirement: pkg packaging aggregates staged runtime files

In `pkg` mode, after the existing cook/stage steps, packaging SHALL aggregate the staged `configs/` and `products/` (including `products/bundles.json`, `products/asset-roots.json`, each bundle's `product.index` and payloads, and shader products) into `resourceNNN.pkg` volumes plus a `resource.meta` manifest at the platform runtime bundle root while preserving their logical relative paths.

#### Scenario: Container preserves logical layout
- **WHEN** a project is packaged in pkg mode
- **THEN** opening the container SHALL expose the same `configs/...` and `products/...` paths the loose layout used

#### Scenario: Required manifests are included
- **WHEN** the container is built
- **THEN** `products/bundles.json` and `products/asset-roots.json` SHALL be entries in the container

#### Scenario: Platform placement
- **WHEN** a pkg-mode package is produced for a supported platform
- **THEN** the `.pkg` SHALL exist at that platform's runtime bundle root

### Requirement: Configurable deterministic volume splitting

When `assetPackagingVolumeBytes` is positive, packing SHALL split entries into multiple volumes using a deterministic greedy order (canonical path order) such that each volume's file size does not exceed the limit, except that an entry larger than the limit SHALL occupy its own volume (with a warning); an entry MUST NOT span volumes. Volumes SHALL be named `resource001.pkg`, `resource002.pkg`, … (1-based, three digits), a fixed-path `resource.meta` SHALL list them, and packing SHALL fail if more than 999 volumes would be required.

#### Scenario: Split at the configured size
- **WHEN** staged content exceeds `assetPackagingVolumeBytes` and the preset selects `pkg`
- **THEN** packaging SHALL emit multiple `resourceNNN.pkg` volumes whose sizes are within the limit and whose union covers every staged file exactly once

#### Scenario: A file never spans volumes
- **WHEN** an entry would cross the current volume boundary
- **THEN** it SHALL be placed wholly in the next volume rather than split

#### Scenario: Oversized entry
- **WHEN** a single entry is larger than the configured volume limit
- **THEN** it SHALL be placed alone in its own volume and packaging SHALL log a warning

#### Scenario: Deterministic split
- **WHEN** the same staged inputs and volume limit are packed twice
- **THEN** the volume count, volume names, `resource.meta`, and per-volume entry assignment SHALL be identical

#### Scenario: Zero means single volume
- **WHEN** `assetPackagingVolumeBytes` is 0
- **THEN** packaging SHALL emit exactly one `resource001.pkg` plus `resource.meta`

#### Scenario: Manifest written last
- **WHEN** packing fails before all volumes are written
- **THEN** no `resource.meta` SHALL be left behind, so the runtime cannot mount a partial package

### Requirement: Shader cache can be a separate package group

When `assetPackaging` is `pkg` and `shaderCachePackaging` is `separate`, packaging SHALL emit a shader-cache group (`shader.meta` plus `shaderNNN.pkg`) containing `products/shaders/`, and SHALL exclude `products/shaders/` from the resource group (`resource.meta` plus `resourceNNN.pkg`). Both groups SHALL use the configured `assetPackagingVolumeBytes` limit and the per-group split rules, and the runtime SHALL mount both groups. With `embedded` (default) the shader products stay in the resource group.

#### Scenario: Separate shader group
- **WHEN** a preset selects `assetPackaging: "pkg"` and `shaderCachePackaging: "separate"`
- **THEN** `products/shaders/...` SHALL be reachable only through `shader.meta`/`shaderNNN.pkg`, and the resource group SHALL contain no `products/shaders/` entries

#### Scenario: Embedded default
- **WHEN** `shaderCachePackaging` is omitted
- **THEN** shader products SHALL remain in the resource group as before

#### Scenario: Both groups mount
- **WHEN** the runtime starts with both `resource.meta` and `shader.meta` present
- **THEN** it SHALL mount both groups so `products/shaders` resolves from the shader group while `configs`/other products resolve from the resource group

### Requirement: pkg output is deterministic and atomically replaced

Packing SHALL write to a temporary file and replace the destination atomically, remove stale `.pkg` output from previous builds, and produce identical bytes for identical staged inputs.

#### Scenario: Repeated builds are reproducible
- **WHEN** packaging runs twice from identical staged inputs
- **THEN** the resulting `.pkg` bytes SHALL be identical

#### Scenario: Stale container removed
- **WHEN** packaging reruns or switches back to `loose`
- **THEN** a previous `.pkg` SHALL NOT remain alongside the new output

### Requirement: Validation runs before packing

Product audit/validation SHALL run before packing (or be extended to read the container TOC) so invalid staged products fail the build before a container is produced.

#### Scenario: Audit failure blocks packing
- **WHEN** product audit fails for the staged bundles
- **THEN** packaging SHALL fail and SHALL NOT emit a `.pkg`

### Requirement: Development builds stay loose

Development builds (`--project`, `SKY_DEVELOP`, and on-demand shader compilation) SHALL NOT be packed into a `.pkg` and SHALL keep the existing loose layout and shader sources.

#### Scenario: Development run
- **WHEN** a project is built/run in development mode
- **THEN** runtime files SHALL remain loose and no `.pkg` SHALL be required

### Requirement: Android container is randomly readable

On Android, the `.pkg` asset SHALL be stored uncompressed (e.g. Gradle `noCompress`) so random access works, or the Android pkg backend SHALL read the whole container into memory, and the chosen behavior SHALL be documented.

#### Scenario: Random access on Android
- **WHEN** the runtime opens an entry inside an APK pkg
- **THEN** it SHALL read the entry correctly without relying on compressed-stream sequential reads
