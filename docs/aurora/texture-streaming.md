# Texture Streaming (Whole-Texture)

## Status

Implemented and wired into the production scene bridge:

- RHI device-memory query (Vulkan/DX12/Metal).
- Whole-texture residency streaming with fallback-first delivery (`FALLBACK` small image, then `FULL` when needed) and in-place downgrade under budget pressure.
- Mesh v7 local texel-density inputs.
- Block-compressed material textures (BC7/ASTC/BC1-7) through scene conversion, block-pitch uploads and the same streaming path.
- Async reads on a dedicated streaming pool, resident cap, LRU eviction and release through `FramePacket::releasedResources`.
- Image product v3 `fallbackMip`/`fallbackBytes` produced by the cook; runtime can still derive them for legacy/zero metadata.
- Policy, backend and bridge integration tests.

Not included yet:

- Stats overlay/CVars (the policy/backend counters exist).
- Virtual texturing / sparse pages (separate change).

## Flow

1. `SceneAssetSource` keeps streamable material images (2D, single-layer, sampled color format including BC7/ASTC, >= 256 KiB) out of the immediately fully-loaded payload list. The material keeps the image key.
2. `RenderSceneBridge` builds streaming candidates from ready mesh instances and their material image keys, using mesh v7 `uvArea`/`localSurfaceArea` plus the camera projection and object scale.
3. `TextureStreamingPolicy` computes the required mip from projected texel density, applies hysteresis/priority, enforces read/create/resident budgets and chooses LRU victims.
4. On first visibility a texture with a fallback requests `FALLBACK` first; `WholeTextureResidencyBackend` reads the coarse tail `[fallbackMip, N)`, rebases it to mip 0 of a smaller image, and publishes it. The policy then requests `FULL` when still needed and keeps the fallback bound during the upgrade.
5. The renderer uploads the payload through the existing `ResourceUploader`; block-compressed rows use `GetImageRowPitch`/`GetImageSlicePitch`, and evicted textures are released through `ResourceCatalog` after pins retire. `ResourceCatalog::Select` prefers FULL, falls back to FALLBACK, and material images resolve by base identity.

## Stats and CVars

`TextureStreamingStats` records resident fallback/full bytes and counts, fallback hits, upgrades, downgrades,
full deferrals, pending reads/uploads and evictions. The editor status bar renders a compact `tex <used>/<cap> MiB
fb:<n> full:<n> evict:<n> defer:<n>` line from `RenderSceneBridge::GetTextureStreamingStats()`.

Runtime CVars (registered by the core renderer):

| CVar | Default | Notes |
|---|---|---|
| `r.TextureStreaming` | true | Restart required; false restores immediate full loads |
| `r.TextureStreaming.ResidentCapMiB` | 0 | 0 derives the cap from device memory |
| `r.TextureStreaming.ReadMiB` | 8 | Per-frame read budget |
| `r.TextureStreaming.DowngradeFrames` | 30 | Hysteresis before downgrade |
| `r.TextureStreaming.UnloadFrames` | 60 | Hysteresis before unload |

## Configuration

`TextureStreamingConfig` (defaults):

| Field | Default |
|---|---|
| `residentCapOverrideBytes` | 0 (auto) |
| `fallbackResidentCapBytes` | 512 MiB |
| `minResidentCapBytes` | 128 MiB |
| `maxResidentCapBytes` | 0 (75% of budget) |
| `residentFractionDiscrete` | 0.5 |
| `residentFractionUma` | 0.25 |
| `readBytesPerFrame` | 8 MiB |
| `maxConcurrentReads` | 16 |
| `createsPerFrame` | 8 |
| `downgradeFrames` / `unloadFrames` | 30 / 60 |
| `targetTexelsPerPixel` | 1 |

The cap is derived from an explicit override, otherwise `min(clamp(available * fraction, min, max), available)` from `DeviceMemoryInfo`, otherwise the platform fallback. It is a hard ceiling.

## Key Types

- `ResidencyLevel { UNLOADED, FALLBACK, FULL }` and `RenderResourceKey::residency`.
- `TextureStreamingCandidate`, `TextureStreamingInstance`, `TextureStreamingFrame`.
- `ITextureResidencyBackend`, `ResidencyRequest`, `ResidencyGranularity { WHOLE_TEXTURE, PAGE }`.
- `TextureStreamingPolicy`, `TextureStreamingManager`.
- `SceneStreamingTextureInfo` and `ISceneResourceSource::DescribeTexture`.

## Measured Baseline (Debug, 2026-10-27)

- Vulkan and DX12 `Device::QueryMemoryInfo` return valid budget/usage on the test machine; Metal was not built on Windows.
- Policy tests exercise a 2 MiB pressure cap with 1.9 MiB full + 0.05 MiB fallback and verify in-place downgrade.
- Status-bar values expose live resident bytes/cap, fallback/full counts, evictions and deferrals; no long-run production capture has been recorded yet.

## Limitations

- The backend requests `FALLBACK` first when available, then `FULL`; `PAGE` is reserved for virtual texturing.
- Mesh v7 and image v3 reject older products with recook diagnostics; the cook selects the fallback tail (1/16 byte fraction, 64-texel minimum extent).
- `StreamingUpdate` uses the last camera captured by `RenderSceneBridge::Camera` (one-frame latency on the first frame).
- Device memory is queried once at renderer creation and copied through `RendererInfo::memory`; periodic refresh is not wired yet.
- Non-UV, cube/array/3D, terrain and skeletal textures fall back to bounds/analytic density or are loaded fully immediately.
- Device sample support is checked before image upload; unsupported formats fail with an explicit error.
- Draw-level fallback binding is covered by `IndexedRaster.PreparedSceneViews...`, which resolves the selected FALLBACK pin and remaps the material image key.
