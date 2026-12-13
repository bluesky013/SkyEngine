## Context

Depends on the active add-weather-system contract refinement. Scene extensions already run after opaque and before tonemap. Their depth attachment is not sampleable unless selection is active, and transparent sprites have no medium input. E1 must close those seams without giving renderer execution a World or session pointer.

## Decisions

- Weather.Interface owns renderer-neutral EnvironmentSettings and validation. Weather.Metadata owns reflection. Weather.Render.Static depends on contracts and Aurora services, never Weather or Framework. Weather.RenderAdaptor.Static owns components, World lookup and frozen packet assembly; Weather.Render is its module entry.
- A single EnvironmentComponent per World is validated and registered on attachment. The host copies settings per output. Disabled or detached components produce no environment payload; already queued payloads retain their values. Static authoring requires no Weather World subsystem.
- Aurora owns SceneHeightFog and the scene-extension medium description contract. Pipeline rejects multiple medium providers for a view and passes one immutable description to extensions. Scene extensions declare sampled depth independently of depth testing/selection.
- Weather renders at order 50, before Particle at 100. It samples scene depth without attaching that depth in the same pass. Sky/clouds fill background pixels; opaque geometry receives premultiplied in-scattering plus destination transmittance, without sampling scene color. Existing IBL and exposure remain owned by Aurora.
- Fog density is constant below its base and decreases exponentially above it. The integral splits rays crossing the base and uses a stable horizontal limit. Sky rays use a bounded distance. Renderer-neutral authoring uses meters, inverse meters and linear radiance; no GPU policy enters Weather simulation state/checkpoints.
- Particle consumes only Aurora's medium description. Alpha and premultiplied sprites include in-scattering at their own depth; additive sprites apply extinction without adding a second fog color.
- Resource registration, shader products, frame borrowing and retirement reuse existing infrastructure. Shader C++ declarations remain authoritative and exported shader headers are checked in. Restart/rebind follows host/device epochs; no independent renderer loop or service.

## Non-Goals

Physical atmosphere, 3D fog/clouds, cloud shadows, day-cycle light driving, automatic precipitation spawning, local fog volumes and dynamic IBL are not E1. General transparent materials beyond the existing sprite path remain an explicit consumer integration requirement. No claim of Metal/mobile native verification.

## Verification

Validate malformed/duplicate inputs transactionally, reflection/World isolation and source retirement; test sampled depth without selection and medium sharing. Compile shader declarations and supported target artifacts. Native offscreen Vulkan dynamic/render-pass and DX12 readbacks cover background/geometry/fog, transparent sprites, multiple views and resource retirement. Run Weather CPU regressions to preserve the independent simulation boundary.
