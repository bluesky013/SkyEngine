## Context

The existing `Audio` static library combines engine/bus logic, serialization, reflection, World components and runtime asset conversion. `AudioModule` owns both miniaudio device startup and asset/component reflection, while `SkyAudio.Builder` has no declared metadata dependency. The split is explicitly authorized as one focused structural change; previous Content/Animation work remains a separate change.

## Goals / Non-Goals

**Goals:** Make each production source have one owner, keep the generic runtime dependent only on Core, support metadata and offline cook without a device, and make World/device teardown explicit. Preserve asset identities, binary field order, public include paths and existing playback semantics.

**Non-Goals:** New codecs, streaming policy, bus/mixer redesign, an audio editor, rendering changes, Sample changes, automatic exposure, commits or archival.

## Decisions

### Target ownership

| Directory | Target | Responsibility and allowed dependencies |
| --- | --- | --- |
| `engine/audio/core` | `Audio` | Backend-neutral contracts, engine/bus behavior and Environment-backed registry; Core only |
| `engine/audio/assets` | `Audio.Assets.Static` | Clip schema/serialization, persisted component data and metadata helpers; Audio and Framework |
| `engine/audio/assets/module` | `Audio.Metadata` | Unique asset/data reflection and asset handler owner; Audio.Assets.Static |
| `engine/audio/adaptor` | `Audio.World.Static` | Components, AudioSystem and asset-to-playback conversion; Audio.Assets.Static and Framework |
| `engine/audio/adaptor/module` | `Audio.World` | Component metadata and World service registration; Audio.World.Static |
| `plugins/audio` | `AudioBackend.Static`, `AudioModule` | miniaudio implementation and backend/device session; Audio and private miniaudio |
| `plugins/audio/builder` | `AudioBuilder.Static`, `SkyAudio.Builder` | Offline decoder and asset publication; Audio.Assets.Static, Framework and private miniaudio |

The existing `Audio` target remains useful without another interface/core split. Generic engine functionality stays in the engine; the concrete device and decoder remain in the existing plugin. Tests link implementation targets instead of recompiling production source.

### Metadata and cook

`Audio.Metadata` performs persistent reflection and handler registration in the module definition phase. `Audio.World` owns runtime component types only and consumes persisted data metadata through a declared dependency. `AudioModule` does not reflect shared data. No once guards or duplicate owners are introduced.

`SkyAudio.Builder` explicitly depends on an initialized `Audio.Metadata` session. Its decoder translation unit disables device I/O, engine, resource-manager and node-graph implementations and gives miniaudio symbols internal linkage. A private metadata decode function is the only call surface; this avoids duplicate device/decoder symbols when both are statically packaged. Cook never loads `AudioModule` or `Audio.World`. A real WAV cook test must load only metadata/builder modules, publish a product, read it back and verify the registry has no backend or engine.

### Build and host selection

Audio core, assets, metadata and World targets are backend-independent and always configured. `SKY_BUILD_AUDIO` keeps its plugin meaning: it controls the miniaudio backend and, during develop/tool builds, its decoder builder. Runtime manifests select `Audio.World` with `Audio.Metadata` and an optional `AudioModule` dependency. Offline AssetTool selects metadata and the gated builder only. Static module packaging uses the existing module helpers/tagged registration.

### Runtime ownership and shutdown

World integration owns the references it creates and releases playback sources before the device can be destroyed. Runtime host dependencies order World teardown before the optional backend. Retained World/component/resource objects must not dereference a destroyed device after a session stops. The implementation uses the existing registry/device lifecycle contract and introduces only the ownership seam required to enforce this boundary; DLL code residency is not used as a resource lifetime guarantee.

AudioClip owns device-independent source data; an asset may retain that cache beyond a device session. Device-bound sound objects belong to AudioSource and must be released first. Manually constructed AudioSystem instances and directly created sources retain explicit caller responsibility to finish before device shutdown.

The existing AudioSystem is registered by its own World module. Worlds with an enabled Audio subsystem remain valid and silent when the device backend is disabled. This does not add new mixing, listener selection or spatialization algorithms.

### Compatibility

Existing `audio/...` public paths, AudioClip asset identity and serialized field order stay stable. Asset serialization no longer contains backend creation. Runtime resource creation belongs to the adaptor; callers include `audio/AudioClipResource.h` and link the World implementation. Existing custom runtime manifests that previously loaded only `AudioModule` must add `Audio.Metadata` and `Audio.World`; repository manifests and templates are updated together. World descriptions with audio components must explicitly enable the Audio subsystem; the prior partial attachment behavior without that subsystem is not preserved. Manual AudioSystem owners must detach/destroy the system and their playback sources before unregistering the device. See `docs/features/audio-subsystem.md` for migration and retained-session constraints.

## Risks / Trade-offs

- Retained playback resources can outlive module sessions: cover teardown and retained references with fake/null backend tests, preserving resource cleanup before device destruction.
- Relocation can accidentally compile a source twice: configure with source ownership checks and build actual modules in addition to tests.
- Metadata errors can be masked by a previously loaded backend: run cook acceptance in a fresh test executable with only the metadata/builder module roots.
- Optional backend dependencies can diverge across hosts: validate game, editor, AssetTool and template manifests and exercise backend-enabled/disabled target matrices.
- Existing external CMake consumers may rely on the old monolithic target: document explicit assets/World targets instead of recreating reverse dependencies for compatibility.

## Migration Plan

1. Separate core, assets and adaptor source ownership, then update public includes and link consumers.
2. Move shared metadata out of the backend and declare runtime/offline module dependencies.
3. Cover codec/cook, metadata-only startup, World teardown, device/null behavior and module restart with focused tests.
4. Configure and build the existing Windows tree in the required matrix, run the consolidated regression, and record results before review. Do not commit or archive.

## Open Questions

No user decision is pending. Platform audio behavior beyond the available Windows/null backend acceptance remains outside this structural change's validation claim.
