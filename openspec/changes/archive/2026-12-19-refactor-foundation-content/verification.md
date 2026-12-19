# Validation record

Implementation and focused Windows / VS 2022 verification completed on 2026-11-27. No commit or archive performed.

## Configuration and boundaries

- `openspec validate refactor-foundation-content --strict`: passed.
- `python/tests/test_cmake_source_ownership.py`: 26/26 passed (12.408 s).
- `python/tests/test_module_configuration.py`: 5/5 test methods passed, 26 configure cases (125.110 s).
- `python/tests/test_animation_configuration.py`: 2/2 test methods, including all target/packaging matrix cases, passed (45.777 s).
- Actual existing `cmake-build-debug` configure passed, including the source ownership guard.
- Framework production and Sandbox core/shell/widgets/ui have no Content includes. Framework and editor infrastructure targets do not link Content implementations.

Python configure fixtures use UTF-8 mode, VS 2022 x64 and workspace-local temporary directories. The initial system-temp attempts could not discover the compiler; no checks were disabled to obtain the passing runs. Existing build cache generator and third-party path are retained. Development and Recast were temporarily enabled to verify real builder targets, then both restored to their original OFF values. The final configure passed with those restored options.

## Toolchain notes

The sandboxed MSVC build reported C1902 despite matching compiler/PDB tool versions. Retrying the same workspace build with ordinary process permissions proceeded to normal source compilation. Missing direct includes exposed by the WorldAsset move were fixed.

Third-party `--check` reports 8 pre-existing missing/stale metadata entries (miniaudio, vulkan_headers, recast, enet, nanosvg, slang, openssl, cpython), with zero missing output artifacts. This change does not update third-party dependencies; actual build/test outcomes are recorded separately below.

## Real builds and tests

The following real targets built successfully in the existing Debug cache:

- Core, Framework, Content.Assets.Static, Content.Metadata, Content.World.Static/Content.World, Content.Builder.Static/Content.Builder.Module.
- Content.Editor.Documents, Content.Editor.Static/Content.Editor, SandboxModule, SandboxEditor and AssetTool.
- NavigationBuilder.Static and SkyNavigation.Builder, including their Content asset dependency.
- All test executables listed below and their real implementation dependencies.

| Test executable / selection | Passed |
| --- | ---: |
| CoreTest, Curve suite | 8 |
| FrameworkTest | 344 |
| Content.AssetsTest | 33 |
| Content.WorldTest | 3 |
| Content.BuilderTest | 1 |
| Content.EditorTest | 27 |
| EditorCoreTest | 215 |
| EditorShellTest | 178 |
| SandboxProjectTest | 28 |
| Audio.AssetsTest | 7 |
| Particle.WorldTest | 10 |
| Weather.WorldTest | 8 |
| Weather.RenderAdaptorTest | 18 |
| Weather.ParticleTest | 10 |
| Aurora.AdaptorTest | 116 |
| Aurora.CookTest | 66 |
| JoltPhysicsTest | 81 |
| **Total executed C++ cases** | **1153** |

Jolt retains five pre-existing disabled tests; they are not counted as passed. New tests cover Content metadata-only activation, real competing/restarted World module sessions, product load failure preserving a prior World, safe actor assembly, source rollback and non-narrowed enum boundaries, and editor provider ownership/lifetime.

SandboxEditor completed a bounded eight-frame smoke run. Logs confirm Content.Metadata, Content.World, Content.Editor and Content.Builder.Module loaded, the engine module set initialized, Vulkan queued its first present, and the renderer stopped cleanly. This is startup/render/shutdown evidence, not a manual visual inspection of every editor interaction.

Sandboxed atomic-file tests initially failed. The same tests passed under ordinary Windows permissions. Two Framework runs accidentally overlapped and shared a fixture, producing invalid intermediate results; after stopping the duplicate and deleting its generated `imported.t1` within the build fixture, the final serial full run passed 344/344. No test expectations or production behavior were weakened for these environment failures.

Final `git diff --check` passed. All 123 new/modified C++ files were checked for ASCII-only content. Changed code was formatted with the installed clang-format 19.1.5. Static dependency review found no Framework-to-Content or editor-infrastructure-to-Content implementation dependency.

Logs and gtest XML are in the ignored `output/content-*` files. Other platforms and actual static-module execution were not run; configuration/static factory inventory was checked. The user's pre-existing weather samples, auto-exposure change and Core VDB change were not modified.

## Missing-manifest fallback review fix

The review identified that EditorApplication's missing-config fallback did not activate Content.Editor after World UI moved out of Sandbox. The fallback now registers Content.Metadata, Content.Editor with its metadata dependency, and SandboxModule with a Content.Editor dependency. Registration failures propagate explicitly; no new Content include/link dependency was added to editor infrastructure.

- Rebuilt Content.Metadata, Content.Editor, SandboxModule and SandboxEditor successfully in the existing Debug cache.
- Five focused EditorShellTest cases passed: NewWorldDialogOpens, WorldConfigPanelTogglesSubsystem, ConfigPanelArrangesFormWithoutPaintingHeader, NewWorldNameLocationAndCreateUseTheNewSlotsWithoutPainting, and WorldConfigReflectedEditsUndoAndSubsystemToggleStillUseTheDocument.
- Temporarily removed only the deployed `output/bin/Debug/configs/modules_editor.json` and launched the real editor with an isolated project. Native UI interaction opened File > New World, displayed the name/location dialog, created and saved `output/content-fallback-ui/assets/main.world`, and bound the Config panel to that document. Closing the World restored the Config panel's `No world open` state. The minimal fallback loads no World subsystem providers, so this UI run has no subsystem fields; field editing, toggles and undo are covered by the five tests above.
- A subsequent eight-frame missing-config run reopened that World successfully. Its log confirms Content.Metadata and Content.Editor initialized before SandboxModule, shell construction succeeded, and the renderer shut down cleanly. The process exited 0 with no ERROR entries.
- Restored the deployed manifest byte-for-byte, verified by SHA-256. No editor process remains from validation.

Evidence: `output/content-fallback-build.log`, `output/content-fallback-tests.log`, and `output/content-fallback-ui/smoke.stdout.log`. Native UI screenshots were inspected during the run. No commit or archive performed.

## Delivery preparation (2026-11-28)

- Added the [engine and plugin dependency diagram](../../../docs/architecture/content-dependencies/skyengine-dependencies.png) with its JSON snapshot, renderer and reading conventions. Solid arrows represent direct compile/link dependencies; dashed arrows represent explicit module loading dependencies. The grouped view covers all ten plugins and distinguishes asset, runtime, builder and editor ownership.
- Revalidated `refactor-foundation-content`, `add-curve-asset` and `refactor-animation-clip-ownership` with strict OpenSpec validation. All passed.
- Fetched origin and checked `dev_refactor_rhi` against `origin/dev_refactor_rhi`: both point to `6ad46e9f`, with zero commits ahead or behind. The changes are based on the current remote tip; no commits require rebasing.
- Prepared one implementation/specification/diagram commit. The pre-existing weather samples, auto-exposure change and Core VDB change remain excluded. Commit and push await the user's approval of the exact message and file list; archive remains outside this request.
