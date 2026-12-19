> Status (2026-12-18): **deferred** (Phase 2 follow-up split from archived `2026-12-18-add-unified-script-abstraction`); owner: `add-csharp-script-backend`. Phases 1 & 3 (`engine/script`, `Script.Metadata`, `Script.World`, `SkyScriptHostApiV1`, `plugins/python`) are delivered and archived; this change tracks the optional C# managed scripting backend (`plugins/script-csharp`).

## Why

SkyEngine's backend-neutral scripting contracts (`engine/script`, `ScriptBackendRegistry`, `SkyScriptHostApiV1`, `ScriptComponent`, `ScriptWorldSubSystem`) and Python backend (`plugins/python`) are delivered, leaving managed JIT/AOT gameplay scripting (C# via Mono or CoreCLR) as an unimplemented opt-in backend. Isolating Phase 2 into its own deferred change keeps the delivered scripting contracts synced into `openspec/specs/script/spec.md` while tracking the C# runtime decision, provisioning, hot-reload AppDomain/ALC design, and cross-language World verification cleanly.

## What Changes

- **Provision opt-in C# runtime (`SKY_BUILD_CSHARP`, default OFF)** in `cmake/thirdparty.json` and platform find modules after finalizing Mono (`libmono-2.0`) vs .NET CoreCLR (`hostfxr`).
- **Add `plugins/script-csharp` (`CSharpScript.Static`, `CSharpScriptModule`, `CSharpRuntimeTest`)** registering `"csharp"` (`.cs`/`.dll`) into `ScriptBackendRegistry`.
- **Implement isolated reloadable managed domain** (root domain + shadow-copied reloadable child domain / collectible ALC, thread-attach guard, `MonoGCHandle`/handle tracking, deterministic teardown).
- **Build managed bridge assembly `SkyEngine.Script.dll`** binding `SkyScriptHostApiV1` with `SafeHandle` wrappers for `SkyScriptObjectHandle` and high-frequency typed bindings.
- **Verify cross-language World execution** running Python and C# scripts side-by-side through `ScriptWorldSubSystem`.

## Capabilities

### New Capabilities

None (extends existing `script` capability).

### Modified Capabilities

- `script`: Add optional managed C# backend (`plugins/script-csharp`) supporting isolated shadow-copied assembly domains, hot reload, and deterministic handle teardown.

## Impact

- **Planned plugin**: `plugins/script-csharp` (`CSharpScript.Static`, `CSharpScriptModule`, `CSharpRuntimeTest`), gated by `SKY_BUILD_CSHARP` (default OFF).
- **Zero impact when disabled**: `engine/script`, `plugins/python`, and default builds remain unaffected.
