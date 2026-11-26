## MODIFIED Requirements

### Requirement: Audio interface module and registry

`engine/audio/core` SHALL provide a STATIC `Audio` target exposing backend-neutral contracts, generic engine/bus behavior and an Environment-backed `AudioRegistry` singleton with a nested abstract `Impl` factory. `Audio` SHALL depend only on Core. No Framework, asset implementation, World adaptor, builder or backend type SHALL appear in its public contracts or dependencies.

#### Scenario: Audio module builds independently of any backend

- **WHEN** the `Audio` target is built without any audio backend plugin
- **THEN** it SHALL compile and link successfully with only Core as its dependency

#### Scenario: Backend registers its factory

- **WHEN** an audio backend module starts and calls `AudioRegistry::Register` with its `Impl`
- **THEN** subsequent `AudioRegistry` `Create*` calls SHALL be served by that backend

#### Scenario: No backend types leak into the public API

- **WHEN** a consumer includes only public Audio core headers
- **THEN** compilation SHALL NOT require Framework or any backend library header

### Requirement: Audio backend plugin and module switch

The audio backend SHALL remain `AudioModule` under `plugins/audio`, gated by `SKY_BUILD_AUDIO`, with production implementation owned by `AudioBackend.Static`. It SHALL use the engine module packaging helpers and tagged registration. Its definition SHALL NOT register shared asset or component metadata. Its runtime session SHALL register the backend factory and own device startup/shutdown.

#### Scenario: Plugin toggles with the build switch

- **WHEN** `SKY_BUILD_AUDIO` is ON on a supported platform
- **THEN** `AudioModule` SHALL be built using the selected dynamic or static module packaging mode

#### Scenario: Plugin disabled

- **WHEN** `SKY_BUILD_AUDIO` is OFF
- **THEN** `plugins/audio` SHALL NOT be added to the build and engine Audio assets, metadata and World integration SHALL retain null-backend behavior

#### Scenario: Module registers its backend

- **WHEN** the `AudioModule` runtime session initializes
- **THEN** it SHALL register its factory with `AudioRegistry` and initialize the device without reflecting shared data

#### Scenario: Module unregisters on shutdown

- **WHEN** `AudioModule` shuts down after its playback owners have drained their sources
- **THEN** it SHALL unregister its factory and release device resources, while externally retained device-independent AudioClip data remains valid

### Requirement: miniaudio is confined to the backend plugin

The miniaudio header and implementation SHALL remain private to `plugins/audio`: the device implementation in `AudioBackend.Static` and the isolated offline decoder in `AudioBuilder.Static`. No public engine Audio header or other engine implementation SHALL include it. Neither target SHALL export miniaudio include paths to its engine consumers.

#### Scenario: Single translation unit compiles miniaudio

- **WHEN** the backend plugin is built
- **THEN** exactly one translation unit owned by `AudioBackend.Static` SHALL compile the device-capable miniaudio implementation

#### Scenario: Offline decoder has a separate private owner

- **WHEN** the development audio builder is built
- **THEN** exactly one translation unit owned by `AudioBuilder.Static` SHALL compile its decoder-only implementation with device I/O and playback-engine APIs disabled
- **AND** its miniaudio symbols SHALL have internal linkage, avoiding collisions with the device implementation in a static host

#### Scenario: Dependents do not need miniaudio

- **WHEN** an engine module links Audio core, assets or World integration
- **THEN** it SHALL NOT require the miniaudio include directory to compile

### Requirement: Null-backend contract

With no audio backend registered, `AudioRegistry` SHALL remain usable without crashing. `CreateEngine` SHALL return false, `GetEngine`, `CreateSource` and `CreateClip` SHALL return null, and configured Audio World integration SHALL remain valid and silent.

#### Scenario: Registry without a backend

- **WHEN** `AudioRegistry::CreateEngine()` is called with no backend registered
- **THEN** it SHALL return false without creating an engine or opening a device

#### Scenario: Audio-disabled build stays functional

- **WHEN** the engine runs without an audio device module, whether or not Audio metadata and World modules are selected
- **THEN** the application SHALL run normally and produce no audio output

#### Scenario: Backend unregisters on shutdown

- **WHEN** the audio backend module shuts down and calls `UnRegister`
- **THEN** subsequent creation calls SHALL fall back to the null-backend behavior

### Requirement: Audio engine owns device lifecycle

`AudioEngine` SHALL initialize and shut down the device, own its master/named buses and listener, and report initialization failure explicitly. AudioClip data SHALL be device independent and may be retained by the asset resource cache. Playback sources SHALL be owned and drained by their World/component or explicit caller before device shutdown; the engine SHALL NOT imply ownership of those externally created sources or the asset cache.

#### Scenario: Successful initialization

- **WHEN** `AudioEngine::Init` is called on a system with a working audio device
- **THEN** it SHALL return success and be ready to play clips

#### Scenario: Device failure degrades gracefully

- **WHEN** the audio device cannot be opened
- **THEN** `AudioEngine::Init` SHALL return failure and the application SHALL continue with silent audio behavior

#### Scenario: Shutdown releases the device

- **WHEN** playback owners have released their sources and `AudioEngine::Shutdown` is called
- **THEN** buses and listener SHALL be released before device resources, and no device-bound source SHALL remain active

