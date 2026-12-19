> **Current status — 2026-12-19: ready.** 前置依赖已全部交付：`AnimationEvent` 与 `IAnimationPoseQuery` 已落地于 `openspec/specs/animation/spec.md`，`Audio.World` 已落地于 `openspec/specs/audio/spec.md`，Aurora 骨骼渲染解耦接口 `ISkeletalPoseSource`/`ISkeletalRigSource` 也已落地。展开排期时直接基于这两个现有接口建立独立 bridge target。
> Owner: `audio-animation-bridge`. Prerequisites: satisfied (`animation`, `audio`).

## Why

Animation events (`animation-events`) should drive audio, e.g. footsteps, weapon sounds, or state-transition
stingers. `Animation` (depends on `Core`) and `Audio` (depends on `Framework`) must stay mutually independent, so
the mapping belongs in a new bridge layer, mirroring how `render/adaptor` links `Animation` + `Framework`.

## What Changes

- Add a bridge layer that links `Animation` + `Audio` (neither module gains a dependency on the other).
- Add a component mapping animation event names to audio clips, bus, volume, pitch, and spatial parameters.
- Subscribe to the animation event dispatch; on a matching event, play through `AudioSystem` / `AudioSource`.
- Support 3D positioning at a bone socket (e.g. foot/weapon), which needs a bone world-transform query.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `audio`: event-name to audio-clip mapping component and playback wiring.

## Related backlog

- `AnimationEvent` dispatch and `IAnimationPoseQuery` bone/socket transform queries are now delivered in `openspec/specs/animation/spec.md`.
- `ISkeletalRigSource` / `ISkeletalPoseSource` Aurora decoupling is now delivered in `openspec/specs/aurora-renderer/spec.md` and `openspec/specs/animation/spec.md`.

## Impact

- New bridge target linking `Animation` + `Audio`; a reflected component (registered in the audio component group).
- No change to the `Animation` or `Audio` module dependencies.

## Open Questions (expand later)

- One-to-one event/clip mapping vs weighted variants (randomized footsteps).
- Whether the mapping is per-actor authored data or an asset (event table).
