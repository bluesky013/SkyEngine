# Tests and headless CI

Hosted CI runners are headless: they have no physical GPU, no device driver suitable for the renderer backends, and no display server. Desktop workflows therefore run:

```sh
ctest --test-dir build --output-on-failure --timeout 180 -LE '^(gpu|locale)$'
```

The excluded tests are expected to be skipped there. Do not add a hosted GPU job to work around this; those tests must run on a machine with the real backend.

## Labels

| Label | Meaning | Where it runs |
|---|---|---|
| `gpu` | Creates an Aurora `Instance`/`Device`, renders, or exercises a native backend/swapchain | Local machine or self-hosted GPU runner (`python python/run_gpu_tests.py`, or `ctest -L '^gpu$'`) |
| `locale` | Needs an OS code page that can represent non-ASCII paths (for example CJK project paths via `path::string()`) | Platform-specific; hosted Windows runners do not guarantee the required code page |

Target labels apply to the whole executable, not individual gtest cases. A single binary is either eligible for hosted CI or it is not.

## Classifying a test

- A test that does not create an `Instance`/`Device` and does not need a window/display belongs in a non-`gpu` target. Use plain `TEST`/`TEST_F` with a CPU fixture.
- Do not use `AuroraVulkanTest`/`AuroraD3D12Test`/`AuroraMetalTest` (or any fixture whose setup initializes a device) just to get test helpers. If only the computation is under test, use a CPU fixture or move the case to the owning module's CPU test target.
- If a test needs to stay next to GPU tests but is CPU-only, put it in a dedicated CPU target. For example, the RHI CPU suites live in `Aurora.RHI.CpuTest` (`engine/aurora/rhi/CMakeLists.txt`), while `Aurora.RHITest` keeps only device/backend cases with `LABELS gpu`.
- Fixture-only device dependencies are a classification bug: for example, `RgBlockDescTest` only computes field offsets and must not require a GPU fixture.
- Metadata/reflection registration belongs in the executable `main` or a single gtest `Environment`, not in individual cases or repeated `SetUp` calls.

## Running GPU tests

Hosted CI still compiles GPU test targets when `SKY_BUILD_TEST=ON`; that is compile coverage only, not execution coverage. Before merging renderer/backend changes, run them on a GPU machine:

```sh
python python/run_gpu_tests.py --build-dir cmake-build-debug --config Debug
# or directly:
ctest --test-dir cmake-build-debug -C Debug -L '^gpu$' --output-on-failure
```

Desktop workflows list the skipped `gpu` and `locale` targets before running the headless tests so it is clear what was not executed.

## Locale tests

`SandboxProject.LocaleTest` verifies project creation in a directory containing CJK characters. `std::filesystem::path::string()` on Windows is code-page dependent, so the test only makes sense on a runner whose active code page can represent those characters. It is kept out of hosted CI until the path handling is made code-page independent (wide/UTF-8 APIs) or a runner with the required locale is available.

## Adding tests

- Add unit tests to the module's existing CPU target whenever possible; do not create a new executable unless the link/compile contract differs.
- Do not put CPU-only files behind a `gpu` label or in a `gpu` target glob. CI explicitly lists skipped targets; an unexpectedly skipped CPU suite is a bug.
- Keep `gpu` targets for tests that genuinely exercise a device. If a new test needs a device only because it shares a fixture, split the computation from the device setup first.
