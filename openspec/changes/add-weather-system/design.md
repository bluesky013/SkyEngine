## Context

The accepted ownership is `engine/weather/{core,assets,adaptor,render,builder,editor}`. This first implementation delivers W1 from [the system design](../../../docs/features/weather-system-design.md). Before W1, Framework ticked actors before unordered subsystems; W1 adds the preceding PreTick publication phase. Reflection definitions persist across module sessions; World::Reset changes runtime identity while retaining subsystems.

## Goals / Non-Goals

**Goals:** CPU-only global weather, explicit command admission/completion, bounded fixed stepping, continuous preset interruption, pinned snapshots, reflected configuration, versioned checkpoint/preset persistence, typed per-World lookup and lifecycle tests.

**Non-Goals for W1:** Spatial volumes/gust simulation, asynchronous asset products/builders, bespoke editor UI, precipitation bindings or GPU rendering. Presets/configuration are inline reflected values with validated codecs; later asset UUID/product loading requires the existing asset pipeline and readiness contracts. E1/W2 rendering needs sampled-depth and medium-resource contracts; volumetric stages additionally need persistent image/history and array/3D capabilities. These remain in the existing design, not delivered claims.

## Decisions

- `Weather.Interface` is the static contract library owning value/query/control contracts and their pure helpers, and links only Core. `Weather` owns session implementation and links the contract library. `Weather.Assets.Static` owns codecs and shared data reflection and links contracts plus Framework; `Weather.Metadata` is its sole definition owner. `Weather.Adaptor.Static` links contracts/Framework publicly and Weather privately. `Weather.World` consumes it and depends on Weather.Metadata at module load time. SKY_BUILD_WEATHER gates integration, not CPU algorithms.
- W1 samples a global homogeneous state at any finite local-world position. The snapshot explicitly reports global coverage; local volumes/large-world field evaluation are later capabilities. Rain and snow are independent water-equivalent fluxes, wind is a velocity vector, temperature is kelvin and extinction is inverse meters.
- Main-thread mutations enqueue bounded commands. Pending plus undrained completion records reserve capacity, preventing completion loss. Pause/resume/seek/transition controls drain at the next publication even while paused. Stop cancels pending commands. Invalid inputs and stale/stopped sessions return errors without changing valid output.
- The host accumulates elapsed time, advances at most the configured fixed-step count, retains time debt and publishes once. Stopping World simulation suspends both elapsed time and debt consumption while controls remain available. Smoothstep transitions start from the current evaluated state, including interrupted transitions. Seek increments clock revision, evaluates the current transition at the requested time and clears debt; no historical events are generated in W1.
- Snapshot acquisition is thread-safe and owning; all mutation/diagnostics/checkpoint operations are host-thread-only. Previously acquired snapshots stay immutable after updates and stop.
- Checkpoints contain configuration, transition endpoints/start/duration, simulation time/tick, debt, pause state and counters, but not World identity or pointers. Export/import requires command queues/completions drained. Restore validates before replacing state, preserves the destination identity and increments its publication/clock revision.
- `IWorldSubSystem::PreTick` defaults to empty and runs after streaming, before actors. Weather advances only there. Other PreTick callbacks must not depend on unordered same-phase side effects.
- A Singleton-backed typed World registry serves IWeatherWorldProvider through the existing Interface service. Entries retain typed sessions and validate World runtime identity. A default-empty OnWorldReset hook immediately expires old bindings after actors have detached; the following PreTick replaces the session before actor ticking. Detach/shutdown stops sessions and revokes discovery; retained handles become explicitly stopped.
- Configuration uses the existing reflected World config panel. No new editor target is needed until a weather-specific preview/asset workflow exists. Module Init/Shutdown only registers/revokes services; reflection runs in definition creation.

## Risks / Trade-offs

- World reset retains subsystems -> immediately revoke old sessions through OnWorldReset, compare runtime identity on provider lookup and every PreTick, and cover retained-handle use before the next tick.
- Unbounded time or command growth -> configurable limits, visible debt and capacity errors; no silent truncation.
- Floating point repeatability -> fixed input/step order and tolerance tests; no cross-platform bitwise claim.
- Native archive primitives have platform representation -> W1 codecs carry version/magic and explicitly target same-format engine products/checkpoints; cross-endian products require a future canonical format contract.
- Static libraries are linked into multiple DLLs -> process sharing uses existing Singleton/Interface, and module tests exercise real dynamic entry points.

## Migration Plan

Add the new subsystem, module manifests and default-empty World hook. Worlds without Weather retain their existing tick behavior. No existing sources move and no existing configuration is rewritten. Commit/archive remain user-controlled.

## Post-W1 decoupling audit

The [module boundary audit](../../../docs/features/weather-system-design.md#module-ownership-and-dependencies) led to a narrow
refinement within this uncommitted change. WeatherTypes.cpp now has one owner, Weather.Interface; the session
implementation remains in Weather. WeatherSnapshot.h contains only read-only values, sampling and errors.
The concrete WeatherSession header moved within the new core subtree to host/include and is installed under
include/weather-host, so contract consumers do not inherit it. World integration forward-declares its owned
session and keeps the simulation dependency private; assets and metadata do not link the simulation library.

No algorithms, serialized field layout or World/module lifecycle behavior change. Interface-only clients
exercise sampling/validation, contract/assets/World tests guard include visibility, and the DLL client links
only Framework and Weather.Interface. ON/OFF build verification uses the existing cache and restores ON.
Future renderer execution must receive frozen values without session/World access. Render policy/resources
stay out of CPU state/checkpoints; independent simulation/render lifetime tests remain deferred until that
rendering consumer exists. No existing subsystem directories are relocated.
