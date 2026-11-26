# Validation — 2026-11-26

This record covers `refactor-animation-clip-ownership` and its successor `decouple-animation-skeleton-lifecycle`. No commit or archive was performed.

## Implemented boundary

- `Animation` still depends only on Core and optional ACL. Its algorithm sources were not changed.
- `Animation.Assets.Static` owns Clip/Graph/Skeleton persistence; `Animation.GraphAssets` is the unique production metadata owner.
- `Animation.World` owns both asset providers and pose/control services. Candidate objects are prepared before publication; a failed start preserves external owners. Shutdown withdraws interfaces, drains the host, then releases providers.
- Content retains Framework World cooking. Its Clip-only adaptor, metadata, runtime and views targets are removed.
- Aurora retains Mesh/Skin and rendering. Its runtime no longer manages the Skeleton source; model cook consumes Animation assets without linking Animation.World or Animation.Builder.
- Canonical Animation headers and legacy forwarding headers preserve public includes, C++ type identities, asset identifiers and product versions. Existing custom module manifests require the migration described in design.md.

## Build and configuration

Used the existing `cmake-build-debug`, Visual Studio 17 2022, and `D:/Code/Engine/sky_3rd/Win32` dependency cache. Debug configuration and dynamic module packaging were retained.

1. With `SKY_BUILD_ANIMATION=OFF`, configured and built Animation assets/metadata/builder, Content World builder, Aurora cook/adaptor, their tests and the real AssetTool. Assets and standalone cooking remained available without Animation.World.
2. Enabled `SKY_BUILD_ANIMATION=ON` and built the real World/editor modules, SandboxModule, SandboxEditor and all affected regression targets. The validation checkout is left with this option ON.
3. CMake source-ownership checks passed. The Python configuration matrix covers shipping/tool/test/editor, static/dynamic selection and OFF configurations; graph algorithms retain exactly one `Animation` owner.

The first restricted MSBuild invocation stalled during its system check. It was stopped and the same authorized build completed in the normal user environment with node reuse disabled. Build output contains existing third-party missing-PDB warnings.

## Concentrated regression

| Executable | Passed | Package-only cases deferred to specialized run |
|---|---:|---:|
| Animation.AssetsTest | 8 | 0 |
| Animation.BuilderTest | 7 | 0 |
| Aurora.CookTest | 66 | 0 |
| Aurora.AdaptorTest | 116 | 0 |
| AnimationTest | 78 | 0 |
| Animation.WorldTest | 17 | 0 |
| Animation.ModuleTest | 5 | 0 |
| Animation.EditorTest | 9 | 0 |
| Aurora.Renderer.ModuleTest | 12 | 2 |
| Aurora.Renderer.StaticModuleTest | 12 | 2 |
| EditorShellTest | 178 | 0 |
| EditorRenderTest | 50 | 0 |
| SandboxProjectTest | 28 | 0 |
| FrameworkTest | 363 | 0 |
| Particle.ModuleTest | 1 | 0 |
| Weather.ModuleTest | 1 | 0 |
| Total | 951 | 4 |

The five real Animation module tests include CPU World evaluation from saved Clip/Skeleton products without Aurora.Render or a renderer provider, retained results after shutdown, conflicting source owners and retry, metadata-only Graph/Clip/Skeleton cook, and runtime/cook/editor metadata reuse. Existing codec, invalid-input, combined mesh cook and retained-snapshot regressions passed.

The four package-only cases were then exercised using relocated shipping products on both Vulkan and DX12, through the existing `python/tests/run_shader_package_tests.py` harness and the static renderer fixture. All 9 specialized executions passed: one compiler-free Core distribution test, four dynamic renderer cases and four static renderer cases. Runtime directories contained the new Animation metadata module and no shader source/compiler files. No shader or physical-lighting implementation changed.

Python regression covered `test_cmake_source_ownership`, `test_animation_configuration`, `test_module_configuration` and `test_create_package_smoke`: 37 distinct tests passed. The initial animation matrix assertion assumed case-sensitive source paths; it was corrected to compare normalized complete paths and still require exactly one owner, then only that test file was rerun.

## Review and evidence

- Independent review caught and resolved Sandbox extension startup ordering and missing programmatic Aurora-to-Animation metadata dependencies.
- `git diff --check`, changed C++ ASCII checks and both OpenSpec strict validations passed. The updated active skeletal workflow delta also validates; its previous unfinished functional/visual acceptance remains pending.
- Sample and automatic-exposure file hashes match the pre-existing excluded inventory. The index remains empty.
- Local logs, gtest XML, build results and the final audit are under `cmake-build-debug/animation-ownership/` (ignored build evidence).

Runtime coverage is Windows Debug. Static configuration and the Aurora static renderer entry were tested; a complete statically packaged Animation application, other platforms and manual editor interaction were not run. No unrelated workflow acceptance is marked complete.

## Review fixes and concentrated revalidation — 2026-11-26

Review reproduced a competing `Animation.Editor` session removing the active session's Clip summary provider during failed initialization cleanup. Each editor module instance now records successful initialization and only withdraws registrations owned by that successful session. Metadata definition ownership and registration remain unchanged.

`AnimationModules.FailedEditorSessionPreservesActiveViewsAndCanRetry` covers the document and summary providers, failed initialization and unload, retry after the active session shuts down, and unchanged metadata registration count. The rebuilt `Animation.ModuleTest` passed all 6 tests; `Animation.EditorTest` passed all 9.

After the fixes were complete, one combined batch passed 87 native tests with no failures or skips: Animation module/editor 15, Audio World/builder/backend 17, asynchronous Aurora material sources 5 and EditorRender 50. The configuration, source ownership, module and package Python suites passed 44 tests. These are targeted follow-up runs, not additional distinct coverage to add to the earlier totals.

Built the affected real modules and hosts in the existing Debug tree, temporarily enabling Audio to include its device and offline decoder implementations. Restored `SKY_BUILD_AUDIO=OFF`, retained `SKY_BUILD_ANIMATION=ON` and dynamic packaging, then rebuilt SandboxModule, SandboxEditor and AssetTool. Logs and XML are under `cmake-build-debug/subsystem-submit-fixes-20261126/`. No commit or archive was performed.
