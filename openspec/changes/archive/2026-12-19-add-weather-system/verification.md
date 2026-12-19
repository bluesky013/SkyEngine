# W1 verification

Date: 2026-11-10. Scope: CPU Weather, independent value contracts and World integration; no environment rendering is claimed.

## Build

Used the existing `cmake-build-debug` cache with Visual Studio 17 2022, Debug and
`3RD_PATH=D:/Code/Engine/sky_3rd/Win32`. Closed SandboxEditor before configuration.

- `cmake -S . -B cmake-build-debug`: passed, including the production source ownership audit.
- Built `Weather.Interface`, `Weather.InterfaceTest`, `Weather`, `WeatherTest`, `Weather.Assets.Static`, `Weather.Metadata`, `Weather.AssetsTest`,
  `Weather.Adaptor.Static`, `Weather.World`, `Weather.WorldTest`, `Weather.ModuleTest` and `FrameworkTest`.
- Rebuilt the Weather targets after the final contract/header/dependency refinement: passed.
- Built `SandboxModule` and `SandboxEditor`, including resource/config deployment, after restoring the
  original Weather integration option: passed.
- Configured the same cache with `-DSKY_BUILD_WEATHER=OFF`, built Weather.InterfaceTest and WeatherTest,
  and ran their 12 tests: passed. CMake's file-api codemodel contains only Weather.Interface, Weather and
  those two tests; Weather integration targets are absent and the generated runtime switch is false.
- Restored `-DSKY_BUILD_WEATHER=ON` and verified both the cache and generated runtime switch. Rebuilt the
  actual metadata/World modules and editor host; assets/World/module tests passed again after restoration.

The first sandboxed build failed in existing Core sources with MSVC C1902. The same build outside the
sandbox passed without compiler/cache/source workarounds. Existing third-party missing-PDB LNK4099 warnings remain.

## Executed tests

| Check | Result | Coverage |
| --- | --- | --- |
| Weather.InterfaceTest | 3/3 passed, ON and OFF | Authored snapshot queries, invalid input preservation, pure validation/evaluation without simulation linkage; compile-time guard rejects inherited host/Framework/Aurora include roots |
| WeatherTest | 9/9 passed | Invalid input, immutable/concurrent snapshots, interrupted transitions, exact endpoints, decimal step boundary, debt/pause/seek, command backpressure/cancellation, enum bounds, checkpoint restore, transactional batch queries |
| Weather.AssetsTest | 4/4 passed | Versioned presets/checkpoints, every truncation boundary, invalid boolean/version/value, reflected JSON config round trip; concrete host header unavailable |
| Weather.WorldTest | 6/6 passed | Publication before Actor Tick, retained debt during StopSimulation, immediate reset invalidation, separate Worlds, detach/shutdown, duplicate registration and invalid config; private host include root does not propagate |
| Weather.ModuleTest | 1/1 passed | Client links only Weather.Interface and Framework; real DLL discovery, metadata surviving manager replacement, interface checkpoint calls and shutdown with retained handles |
| FrameworkTest `--gtest_filter=*World*:*Component*:*Module*` | 50/50 passed in initial W1 | Existing World assets, component lifecycle, subsystem registration, module lifecycle and application shutdown; no further Framework source changes in the contract refinement |
| `python/tests/test_cmake_source_ownership.py` | 26/26 passed | Existing source owner/compile variant regression suite |

The Python source ownership suite used `cmake-build-debug/weather-verification-temp` as `tempfile.tempdir`
because the sandbox's default temporary directory denied access. No test behavior was modified.

`openspec validate add-weather-system --strict` and `git diff --check` passed. All 19 new C++ headers/sources
passed ASCII and exception/RTTI scans. Public includes use domain paths; tests link implementation targets,
with only the existing shared test main compiled by multiple test executables.

## Existing environment limitations

`python python/third_party.py -p Win32 -o D:/Code/Engine/sky_3rd --check` reported 8 pre-existing cache
metadata discrepancies: stale miniaudio/recast/enet/slang and missing metadata for
vulkan_headers/nanosvg/openssl/cpython. There were zero missing declared outputs. The targeted libraries,
modules, tests and editor builds above succeeded with the existing cache; no third-party upgrade was performed.

## Delivered boundary and follow-up gates

- W1 is in `engine/weather/{core,assets,adaptor}`; no plugin or Aurora dependency in core. One new Weather
  header moved to its host include root; no existing subsystem directories moved.
- World configuration uses the existing reflected config panel. Reflection/serialization and editor linking
  were verified; no visual UI interaction test was performed.
- Presets are inline state with validated codecs. Asset UUID/product loading, builders, authored components,
  spatial volumes and specialized previews are not implemented in W1.
- E1/W2 require sampled-depth routing, ordering and transparent-medium/Particle contracts before sky,
  height fog and cloud-layer rendering. E2 additionally requires persistent history/LUT ownership and
  supported volume-image/view/binding contracts before atmosphere and volumetric effects.
- Native rendering quality/performance, multi-view GPU behavior, Metal/mobile and cross-endian archive
  compatibility remain outside this CPU delivery. See the weather and environment rendering design documents.
- No commit, main-spec synchronization or archive was performed.

## Contract refinement evidence

The initial source audit identified a shared public/host include root, pure helpers compiled in the simulation
library, and broad World/asset dependencies. The follow-up implementation resolves those packaging gaps:

- WeatherTypes.cpp compiles only in Weather.Interface; WeatherSession.cpp compiles only in Weather.
  Both depend only on Core/contracts. The source ownership audit and 26 regression tests passed.
- WeatherSnapshot.h has no session/control/checkpoint, Framework or Aurora declarations/includes.
- Generated Debug project inspection confirmed that InterfaceTest, AssetsTest and ModuleTest do not link
  Weather.lib; Weather.World does not link Weather.Assets.Static.lib. Interface/assets/public World clients
  have no simulation-host include root. Compile-time guards also enforce that visibility in the tests.
- The World module still depends on Weather.Metadata in the host manifests. Reflection ownership and service
  ordering are unchanged; the private CPU host dependency does not become a public include dependency.
- Staged the core install script under `cmake-build-debug/weather-contract-install`. The shared include root
  contains snapshots/control data but no `weather/WeatherSession.h`; that header exists only under
  `include/weather-host/weather`. Both static libraries install successfully. This checks header placement,
  not a complete exported SDK package or cross-platform install.
- OFF build evidence is in `cmake-build-debug/weather-off-build.log`; ON restoration and editor build evidence
  is in `cmake-build-debug/weather-restored-build.log`. No generator/3RD_PATH change was made.

Renderer execution remains constrained to frozen value inputs without session/World access. This W1 record
covers CPU/link tests. The subsequent [E1 change](../add-weather-environment-rendering/verification.md)
adds static rendering and native verification; simulation-driven presentation/restart remains a W2 gate.
