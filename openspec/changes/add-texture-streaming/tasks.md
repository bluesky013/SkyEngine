> Status: core streaming types/policy/backend/CVars now live in `engine/aurora/core/renderer/streaming` and integrate directly with the process-wide `BudgetRegistry` / `BudgetCoordinator` foundation (`AuroraBudgetNames` VRAM buckets `gpu.vram.textures` prio 10 + `gpu.vram.geometry` prio 20 + `gpu.vram.transient` + `gpu.vram.lighting`, two-phase `BudgetReservation`, deferred `FALLBACK` release until GPU adopt confirmation, periodic `Device::QueryMemoryInfo()` refresh, skeletal mesh streaming, world-transformed bounds, reflected `TextureStreamingConfig`, single-owner CVar lifecycle, and Mesh LOD pressure bias in `PreparedScene`). Remaining optional polish: 7.2/7.3 tiers, P3 VT/pooling.

## 1. Foundation Types and Contracts

- [x] 1.1 Add `ResidencyLevel { UNLOADED, FALLBACK, FULL }` and an additive `residency` field (default `FULL`) to `RenderResourceKey` in `engine/aurora/core/include/aurora/renderer/RenderRasterData.h`.
- [ ] 1.2 Extend `RenderImageLayout` with exposed `mipLevels` and block row/slice pitch; add `ResidencyLevel` diagnostics to `RenderMaterialImage`.
- [x] 1.3 Add `TextureStreamingConfig` and `TextureStreamingStats` types; register `TextureStreamingConfig` once in `Aurora.Metadata` (`RegisterAuroraAssetTypes`) with `CommonPropertyKey` UI metadata and manage `r.TextureStreaming.*` CVars via single-owner symmetric `InitTextureStreamingCvars`/`ShutdownTextureStreamingCvars`.
- [ ] 1.4 Add unit tests for residency keys, layout byte size, and config defaults.
- [x] 1.5 Verify existing `FULL` callers compile unchanged and product/revision/usage-variant/device-epoch compatibility is preserved.
- [x] 1.6 Add `DeviceMemoryInfo`/`MemoryBudgetSource` and a low-frequency `Device::QueryMemoryInfo()` to `aurora/rhi/Device.h`, defaulting to `valid = false`.
- [x] 1.7 Implement the query in Vulkan (`VK_EXT_memory_budget`/VMA/heap properties), DX12 (`IDXGIAdapter3::QueryVideoMemoryInfo` local segment with dedicated-memory fallback) and Metal (`recommendedMaxWorkingSetSize`/`currentAllocatedSize` with an iOS fallback).
- [x] 1.8 Add backend tests for valid budget, unsupported query fallback, UMA reporting, and ensure the query is not polled per frame.

## 2. Mesh Texel-Density Inputs

- [ ] 2.0 Confirm the Mesh v6 independent-Skin baseline from `add-skeletal-animation-workflow` is archived/merged; if not, rebase the v7 fields and version bump after it.
- [x] 2.1 Bump `MeshAssetData` to version 7 and add per-`MeshSubMeshData` `uvArea`, `localSurfaceArea` and a validity flag; reject v6 with a recook diagnostic.
- [x] 2.2 Bake the per-submesh areas in `AuroraMeshBuilder`/`MeshAssembler`/`MeshAssetWriter` from the optimized geometry using UV0; keep them deterministic and local-space only.
- [x] 2.3 Cache immutable per-submesh density inputs on the resolved mesh in `SceneAssetSource`; combine with each texture's effective texel area and UV set/hint.
- [ ] 2.4 Implement transform correction: uniform scale exactly, non-uniform via the submesh area-weighted surface normal, conservative finer choice under uncertainty. Do not add per-cluster density in this change.
- [ ] 2.5 Accept an optional extensible shader/material UV-channel or density hint; default to UV0, and fall back with a diagnostic when the hint is absent or invalid.
- [x] 2.6 Implement the bounds fallback and one-time diagnostic for meshes without a valid bake or UV0.
- [ ] 2.7 Add tests: bake values against a reference triangle-area sum, determinism, missing UV0, uniform/non-uniform scale, multiple submeshes sharing a texture, custom UV/density hint, bounds fallback, version rejection.

