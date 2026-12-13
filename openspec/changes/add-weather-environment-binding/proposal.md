## Why

W1 simulation and E1 static environment rendering are implemented independently. The next usable step is to bind selected visual channels to committed weather snapshots without making rendering depend on simulation execution or changing authored values.

## What Changes

- Add opt-in reflected bindings for cloud coverage, cloud wind, fog extinction and the simulation animation clock.
- Evaluate renderer-neutral presentation values through pure Weather.Interface helpers; only the render adaptor resolves the World provider.
- Freeze the exact WeatherStamp and visual values once per World per packet, shared across its views.
- Define explicit authored fallback versus required-source failure, diagnostics, discontinuity handling and continuous cloud motion.
- Verify real World publication, pause/seek/reset, render retirement/rebind, static compatibility and native rendering of driven values.

## Capabilities

### New Capabilities
None.

### Modified Capabilities
- `weather`: Snapshot-driven environment presentation and source-loss/lifecycle contracts.

## Impact

Existing Weather.Interface, Weather.Metadata, Weather.Render.Static and Weather.RenderAdaptor.Static targets. No new module, renderer dependency in simulation, plugin or directory relocation. This is W2a, not all of W2: Particle environmental input/control contracts and explicit day-cycle light ownership remain their prerequisite-bound follow-up work. W3/E2 remain planned.
