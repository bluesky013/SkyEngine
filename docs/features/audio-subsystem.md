# Audio subsystem boundaries

Audio separates backend-neutral behavior, persistent assets, World integration and the concrete device. The device remains optional; metadata and offline asset handling do not require a playback session.

| Target | Location | Responsibility | Dependencies |
| --- | --- | --- | --- |
| `Audio` | `engine/audio/core` | Engine/bus logic, playback contracts and shared backend registry | Core |
| `Audio.Assets.Static` | `engine/audio/assets` | Clip codecs, import classification, persisted component data and reflection helpers | Audio, Framework |
| `Audio.Metadata` | `engine/audio/assets/module` | Sole persistent metadata and AudioClip handler owner | Audio.Assets.Static |
| `Audio.World.Static` | `engine/audio/adaptor` | AudioSystem, runtime components and asset-to-playback conversion | Audio.Assets.Static, Framework |
| `Audio.World` | `engine/audio/adaptor/module` | Runtime component reflection and World factory/session | Audio.World.Static; active Audio.Metadata |
| `AudioBackend.Static`, `AudioModule` | `plugins/audio` | miniaudio device implementation and backend registration | Audio; private miniaudio; Framework for module entry |
| `AudioBuilder.Static`, `SkyAudio.Builder` | `plugins/audio/builder` | Decode metadata and publish offline products | Audio.Assets.Static, Framework, private decoder; active Audio.Metadata |

`SKY_BUILD_AUDIO` selects the concrete plugin. The builder additionally requires `SKY_DEVELOP`. Core, assets, metadata and World targets remain available with the plugin disabled. The decoder omits device I/O and playback-engine implementations and uses private functions and isolated internal state so static device and cook modules can coexist.

## Host configuration

Runtime hosts select `Audio.Metadata` and `Audio.World`. `Audio.World` depends on metadata and has an optional dependency on the build-gated `AudioModule`, giving it shutdown precedence over the device. AssetTool selects `Audio.Metadata` and, when enabled, `SkyAudio.Builder`; it does not select World or the device.

Audio selection is explicit in manifests and templates. Programmatic fallback module lists do not inject Audio into a custom configuration; this avoids starting World integration before a separately configured device module. Custom hosts must provide the same dependency ordering themselves.

Persistent reflection belongs to module definition creation, once per process. Runtime sessions register and withdraw their services; stopping a session does not erase or re-register type definitions. The Environment-backed AudioRegistry is shared across DLLs.

## Lifecycle

The Audio World host tracks the systems it creates. Shutdown withdraws the subsystem factory and drains those systems before device shutdown: component and one-shot playback sources are released, cached engine pointers are cleared and retained systems stay stopped. Restarting the module creates a new session; it does not reconnect old retained Worlds automatically. A new World with an enabled Audio subsystem is required for that session.

AudioEngine owns the device, buses and listener; the asset system owns its resource cache. AudioClip owns device-independent source data and can remain in that cache after device shutdown. Device-bound sound objects belong to AudioSource and must be released first by their World/component or explicit caller. The miniaudio Clip uses a temporary decoder and does not retain a device pointer.

Manually constructed `AudioSystem` instances are outside the module host's tracking. Their owner must destroy or detach them, and release sources created directly through the engine, before destroying or unregistering the audio device. Raw source pointers returned by `AudioSystem::Play` are borrowed and become invalid when the system is drained. This ownership rule also applies to custom backends; loaded DLL code is not a device lifetime guarantee.

## Migration

- Include `<audio/AudioClipResource.h>` and link `Audio.World.Static` when calling `CreateAudioClipFromAsset`. `<audio/AudioClipAsset.h>` now describes persistent assets only.
- Custom manifests previously loading only `AudioModule` must add `Audio.Metadata` and `Audio.World` with the dependencies above. Repository manifests and the game template provide examples.
- Existing World descriptions containing audio components must explicitly select an enabled `Audio` subsystem in `WorldDesc::subSystems`. Runtime components now require this World integration; a file's unchanged binary/JSON format does not imply that the old partial attachment behavior is preserved.
- With no device backend, a correctly configured Audio World remains valid and silent. Offline cook can load the metadata and decoder modules without creating a backend or device.

Implementation and acceptance status are tracked in [refactor-audio-subsystem-boundaries](../../openspec/changes/refactor-audio-subsystem-boundaries/tasks.md). This ownership change does not claim new codecs, streaming behavior or cross-platform device validation.