## 3. Compressed Scene Path (P0)

- [x] 3.1 Replace the narrow `RenderImageFormat` assumptions in `RenderResourceTypes.h` with RHI `PixelFormat` plus block-aware helpers (`GetImageFormatInfo`, `GetImageRowPitch`, `GetImageSlicePitch`).
- [x] 3.2 Update `RenderImageByteSize`, layout validation and `FrameGraphAnalysis` image-copy checks to use block pitch and block-aligned regions.
- [x] 3.3 Update `SceneImageConversion.cpp:ConvertSceneImage` to accept BC7/ASTC products with block-aware sizes and return an explicit unsupported-format error for unsampleable formats.
- [x] 3.4 Update `ResourceUploader::PlanImageChunk` and image creation to use the product format, block row pitch and exposed residency chain.
- [x] 3.5 Add BC7/ASTC `SceneImageConversionTest` and compressed `ResourceUploadTest` block-chunk/readback coverage.
- [x] 3.5b Add a cook-to-runtime end-to-end test: cook a compressed image, load the produced product, and run it through scene conversion.
- [x] 3.6 Verify RGBA8/RGBA16F paths and existing upload budgets/defer reasons are unchanged.

## 4. Image Product v3

- [x] 4.1 Bump `ImageAssetData` from version 2 to 3 and add `streamingPriority`, `alwaysResident`, `mipBias`, `fallbackMip` and `fallbackBytes` (block-aligned pitches derived via `GetImageRowPitch`/`GetImageSlicePitch`).
- [ ] 4.2 Update `AuroraImageBuilder` / `ImageAssetWriter` to emit v3 metadata and block-aligned pitch; choose `fallbackMip` from the configured fallback fraction.
- [ ] 4.3 Reject v2 products at load with an explicit recook-required error; update the existing `CreateTextureFromAsset` path to consume v3.
- [ ] 4.4 Add cook tests: v3 metadata determinism, fallback tail slice validity, non-streamable textures without a fallback.
- [ ] 4.5 Rebuild the image and mesh products used by test projects and confirm the editor on-demand cook path still works.

## 5. Streaming Manager, Residency Backend and Asset Executor (P1)

- [x] 5.1 Define an adaptor-side streaming source interface over pinned product snapshots, exact revisions and `ReadBulk` mip ranges.
- [x] 5.2 Add a prioritized streaming read lane to `AssetExecutor` (reserved capacity, part of `WaitForAll`) plus the core `IStreamingReadScheduler` seam injected by the adaptor; backend tests cover the async path.
- [x] 5.3 Implement `TextureStreamingManager` in `engine/aurora/adaptor/src/renderer/`: desired set, transform-corrected projected density, mip selection, priority, hysteresis and unload margins.
- [x] 5.4 Implement read/upload/resident/creates budgets, LRU eviction with pin/upload/always-resident protection, and release through `ResourceCatalog::Release`.
- [ ] 5.5 Implement always-resident and non-streamable classification (UI/font/icon, size threshold, asset/material hints) and validate invalid hints without failing loads.
- [ ] 5.6 Implement failure handling for missing products, read failures and upload failures with explicit diagnostics and bounded retry.
- [x] 5.7 Integrate the manager with `SceneAssetSource`/`RenderSceneBridge` and project configuration; keep streaming off by default for existing projects.
- [x] 5.8 Expose the statistics snapshot (including density-fallback counts) to the editor debug overlay and add CVars for the main knobs.
- [ ] 5.9 Add tests: desired-mip selection with scale, hysteresis, budget deferral, eviction order, stale-result dropping, pinned-generation reads, header-load non-starvation.
- [x] 5.10 Derive the hard resident cap from the project override, device memory query (`availableBytes * fraction`, clamped) or platform fallback; refresh at startup/device restore/interval and expose source/available bytes in stats.
- [x] 5.11 Define `ITextureResidencyBackend`, `ResidencyRequest`, `ResidencyGranularity { WHOLE_TEXTURE, PAGE }` and the `TextureStreamingManager` seam.
- [x] 5.12 Implement `WholeTextureResidencyBackend` (product read, fallback/full upload, catalog adoption); leave `PAGE` and sparse images to the separate VT change.
- [x] 5.13 Add a fake `PAGE` backend test proving desired-set, priority, budget and catalog behavior are reused unchanged; assert the shipped path never enables `sparseBinding`.

