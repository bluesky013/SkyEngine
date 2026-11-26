## Why

Audio currently links Framework into its generic runtime library and places asset and component reflection in the miniaudio device module. Offline audio cook therefore lacks an explicit metadata owner, while device, asset and World lifetimes are difficult to review independently.

## What Changes

- Separate the existing engine Audio implementation into core, assets and World adaptor targets, preserving public `audio/...` include paths and persisted asset identities.
- Introduce `Audio.Metadata` as the sole owner of asset and persisted component metadata, independent of any device or World session.
- Introduce `Audio.World` for runtime component reflection, World registration and asset-to-playback adaptation; keep generic algorithms dependent only on Core.
- Keep `AudioModule` and miniaudio device implementation in `plugins/audio`, with backend registration and shutdown responsibilities only.
- Make `SkyAudio.Builder` explicitly consume `Audio.Metadata` and decoder-only implementation, without loading the device or World module.
- Update module manifests, target dependencies and focused regression coverage. Preserve silent operation when the backend is disabled or unavailable.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `audio`: Separate core, asset metadata, World integration and device ownership; specify offline cook dependencies and service teardown boundaries.

## Impact

Affected code is `engine/audio`, `plugins/audio`, host module configuration and focused build/cook tests. `Audio`, `AudioModule`, `AudioBackend.Static`, `AudioBuilder.Static` and `SkyAudio.Builder` remain recognizable targets; new asset and World targets make dependencies explicit. Existing custom manifests must include the new metadata and World dependencies when they use those capabilities. Audio asset type IDs, serialized field order and playback behavior remain compatible. No renderer, Sample, automatic exposure, commit or archive work is included.
