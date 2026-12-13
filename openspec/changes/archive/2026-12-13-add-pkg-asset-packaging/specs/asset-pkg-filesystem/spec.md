## ADDED Requirements

### Requirement: Read-only pkg container with a validated TOC

A `.pkg` SHALL be a read-only container with a versioned header recording `packageId`, `volumeIndex`, and `volumeCount`, and a table of contents whose entries record the canonical relative path, data offset, byte size, compression method, checksum, and alignment, with normalized paths and deterministic entry order.

#### Scenario: Valid container is indexed
- **WHEN** a `.pkg` with a valid header and TOC is opened
- **THEN** every entry SHALL be addressable by its canonical relative path

#### Scenario: Corrupt container is rejected safely
- **WHEN** the magic, version, TOC bounds, or an entry checksum is invalid
- **THEN** opening the container SHALL fail with an error (no crash, no partial/garbage reads)

#### Scenario: Deterministic rebuild
- **WHEN** the same input files are packed twice
- **THEN** the produced `.pkg` SHALL have identical entry order and content bytes

### Requirement: PackageFileSystem implements the existing read interface

`PackageFileSystem` SHALL implement the existing `IFileSystem` seam and `PackageFile` SHALL implement `IFile` without changing their method signatures, and the filesystem SHALL be read-only so `IsReadOnly()` returns true, `CreateOrOpenFile` returns null, and write/rename/lock/remove operations report unsupported.

#### Scenario: Read a file
- **WHEN** a caller opens an existing entry and calls `ReadData`/`ReadBin`/`ReadString`
- **THEN** the returned bytes SHALL equal the bytes stored in the container

#### Scenario: Positional reads
- **WHEN** a caller reads a sub-range or obtains a readable archive for an entry
- **THEN** the read SHALL be served from that entry's `[offset,size)` slice without reading unrelated entries (materializing one entry is allowed)

#### Scenario: Missing entry
- **WHEN** `FileExist`/`OpenFile` is called for a path not in the TOC
- **THEN** it SHALL return false/null without crashing

#### Scenario: Writes are refused
- **WHEN** a caller calls `CreateOrOpenFile` or a write operation on the pkg filesystem
- **THEN** it SHALL return null/unsupported and SHALL NOT modify the container

### Requirement: Sub-path views and unique identity

`PackageFileSystem::CreateSubSystem(prefix, false)` SHALL return a read-only view rooted at `prefix` in the same container, and `GetPath()` SHALL return a value that uniquely identifies the container plus the current prefix so path-keyed caches do not collide.

#### Scenario: Mount a product bundle sub-path
- **WHEN** the runtime calls `CreateSubSystem("products/common", false)` on the bundle pkg filesystem
- **THEN** the returned view SHALL resolve `product.index` and `<uuid>.bin` paths relative to that prefix

#### Scenario: Distinct cache identities
- **WHEN** two views of the same container (or different containers) are queried for their path
- **THEN** they SHALL return distinct identity strings

### Requirement: Runtime mounts a pkg at the bundle root

When a `.pkg` is present at the platform bundle root, `Platform::GetBundleFileSystem()` SHALL return a filesystem that serves the container contents, optionally composed as `MultiFileSystem{pkg, native}` with working `CreateSubSystem`/`GetPath`, and the desktop `GameApplication` SHALL mount product bundles from the bundle filesystem rather than the work filesystem.

#### Scenario: Desktop package run
- **WHEN** the launcher starts next to `resource.meta` and `resourceNNN.pkg`
- **THEN** `products/bundles.json`, product indexes, product payloads, shaders, and configs SHALL be resolved from the pkg

#### Scenario: Loose build unchanged
- **WHEN** no `.pkg` is present
- **THEN** the platform SHALL return the existing native filesystem and behavior SHALL be unchanged

#### Scenario: pkg plus native override
- **WHEN** the platform composes pkg and native filesystems
- **THEN** path resolution SHALL honor the documented mount order and `CreateSubSystem` SHALL produce working views

### Requirement: Multi-volume packages are discovered and mounted together

Each package group SHALL provide a fixed-path manifest at the bundle root (`resource.meta` for configs/assets, `shader.meta` for the separate shader-cache group) describing `formatVersion`, `packageId`, `volumeCount`, and the volume file names/sizes; the runtime SHALL read every present group manifest, open all listed volumes, verify each volume header's `packageId/volumeIndex/volumeCount` is consecutive and consistent within its group, and combine the groups into one ordered filesystem, with each logical path appearing in exactly one volume and resolution succeeding across groups.

#### Scenario: Mount all volumes
- **WHEN** `resource.meta` lists `resource001.pkg`, `resource002.pkg`, `resource003.pkg`
- **THEN** the runtime SHALL open all three and make every entry across them readable through one bundle filesystem

#### Scenario: Two package groups
- **WHEN** both `resource.meta` and `shader.meta` are present
- **THEN** the runtime SHALL mount both groups so `configs/...` resolves from the resource group and `products/shaders/...` from the shader group

#### Scenario: Missing or mismatched volume
- **WHEN** a listed volume is absent or its `packageId`/version/index does not match the manifest
- **THEN** mounting SHALL fail with an explicit error and SHALL NOT serve a partial package

#### Scenario: Single-volume package
- **WHEN** `resource.meta` lists one volume
- **THEN** the runtime SHALL mount it exactly like a single-container package

#### Scenario: Manifest is the discovery entry
- **WHEN** the bundle filesystem cannot enumerate directories (e.g. Android assets)
- **THEN** the runtime SHALL discover volumes solely from `resource.meta` by fixed path
