# audio Specification

## Purpose

Define SkyEngine's engine-owned audio subsystem (`engine/audio/{core,assets,adaptor}`) and optional miniaudio backend/builder plugin (`plugins/audio`): Core-only playback, bus-graph, spatialization, and null-safe `AudioRegistry` contracts (`Audio`), device-independent clip/component assets with sole metadata ownership (`Audio.Assets.Static` / `Audio.Metadata`), World-scoped playback sessions that drain before device shutdown (`Audio.World.Static` / `Audio.World`), and isolated single-TU miniaudio device (`AudioModule`) and offline decoder (`SkyAudio.Builder`) targets gated by `SKY_BUILD_AUDIO`.

## Requirements

### Requirement: Core-Only Audio Contracts, Bus Graph & Thread-Safe Playback

`engine/audio/core` (`Audio`, STATIC, linking only `Core`) SHALL define backend-neutral `AudioEngine`, `AudioClip`, `AudioSource` (`Play`/`Pause`/`Stop`, `IsPlaying`, volume, pitch, loop, bus assignment, `[0, 1]` spatial blend where `0` is 2D and `1` is 3D, min/max distance attenuation curves, and optional doppler factor disabled by default), `AudioListener`, hierarchical `AudioBus` nodes rooted at the master bus (multiplicative gain down the chain; zero mutes the subtree), and cross-DLL `Singleton<AudioRegistry>` (`AudioRegistry::Impl`). No `Framework`, asset, World, or backend headers SHALL leak into `engine/audio/core`. Public main-thread controls SHALL be thread-safe against the audio callback, clip decoding/loading SHALL never run on the audio callback, and with no registered backend `AudioRegistry` SHALL degrade silently (`CreateEngine()` returns `false`; `GetEngine`, `CreateSource`, and `CreateClip` return null).

#### Scenario: Spatialized 3D sources, bus hierarchy, and null-backend degradation

- **WHEN** 3D sources route through named child buses under master with spatial blend, distance attenuation, and optional doppler, or when `AudioRegistry` is invoked without a registered backend
- **THEN** bus gain multiplies down the hierarchy (muting subtrees at zero), listener/source movement updates panning, attenuation, and pitch thread-safely without blocking the audio callback, and unregistered `AudioRegistry` calls return `false`/null silently without crashing

### Requirement: Independent Audio Assets, Load Modes & Sole Metadata Ownership

`engine/audio/assets` (`Audio.Assets.Static`, linking only `Audio` and `Framework`) SHALL own `AudioClipData` (duration, channel count, sample rate, `InMemory` vs on-demand `Streaming` load mode, default bus, and loop default), `AudioSourceData`, `AudioListenerData`, and asset resolution across development loose files and packaged bundles, while `Audio.Metadata` SHALL be the sole process-wide reflection and `AudioClip` asset handler owner (reusable across session restarts without duplicate reflection). `AudioClip` payloads SHALL remain device-independent so cached clips safely outlive device shutdown.

#### Scenario: Metadata-only asset cook and cached clips outlive device shutdown

- **WHEN** a fresh process loads only `Audio.Metadata` to cook or reload World audio records, or an `AudioClip` remains cached after `AudioEngine::Shutdown`
- **THEN** clip/component metadata serializes and reloads with identical type identity and field order without opening a device or repeating reflection, and destroying the cached `AudioClip` after device teardown never touches retired device state

### Requirement: World Audio Session & Pre-Shutdown Playback Teardown

`engine/audio/adaptor` (`Audio.World.Static` / `Audio.World`) SHALL own runtime asset-to-playback conversion (`audio/AudioClipResource.h`), `AudioSystem` (`IWorldSubSystem`, `NAME = "Audio"`), `AudioWorldHost`, and reflected `AudioSourceComponent`/`AudioListenerComponent` requiring an enabled `Audio` subsystem on the World. `AudioSystem` SHALL update listener and 3D source transforms each tick (treating 3D sources as non-spatialized when no listener is attached), and SHALL stop and release all device-bound playback sources before device shutdown or session teardown.

#### Scenario: World audio session drains playback before device shutdown

- **WHEN** actors with `AudioSourceComponent` and `AudioListenerComponent` tick in a World with `Audio` enabled and the `Audio.World` session later stops before `AudioEngine::Shutdown`
- **THEN** source and listener transforms track actor movement each tick, attachment fails explicitly on Worlds lacking the `Audio` subsystem, and session teardown drains all device-bound sources so subsequent operations remain silent without dangling engine references

### Requirement: Isolated miniaudio Device Backend & Offline Builder Plugin

`plugins/audio` (gated by `SKY_BUILD_AUDIO`, consuming header-only `3rdParty::miniaudio` via `cmake/thirdparty/Findminiaudio.cmake`) SHALL confine miniaudio privately to two single-TU owners without exporting miniaudio include paths: `AudioBackend.Static` / `AudioModule` (platform API selection across WASAPI/DirectSound, CoreAudio, ALSA/PulseAudio, and AAudio/OpenSL ES; WAV/MP3/FLAC/OGG Vorbis decoding; mixer sound groups; 3D spatialization; non-fatal device loss; symmetric `AudioRegistry` registration without reflecting shared metadata) and development `AudioBuilder.Static` / `SkyAudio.Builder` (decoder-only TU with device I/O disabled and internal linkage so static hosts avoid symbol collisions, explicitly requiring an active `Audio.Metadata` session without linking `Audio.World` or `AudioModule`, and rejecting unsupported source formats). Game and editor module manifests SHALL select `Audio.Metadata` and `Audio.World` ordered after optional `AudioModule`, while offline cook selects `Audio.Metadata` and `SkyAudio.Builder`.

#### Scenario: Offline format cook and static host coexistence without device dependency

- **WHEN** `SkyAudio.Builder` cooks valid WAV, MP3, FLAC, or OGG Vorbis inputs (or rejects an unsupported extension) with only `Audio.Metadata` active, or when a static host links both `AudioModule` and `SkyAudio.Builder`
- **THEN** supported inputs emit readable `AudioClip` products with decoded sample rate, channel count, and duration without creating a backend or device, unsupported formats fail explicitly, and static linkage produces no duplicate miniaudio external symbols
