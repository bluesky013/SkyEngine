> Status (2026-12-18): **deferred** (Phase 2 C# backend split from archived `2026-12-18-add-unified-script-abstraction`).

## 1. C# Managed Backend (`plugins/script-csharp`, deferred)

- [ ] 1.1 Finalize runtime selection decision (classic Mono `libmono-2.0` vs .NET CoreCLR `hostfxr`) and add opt-in third-party provisioning (`SKY_BUILD_CSHARP`, default OFF) in `cmake/thirdparty.json` + `Findmono.cmake` (or CoreCLR find module).
- [ ] 1.2 Create `plugins/script-csharp` (`CSharpScript.Static`, `CSharpScriptModule`, `CSharpRuntimeTest`) registering `"csharp"` (`.cs`/`.dll`) into `ScriptBackendRegistry`.
- [ ] 1.3 Implement root `MonoDomain` + shadow-copied reloadable child `MonoDomain` (or collectible CoreCLR `AssemblyLoadContext`), thread-attach guard, GC handle tracking, and deterministic teardown before runtime cleanup.
- [ ] 1.4 Build managed bridge assembly `SkyEngine.Script.dll` binding `SkyScriptHostApiV1` (with `SafeHandle` wrapper for `SkyScriptObjectHandle`) plus metadata-driven C# binding generation for high-frequency engine types.
- [ ] 1.5 Verify `CSharpRuntimeTest` covering assembly loading, C ABI object/member/method round-trips, hot-reload cycle, and clean shutdown without handle leaks.
- [ ] 1.6 Add cross-language World integration test running Python and C# scripts side-by-side through `ScriptWorldSubSystem`.
