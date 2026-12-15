# Texture Streaming Baseline

Recorded 2026-10-27 on the Windows Debug build.

## Build

- `cmake -S . -B cmake-build-debug`
- `cmake --build cmake-build-debug --config Debug --parallel`
- Full build passes.

## Test Results

| Target | Result |
|---|---|
| Aurora.AdaptorTest | 89 passed |
| Aurora.CoreTest | 106 passed, 1 skipped |
| Aurora.RHITest | 145 passed |
| Aurora.CookTest | 53 passed |
| Aurora.PipelineTest | 48 passed |
| Aurora.Renderer.ResourceTest | 41 passed |
| Aurora.Renderer.ProductsTest | 12 passed |
| Aurora.Renderer.GpuSubmissionTest (IndexedRaster + ImageUploads) | 84 passed |
| Aurora.Renderer.GpuSubmissionTest (non-host suites) | 61 passed |
| FrameworkTest | 205 passed |
| EditorCoreTest | 179 passed |
| EditorShellTest | 144 passed |
| Aurora.ShaderTest | 64 passed |
| SandboxProjectTest | 13 passed |

## Streaming Measurements

- Vulkan and DX12 `Device::QueryMemoryInfo` report valid budget/usage on the RTX 4060 test machine; Metal is not built on Windows.
- Policy pressure baseline: 2 MiB cap, 1.9 MiB full + 0.05 MiB fallback; verifies in-place downgrade loads fallback before releasing FULL.
- Fallback-first baseline: first request is FALLBACK, then FULL after fallback publishes; fallback is released after FULL adoption.
- Runtime status bar exposes live resident bytes/cap, fallback/full counts, evictions and deferrals.
- No long-run production resident/read-latency trace has been captured yet.

## Rollback

- `r.TextureStreaming=false` is restart-scoped and restores immediate full image loading.
- Test `SceneMaterialSource.DisablingStreamingRestoresEagerMaterialImages` verifies the eager path for a 4 MiB texture.
