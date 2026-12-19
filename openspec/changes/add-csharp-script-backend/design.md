## Context

This change carries forward Phase 2 (`plugins/script-csharp`) from archived `2026-12-18-add-unified-script-abstraction`, building directly on the delivered `engine/script` contracts (`ScriptBackendRegistry`, `IScriptBackend`, `IScriptRuntime`, `IScriptInstance`, `SkyScriptHostApiV1`, and `ScriptWorldOps`).

## Goals / Non-Goals

**Goals**
- Integrate a managed C# scripting backend (`"csharp"`, `.cs`/`.dll`) through `engine/script` without adding C#-specific dependencies to `engine/script` or `Framework`.
- Support Windows-safe hot reload via shadow-copied assembly loading inside a reloadable child `MonoDomain` (or collectible .NET `AssemblyLoadContext`).
- Expose `SkyScriptHostApiV1` to managed code via `SkyEngine.Script.dll` (`SafeHandle` wrappers + direct blittable fast-path calls for hot math/World APIs).
- Enforce thread-attach guards and deterministic GC handle release before domain unload and runtime shutdown.

**Non-Goals**
- Modifying `engine/script` ABI contracts unless a concrete gap is discovered during implementation.
- Enabling `SKY_BUILD_CSHARP` by default in standard builds.

## Decisions

### Managed Backend Architecture (`plugins/script-csharp`)

```text
+-------------------------------------------------------------------+
| Host / World / Editor  (consumes only engine/script interfaces)   |
+---------------------------------+---------------------------------+
                                  | ScriptBackendRegistry ("csharp")
                                  v
+-------------------------------------------------------------------+
| plugins/script-csharp  (CSharpScript.Static + CSharpScriptModule) |
|  - MonoRuntime : IScriptRuntime (JIT_MANAGED | LOAD_MODULE |      |
|                  HOT_RELOAD | STATIC_C_ABI)                       |
|  - Root MonoDomain (process-lived) + Child AppDomain (reloadable) |
|  - Registers SkyScriptHostApiV1 via mono_add_internal_call / ptr  |
+---------------------------------+---------------------------------+
                                  | Managed <-> Native C ABI
                                  v
+-------------------------------------------------------------------+
| Managed Assemblies                                                |
|  - SkyEngine.Script.dll (P/Invoke / InternalCall wrappers,        |
|    SafeHandle for SkyScriptObjectHandle, generated typed structs) |
|  - GameScripts.dll (loaded from shadow copy for Windows reload)   |
+-------------------------------------------------------------------+
```

Key design rules:
1. **Two-domain isolation for hot reload**: Keep the root domain alive for the module session and load user assemblies into a dedicated reloadable child domain from shadow-copied `.dll`/`.pdb` files so rebuilding C# projects on Windows never collides with locked binaries. `ReloadModule` snapshots reflected script fields, unloads the child domain, recreates it, reloads the updated assembly, and restores state on the main-thread safe point.
2. **Flat C ABI + generated fast-path bindings**: Bind `SkyScriptHostApiV1` via `mono_add_internal_call` (or `HostBridge.Initialize(IntPtr api)`). Keep high-frequency math/transform/World APIs as direct blittable `extern "C"` calls rather than boxing through `Any`.
3. **Thread attachment & GC handle discipline**: Any native thread invoking the managed runtime attaches via a scoped attach guard; native references to managed script instances hold GC handles that are explicitly released before domain unload and runtime teardown.
4. **Opt-in build & packaging**: Gate with `SKY_BUILD_CSHARP` (default OFF) and provision runtime libraries + BCL under `3RD_PATH/<platform>/` via `cmake/thirdparty.json`.

## Risks / Trade-offs

- **[Mono vs CoreCLR / AOT platforms]**: Classic Mono JIT works on desktop and Android, while iOS requires AOT or CoreCLR/NativeAOT. Keeping `SkyScriptHostApiV1` pure C ABI allows choosing Mono or .NET 8+ CoreCLR (`hostfxr` + collectible `AssemblyLoadContext`) without altering `engine/script`.
- **[Handle lifetime in `SkyScriptHostApiV1`]**: Managed wrappers (`SafeHandle` / `IDisposable`) must pair creation with deterministic disposal/finalization to prevent handle leaks across hot reloads.

## Open Questions

- Finalize runtime choice between **classic Mono** (`libmono-2.0` + `MonoDomain` unload) and **.NET 8+ CoreCLR** (`hostfxr` + `AssemblyLoadContext(isCollectible: true)`).
