## ADDED Requirements

### Requirement: Image products publish streaming metadata

The image builder SHALL emit `ImageAssetData` schema version 3 with streaming metadata in addition to the existing format/dimension/slice data. The product SHALL include `streamingPriority`, `alwaysResident`, `mipBias`, `fallbackMip`, and per-slice block-aligned row/slice pitch. `alwaysResident`, priority and bias SHALL come from the bundle preset overlaid by the per-asset override. Version 2 products SHALL be rejected at load with an explicit recook-required error; the builder SHALL NOT emit v2 while v3 is current. Metadata values SHALL be deterministic for the same source, target and settings.

#### Scenario: v3 product carries streaming metadata

- **WHEN** a texture is cooked with the current builder
- **THEN** the product header reports version 3, a streaming priority, the always-resident flag, mip bias, fallback mip and block-aligned slice pitch

#### Scenario: Old product requires recook

- **WHEN** a version 2 image product is loaded
- **THEN** loading fails with an explicit recook-required error instead of guessing or partially migrating

#### Scenario: Deterministic metadata

- **WHEN** the same source and target settings are cooked twice
- **THEN** the streaming metadata and slice table are identical

### Requirement: Fallback mip tail is cooked consistently

The image cook SHALL define a fallback mip boundary for streamable textures such that the coarse tail (mips `[fallbackMip, mipLevels)`) is a self-contained, block-valid mip chain that the runtime can rebase to level 0 as a smaller texture. `fallbackMip` SHALL be selected to keep the fallback tail below the configured fallback byte fraction while preserving a usable coarse extent. Textures marked non-streamable or `alwaysResident` SHALL still be cookable without a fallback tail.

#### Scenario: Fallback tail is self-contained

- **WHEN** the cook selects `fallbackMip = k`
- **THEN** slices for mips `[k, N)` are present, block aligned, and can be uploaded as mip chain `[0, N-k)` of a smaller extent

#### Scenario: Small texture has no fallback

- **WHEN** a texture is below the streaming size threshold or marked non-streamable
- **THEN** the product records no fallback tail and the runtime treats it as always-resident

#### Scenario: Always-resident override

- **WHEN** an asset override marks a texture as always-resident
- **THEN** the product records `alwaysResident = true` and no fallback tail

#### Scenario: Block pitch matches fallback slices

- **WHEN** the fallback tail is written for a BC7 or ASTC product
- **THEN** each tail slice's row/slice pitch follows the block format and its extent
