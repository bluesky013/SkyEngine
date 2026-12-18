## Why

Weather now drives sky/cloud/fog presentation, but Particle has no consumer-owned input boundary for committed rain/snow and wind. Add that boundary and a scene-emitter bridge before camera-local precipitation can be implemented safely.

## What Changes

- Add renderer-independent Particle batch inputs for rate, exposure, world-space advection, pause and opaque source stamps.
- Evaluate selected Weather precipitation through pure Core-only functions and supply it from engine/weather/adaptor/particle.
- Add opt-in Particle external inputs and a reflected Weather precipitation component on the same actor. Retain Particle effect assets, solvers, budgets and rendering.
- Verify coherent snapshots, source loss/recovery, discontinuities, component lifecycle and actual module restarts.

## Capabilities

### New Capabilities

None; weather and particle domains already belong to active changes.

### Modified Capabilities

- `weather`: Pure precipitation mapping and a consumer-interface-only Particle bridge.
- `particle`: Validated batch inputs and independent solver advection without Weather or renderer dependencies.

## Impact

Depends on active add-weather-system, add-weather-environment-binding and add-particle-system. Adds Weather.Particle.Static/Weather.Particle under the already planned engine/weather/adaptor/particle boundary when both subsystem integrations are enabled. No Aurora target changes, plugin, directory move or Particle implementation dependency from Weather. Camera-local multi-view emitters, celestial lighting and E2 volumes remain separate prerequisites/work.