#### Scenario: Cached clip outlives device shutdown

- **WHEN** an AudioClip remains referenced by an asset cache after the device session ends
- **THEN** the clip SHALL retain only device-independent data and its destruction SHALL NOT access the retired device

### Requirement: Runtime module configuration

Game, editor and shipped template module configurations SHALL explicitly select `Audio.Metadata` and `Audio.World`. `Audio.World` SHALL depend on metadata and order itself after an optional, build-gated `AudioModule`. Offline cook configuration SHALL select metadata and the build-gated `SkyAudio.Builder` without selecting the World or device modules.

#### Scenario: Game runtime loads audio

- **WHEN** the game starts with the backend enabled
- **THEN** metadata and device services SHALL be ready before the Audio World session creates playback resources

#### Scenario: Editor runtime honors the switch

- **WHEN** the editor starts with the audio plugin disabled
- **THEN** the Audio World and metadata modules SHALL remain usable without attempting to load `AudioModule`

#### Scenario: Offline audio cook is device independent

- **WHEN** AssetTool selects audio cook
- **THEN** `SkyAudio.Builder` SHALL depend on `Audio.Metadata` and SHALL NOT require `Audio.World` or `AudioModule`

### Requirement: World subsystem and components

`AudioSystem` SHALL implement `IWorldSubSystem` with `NAME = "Audio"`, attach through the World subsystem registry and tick to update sources and listener transforms. `Audio.World` SHALL own runtime component reflection and World registration. Persistent source/listener component data SHALL be owned by Audio assets and reflected by `Audio.Metadata`.

#### Scenario: Subsystem attaches to the world

- **WHEN** a World selects the registered Audio subsystem and ticks
- **THEN** the subsystem SHALL be ticked as part of the World update order

#### Scenario: Audio components require an enabled subsystem

- **WHEN** a World containing audio runtime components is built without selecting an enabled Audio subsystem
- **THEN** component attachment SHALL fail explicitly rather than bypassing World ownership through a global device lookup

#### Scenario: Source component follows its actor

- **WHEN** an actor carrying an `AudioSourceComponent` moves
- **THEN** the associated source position SHALL be updated from the actor transform during the audio tick

#### Scenario: Components are reflected

- **WHEN** the Audio World module definition is created after metadata
- **THEN** `AudioSourceComponent` and `AudioListenerComponent` SHALL be available to the serialization/component system without registering persistent data a second time

#### Scenario: World teardown releases playback

- **WHEN** the Audio World session stops while a World or component remains externally referenced
- **THEN** its playback sources SHALL stop and release device-bound references safely, and subsequent operations SHALL remain silent rather than dereference a destroyed engine

## ADDED Requirements

### Requirement: Audio assets and metadata have independent ownership

`Audio.Assets.Static` SHALL own clip serialization, persisted component data and their reflection helpers, depending on Audio and Framework only. `Audio.Metadata` SHALL be the sole module definition owner for these types and the AudioClip asset handler. Runtime asset-to-playback conversion SHALL belong to `Audio.World.Static`, not asset serialization; its callers SHALL include `audio/AudioClipResource.h`. Existing core and persistent-data public include paths, asset type identity and binary field order SHALL remain compatible.

#### Scenario: Metadata starts without a backend

- **WHEN** a fresh process loads only `Audio.Metadata`
- **THEN** audio asset creation and serialization SHALL be available while `AudioRegistry` has no backend and no engine

#### Scenario: Metadata session restarts

- **WHEN** a metadata session stops and another session starts in the same process
- **THEN** persisted types SHALL retain one definition and the asset handler SHALL remain usable without duplicate reflection

#### Scenario: Audio World assets cook with metadata alone

- **WHEN** an offline World source includes audio source/listener data, an Audio subsystem entry and a Clip asset root
- **THEN** metadata-only cook SHALL validate and serialize those records and reload the resulting binary without registering runtime component or subsystem factories or opening a device

### Requirement: Offline audio decoder is isolated from playback

`AudioBuilder.Static` SHALL depend on Audio assets, Framework cook APIs and its private decoder implementation, without linking Audio World or device backend implementations. Its miniaudio translation unit SHALL omit device I/O and playback-engine implementations and isolate decoder symbols so backend and builder can coexist in static packaging. `SkyAudio.Builder` SHALL explicitly require an initialized `Audio.Metadata` session. Each production source SHALL have one compilation owner.

#### Scenario: WAV is cooked without a device

- **WHEN** the metadata and builder modules cook a valid WAV file without a device module
- **THEN** a readable AudioClip product SHALL be published with the original encoded data and decoded sample rate, channel count and duration
- **AND** no Audio backend or engine SHALL be created

#### Scenario: Offline module dependency is missing

- **WHEN** the builder module is initialized without an active metadata session
- **THEN** initialization SHALL fail explicitly before attempting asset publication or device access

#### Scenario: Build layers remain independent

- **WHEN** shipping, tool, backend-disabled and static module configurations are generated
- **THEN** core, assets and World SHALL retain their allowed dependencies and production sources SHALL NOT be compiled again in tests or module entry targets

#### Scenario: Static decoder and device coexist

- **WHEN** a static host links the Audio builder and device modules together
- **THEN** their miniaudio implementations SHALL NOT create duplicate external symbols and the decoder SHALL remain usable without opening a device