## 6. Staged Fallback (P2 / F1)

- [x] 6.1 Runtime-derive `fallbackMip`/`fallbackBytes` from the full layout and `fallbackFraction`/`minFallbackExtent` config; expose them in `SceneStreamingTextureInfo`.
- [x] 6.2 Support FULL/FALLBACK-only conversion: FULL reads `0..N`; FALLBACK reads `[k, N)`, emits a smaller complete chain (`W>>k`, `H>>k`, `N-k`) and publishes `residency = FALLBACK`. No arbitrary mip ranges.
- [x] 6.3 Backend: key pending/resident state by `(identity, residency)`, store `residentMip = fallbackMip` for FALLBACK, allow FALLBACK and FULL requests independently, and keep FALLBACK on FULL failure.
- [x] 6.4 Policy: fallback-first delivery on first visibility, upgrade to FULL after fallback, keep FULL when desired drops to FALLBACK, account in-flight `pendingBytes` and full upgrade peak (`delta = requestCost`) via two-phase `BudgetReservation`, and enforce `minResidentFrames` via `PlanEvictions`.
- [x] 6.5 `ResourceCatalog::Select` returns the highest compatible resident level (FULL before FALLBACK); `Freeze` resolves external keys through `Select` and exposes selected keys; `Prune` keeps those selected keys.
- [x] 6.6 Material binding resolves image keys by base identity (ignoring residency) against frozen pins; no material payload rewrite and no extra sampler variant for the smaller-image fallback.
- [x] 6.7 Release fallback after FULL is adopted and its pins retire; keep fallback if FULL is deferred or fails.
- [x] 6.8a Add tests: fallback-first publish, fallback image byte/layout, full upgrade, fallback release after full, FULL preferred over FALLBACK, external Freeze/Prune keeps fallback, FULL/FALLBACK-only conversion.
- [x] 6.8b Add a renderer draw-level test proving material images bind the selected FALLBACK version and cannot sample an uninitialized mip.
- [x] 6.9 Add `TextureStreamingStats` fallback/full counts and bytes, fallback hits, upgrade/downgrade and full-defer counters.
- [x] 6.10 (F2) Move `fallbackMip`/`fallbackBytes` into image product v3 and add in-place downgrade (load fallback, then release FULL).

## 7. Platform, Tier and Validation

- [x] 7.1 Validate the image format against device/backend sample support before image creation/upload (explicit unsupported error).
- [ ] 7.2 Document that runtime quality tiers remain bundle-mount selection and that unsupported tiers fail explicitly.
- [ ] 7.3 Add platform-format tests for Vulkan/DX12/Metal capability reporting.

## 8. Documentation

- [x] 8.1 Add `docs/aurora/texture-streaming.md` covering residency levels, density/transform policy, budgets, fallback/upgrade, stats and the deferred sparse/VT path.
- [x] 8.2 Update `docs/features/asset-pipeline.md` and the image/mesh cook documentation for image product v3 and mesh product v7.

## 9. Build and Validation

- [x] 9.1 Reconfigure and build Debug with the new sources (`cmake -S . -B cmake-build-debug` then `cmake --build cmake-build-debug --config Debug --parallel`).
- [x] 9.2 Run the existing core suites: `FrameworkTest`, `EditorCoreTest`, `EditorShellTest`.
- [x] 9.3 Run Aurora suites: `Aurora.ShaderTest`, `Aurora.RHITest`, `Aurora.CoreTest`, `Aurora.AdaptorTest`, `Aurora.CookTest`, `Aurora.PipelineTest`.
- [x] 9.4 Run the new streaming/density/upload/cook tests and record baseline resident bytes, read latency and eviction counts in the change notes.
- [x] 9.5 Verify the streaming-off rollback path still produces correct frames with v3/v7 products.
- [x] 9.6 Verify the memory cap source and fallback on Vulkan/DX12/Metal; record budget/usage/available and the derived cap.
- [x] 9.7 Verify the fake `PAGE` residency backend test passes and the shipped path never enables sparse binding.

