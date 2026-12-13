# Audio boundary validation

Validated on 2026-11-26 with Windows, Visual Studio 2022 and Debug configuration in the existing `cmake-build-debug` tree. The generator and `3RD_PATH` were preserved. This change remains uncommitted and unarchived.

## Concentrated regression

| Executable | Tests passed | Coverage |
| --- | ---: | --- |
| AudioTest | 6 | Core-only engine/bus behavior, registry failure/retry and shutdown |
| Audio.AssetsTest | 7 | Legacy Clip bytes, malformed input rejection, metadata without runtime, World cook/binary roundtrip |
| Audio.WorldTest | 5 | Source/device shutdown order, retained World, silent World, foreign subsystem rejection |
| AudioBackendTest | 8 | Null-device decode/playback/spatialization, real module registration, retained World/Clip teardown and ownership conflicts |
| AudioBuilderTest | 4 | Metadata-only WAV cook/readback, definition/session restart, missing metadata rejection and failed publication preservation |
| FrameworkTest | 363 | Framework/module/asset/World regression |
| SandboxProjectTest | 28 | Project/editor session integration |
| **Total** | **421** | **No failures or skipped tests** |

Actual static packaging additionally built and ran AudioBackendTest (8) and AudioBuilderTest (4). The first executable links the device, World, metadata and decoder module factories together; the second activates metadata and decoder only. All 12 passed. After the final decoder isolation fix, the four dynamic cook tests were rebuilt and rerun successfully.

Python regression: 38 tests passed from `test_audio_configuration`, `test_cmake_source_ownership`, `test_module_configuration` and `test_create_package_smoke`. The Audio configuration matrix covers backend OFF/ON, shipping/tool and dynamic/static packaging, including static test registrations. These fixtures validate target composition; they do not claim full shipping application execution.

## Real build coverage

- Backend OFF: Audio, Audio.Assets.Static, Audio.World.Static, Audio.Metadata, Audio.World and their core/assets/World tests.
- Backend ON: AudioBackend.Static, AudioModule, AudioBuilder.Static, SkyAudio.Builder and both backend/builder test executables.
- Dynamic integration: AssetTool, SandboxModule, SandboxEditor, FrameworkTest and SandboxProjectTest.
- Static integration: the real Audio module targets and the two linked native module test executables, without recompiling module sources in test targets.

The existing cache is restored to `SKY_BUILD_AUDIO=OFF` and `SKY_MODULE_PACKAGING=dynamic`, with host/module products rebuilt for that configuration. The previous Content/Animation work and its enabled Animation setting are retained.

## Issues found and resolved

- The first native build exposed `Name` construction from `string_view`; the new call sites now pass the literal-backed `.data()` form.
- Actual static linking exposed miniaudio's internal `ma_atomic_global_lock`, which bypasses its public API decoration. The decoder uses private functions and a separately named internal lock, keeping device and decoder implementations independent. Dynamic and static cook tests passed after the fix.
- Review removed implicit Audio World injection from programmatic host defaults: custom module selection must declare the device dependency explicitly so World teardown precedes device shutdown.

Source ownership validation, strict OpenSpec validation and `git diff --check` pass. Audio C++ files are ASCII-only; no new exception or RTTI paths were introduced. Sample and automatic-exposure files match their pre-existing hashes; no files are staged.

## Scope and migration

See [Audio subsystem boundaries](../../../docs/features/audio-subsystem.md) for target, module and WorldDesc migration. Old Worlds containing audio components must enable the Audio subsystem; unchanged asset IDs and binary field order do not preserve the earlier partial attachment behavior.

Validation covers Windows Debug and the null backend, not other platform devices, acoustic output quality, every supported codec, full static Sandbox/AssetTool applications or a complete shipping application. Existing third-party missing-PDB linker warnings remain.

Detailed build logs and gtest XML are local ignored evidence under `cmake-build-debug/audio-boundaries/`.

## Review cleanup and revalidation — 2026-11-26

Removed stray text from the migration documentation and put the corresponding public header first in AudioBuilder.cpp and AudioListenerComponent.cpp. No Audio behavior changed.

After all review fixes, temporarily enabled Audio in the existing dynamic Debug build and rebuilt the real World, builder and backend dependencies with their tests. Audio.WorldTest (5), AudioBuilderTest (4) and AudioBackendTest (8) passed without skips, as part of a combined 87-test native batch. The combined configuration/source-ownership/module/package Python batch passed 44 tests. These follow-up counts overlap the earlier runs and must not be added as distinct coverage.

Restored `SKY_BUILD_AUDIO=OFF` and rebuilt SandboxModule, SandboxEditor and AssetTool. Evidence is under `cmake-build-debug/subsystem-submit-fixes-20261126/`. The device/platform and third-party environment limits above remain; no dependency metadata was rewritten and no commit or archive was performed.
