## Context

W1 publishes before ordinary subsystem ticks. Particle currently reconciles authored components, loads its own products and simulates through ParticleSolver; its view provider exposes only one position per World. W2a already maps committed Weather values for environment rendering.

## Goals / Non-Goals

Deliver Weather-driven existing scene emitters through consumer-owned batch inputs. Preserve independent Core-only libraries and optional engine integration. Camera-local emitters, automatic rain volumes, sun/moon, physical shelter queries, streak/soft-particle rendering and GPU simulation are excluded; multi-view precipitation requires a separate Particle view-identity/lifecycle change first.

## Decisions

- Particle owns IParticleInputProvider and value contracts in its Core-only target. A provider evaluates an ordered batch once per World tick. External inputs default off on ParticleComponent. Opted-in instances require complete valid results; source absence/error withdraws that World's presentation and skips advancement, exposing GetLastError. Static emitters do not query the provider.
- Inputs contain rate multiplier, exposure in [0,1], world-space advection velocity, pause and an optional opaque source stamp. Particle converts advection to local simulation space when needed. Advection changes displacement without modifying authored/gravity velocity; it is a cosmetic wind model, not aerodynamic drag.
- Particle validates the entire batch and transformed velocities before applying controls. Changed source generation/clock or a newly bound source resets live storage; decreasing revisions fail. Paused inputs skip simulation. Zero exposure/rate stops new emission but lets existing particles age out. External emitters initialize with zero-rate warmup, avoiding uncontrolled precipitation before their first input.
- The transaction covers dynamic controls and per-frame solver stepping. Existing authoring/product reconciliation still runs first and may create or replace effect instances independently of input success.
- Weather.Interface owns pure PrecipitationSettings/evaluation, without Particle types. An authored reference precipitation rate maps Weather flux to an effect's existing spawn rate; rain/snow use separate actor bindings. Exposure and wind influence are explicit authored values; followPause is optional. Particle visual budgets never alter Weather.
- Weather.Particle.Static and Weather.Particle live in engine/weather/adaptor/particle. The bridge references Particle's public core interface only, never ParticleSystem/ParticleComponent. Its component registry is main-thread, World/actor-scoped and uses Singleton. Particle external-input activation remains explicit authoring on ParticleComponent. The provider acquires one live Weather snapshot for the entire batch, maps bindings transactionally and never retains sessions.
- Shared settings reflection belongs to Weather.Metadata; Weather.Particle owns component reflection and symmetric input-provider registration. Live components survive service restart; detach/reset removes registrations. No custom editor UI or new Aurora owner is introduced.

## Risks / Trade-offs

- One malformed or unavailable required binding skips the World's Particle update and removes its render snapshot; this explicit behavior avoids uncontrolled authored rainfall and partial updates. Unbound/static Worlds continue independently.
- Visual particle time follows host delta, except optional Weather pause. Seek/source generation changes reset cosmetic particles. Weather time scale is not an authoritative Particle simulation clock.
- Existing distance LOD still uses one World view. Scene emitters can render into multiple outputs, but are not camera-local precipitation.
- Module gating must require both Weather and Particle integration; tests/builds cover real modules and service restart without tying CPU libraries to those switches.
