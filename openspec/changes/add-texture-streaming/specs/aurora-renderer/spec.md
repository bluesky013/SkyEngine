## ADDED Requirements

### Requirement: Production scene consumes block-compressed image products

The production scene path SHALL accept the image formats emitted by the Aurora image cook (including BC7 and ASTC in addition to RGBA8/RGBA16F) and SHALL validate and size them with the RHI block-format metadata (`GetImageFormatInfo`, `GetImageRowPitch`, `GetImageSlicePitch`). Scene conversion, byte-size accounting, FrameGraph image-copy validation and upload planning SHALL use block row/slice pitch instead of `width * height * texelBytes`. A format the device cannot sample SHALL produce an explicit unsupported-format error and SHALL NOT be silently converted.

#### Scenario: BC7 product is consumed

- **WHEN** a material references a texture whose cooked product format is BC7 on a supporting desktop device
- **THEN** the scene path accepts it, computes block-aligned sizes, and uploads it without conversion

#### Scenario: ASTC product is consumed on a supporting device

- **WHEN** a material references an ASTC product on a device that supports that ASTC block size
- **THEN** the scene path accepts and uploads it

#### Scenario: Unsupported format is rejected explicitly

- **WHEN** the product format is not sampleable by the active device or backend
- **THEN** conversion returns an explicit unsupported-format error and no payload is published

#### Scenario: Block pitch drives upload planning

- **WHEN** a compressed image is uploaded
- **THEN** copy planning uses block-aligned row and slice pitch and does not assume texel-sized rows

### Requirement: Texture residency versions expose an explicit mip range

A texture residency version SHALL declare its residency level and the mip range it exposes. `RenderResourceKey` SHALL carry the residency level (defaulting to `FULL` for existing callers), and `RenderImageLayout` SHALL identify the source mip base and exposed mip count. Material image bindings SHALL resolve a `RasterImageView` for the resident range, and sampler LOD SHALL be clamped to the exposed mip count so a shader cannot sample mips that were not uploaded.

#### Scenario: Fallback version binds a coarse range

- **WHEN** only the `FALLBACK` version of a texture is resident
- **THEN** the material binding uses the fallback view and clamps sampling to the fallback mip count

#### Scenario: Full version supersedes fallback

- **WHEN** the `FULL` version becomes resident
- **THEN** subsequent frames bind the full view and full mip range without re-resolving unrelated material resources

#### Scenario: Uninitialized mip is not sampled

- **WHEN** a shader requests a LOD beyond the resident range
- **THEN** sampling is clamped and no uninitialized mip is read

#### Scenario: Residency version completeness

- **WHEN** a residency version is published
- **THEN** all slices in its exposed mip range are uploaded and verified; a single mip still does not make the requested full residency version ready

### Requirement: Resident selection falls back and upgrades deterministically

`ResourceCatalog` SHALL select the highest compatible resident version whose product/revision/usage-variant/device-epoch match. If a resident level meets or exceeds the requested level, it SHALL prefer the highest such level (`FULL` before `FALLBACK`); otherwise it SHALL use the highest available level below the request while the requested version uploads. A released version SHALL remain alive while frame pins or GPU references exist and SHALL be reclaimed only after retirement. Selection SHALL NOT thrash between fallback and full versions when both are resident and compatible.

#### Scenario: Fallback is used while full uploads

- **WHEN** a requested `FULL` version is uploading and a compatible `FALLBACK` version is resident
- **THEN** the catalog selects the fallback for the frame rather than omitting the draw or blocking on the upload

#### Scenario: Full replaces fallback once complete

- **WHEN** the `FULL` version completes and is adopted
- **THEN** the catalog selects it and the fallback is released once its pins retire

#### Scenario: Higher resident level meets a lower request

- **WHEN** the request is `FALLBACK` and a compatible `FULL` version is already resident
- **THEN** the catalog selects the `FULL` version rather than forcing a downgrade upload; eviction may later reclaim it under budget pressure

#### Scenario: No compatible version

- **WHEN** no compatible resident version exists and the requested upload is not ready
- **THEN** the draw follows the existing skip policy and does not substitute a different asset or format

#### Scenario: Release respects GPU lifetime

- **WHEN** a version is released while an in-flight submission still references it
- **THEN** the catalog keeps the backing alive until that submission retires

### Requirement: Block-compressed uploads remain budgeted and verifiable

The resource uploader SHALL create the image with the product's actual pixel format and exposed residency chain, plan block-aligned chunks under the existing pending/inflight/creates budgets, and publish a residency version only after all required chunks are recorded, accepted and successfully completed. Unsupported formats, invalid block extents or size/pitch mismatches SHALL be rejected before consuming payload bytes.

#### Scenario: Compressed upload is chunked

- **WHEN** a compressed texture payload exceeds the per-frame upload budget
- **THEN** the uploader splits it into block-aligned chunks and reuses the same backing across frames

#### Scenario: Partial upload does not publish residency

- **WHEN** only some chunks of a residency version completed
- **THEN** the version is not published as resident or in-graph for that level

#### Scenario: Mismatched block layout is rejected

- **WHEN** the payload byte count or pitch does not match the block format and extent
- **THEN** the payload is rejected with an explicit error before any copy is recorded