## 10. Budget Core Integration & Review Bug Fixes

- [x] 10.1 Define Aurora-owned domain budget pools (`AuroraBudgetNames.h`) and register/unregister `gpu.vram.textures` (prio 10, borrow), `gpu.vram.geometry` (prio 20, borrow), `gpu.vram.lighting`, and `gpu.vram.transient` under `BudgetRootNames::GPU_VRAM` in `RendererRuntime`.
- [x] 10.2 Wire `BudgetRegistry` two-phase `BudgetReservation` in `WholeTextureResidencyBackend`, keeping `FALLBACK` resident until `ConfirmAdopted` (GPU `RESIDENT`) and cancelling reservations cleanly on `NotifyUploadFailed` or teardown.
- [x] 10.3 Fix inverted priority `deficit` formula, account cross-frame `pendingBytes` and full upgrade peak, enforce `minResidentFrames` via `PlanEvictions`, prune stale `states_` entries, and drive `effectiveMipBias` + `reclaimTargetBytes` from `BudgetPressureState` / `ComputeReclaimTarget`.
- [x] 10.4 Wire Mesh LOD pressure bias (`meshLodBias`) in `PreparedScene` and `RendererRuntime` so textures yield VRAM slack first and geometry steps down LOD under overflow or `CRITICAL` pressure.
- [x] 10.5 Fix `RenderSceneBridge` skeletal mesh exclusion, transform local bounds into world space with area-weighted non-uniform scale, send incremental `StreamingTextureSource` deltas, and capture `weak_ptr<Asset<Texture>>` in `SceneAssetSource::DescribeTexture`.
- [x] 10.6 Replace static-library global CVars in `TextureStreamingCvars.cpp` with symmetric ref-counted `Singleton<TextureStreamingCvarState>` ownership, wire periodic `memoryQueryIntervalFrames` refresh to `BudgetCoordinator::UpdateHardwareMemory`, and reflect `TextureStreamingConfig` in `AuroraAssetReflection.cpp`.

## 11. Architectural Root-Cause Refactor (PreparedFrame Projection & Single-Source VRAM Accounting)

- [x] 11.1 Move streaming candidate projection from `RenderSceneBridge` into `RendererRuntime::UpdateTextureStreaming(PreparedFrame)` using frustum-culled views, viewport extents, cached materials, and `RenderResourceMetadata::subMeshDensities`; replace `FramePacket::streaming` with additive `FramePacket::streamingSources`, add `ViewDesc::budgetExempt` (set on `EditorPreviewSessions`), and replace stale revisions per base identity in `WholeTextureResidencyBackend::SetSources`.
- [x] 11.2 Fix `TextureStreamingManager::Update` to execute `plan.evictions` before `plan.requests`, anchor `TextureStreamingPolicy` `projected` to `BudgetRegistry` live occupancy minus `retiringBytes`, defer `BudgetRegistry::Release` on evicted/superseded GPU textures until `ResourceCatalog::Prune` triggers `ConfirmRetired`, and keep streaming textures out of `externalDependencies` prune locks while honoring `desired.residency` in `ResourceCatalog::Select`.
- [x] 11.3 Ref-count Aurora VRAM child pool ownership via `Singleton<AuroraBudgetPoolState>`, expose `RendererInitInfo::streamingConfig`, and unify host wiring via `ConfigureAuroraStreamingHost` across `AuroraModule` and `EditorRendererWindows`.
- [x] 11.4 Add exclusive `END` bounds to `ResidencyLevel` and `MemoryBudgetSource`, fix LP64 `std::max<uint64_t>` typing, and add regression tests for additive multi-bridge sources, eviction-before-request admission, BudgetRegistry retiring occupancy, ref-counted budget pools, and fallback residency selection.
