## ADDED Requirements

### Requirement: Texture residency versions describe their exposed mip chain

`Texture` and its dimension subclasses SHALL continue to own one `rhi::Image` and SHALL remain `GPU_ONLY`. A residency version SHALL be described by a residency level and a complete exposed mip chain on the resource layout/payload, without introducing a new `Texture` subclass, page manager or second image type. There SHALL be no arbitrary resident mip range: FULL is `0..N`, FALLBACK is the rebased tail `0..N-k`. A `FALLBACK` version SHALL be a smaller image whose `[k, N)` tail is rebased to `[0, N-k)`; a `FULL` version SHALL expose the complete chain. `TextureAtlas` SHALL retain its existing allocator/packing semantics and SHALL NOT become a streaming page manager.

#### Scenario: Fallback image exposes a rebased tail

- **WHEN** a texture is resident at `FALLBACK` with source tail `k..N`
- **THEN** the layout reports the smaller extent and rebased `0..N-k` chain, and sampling uses the same normalized UVs without remapped texture coordinates

#### Scenario: Whole-chain descriptor remains valid

- **WHEN** a caller initializes a texture with the full mip chain
- **THEN** the existing descriptor and accessors report the full mip count and the whole-chain view remains available

#### Scenario: GPU_ONLY is preserved

- **WHEN** any residency version is created
- **THEN** its memory type is `GPU_ONLY` and no dynamic/transient tier is introduced

#### Scenario: Atlas is not repurposed

- **WHEN** streaming page storage is needed
- **THEN** it does not silently reuse `TextureAtlas`/`TextureLinearAllocator` as a virtual-texture page manager

### Requirement: Block-compressed texture sizes use RHI format metadata

Texture byte-size, row-pitch and slice-pitch calculations SHALL be derived from the RHI format metadata (`GetImageFormatInfo`, `GetImageRowPitch`, `GetImageSlicePitch`), including block-compressed formats. The resource layer SHALL NOT maintain a second format-to-size table or assume one texel per byte-width unit. Upload requests for compressed textures SHALL describe block-aligned extents and offsets.

#### Scenario: BC7 size accounting

- **WHEN** a BC7 texture of extent `W x H` with `M` mips is measured
- **THEN** every mip uses 4x4 block-aligned row/slice pitch and the total matches the RHI metadata

#### Scenario: ASTC size accounting

- **WHEN** an ASTC 4x4/6x6/8x8 texture is measured
- **THEN** sizes use the corresponding block dimensions and align edges as the RHI helpers specify

#### Scenario: Region upload stays block aligned

- **WHEN** a sub-region of a compressed texture is uploaded
- **THEN** offsets and extents are block aligned or the upload is rejected explicitly
