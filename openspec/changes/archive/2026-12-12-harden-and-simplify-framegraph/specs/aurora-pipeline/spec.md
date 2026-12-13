## ADDED Requirements

### Requirement: Multi-submesh TSAA overlay depth matching

`SceneRenderFeature`'s `scene.tsaa.overlay.depth` pass SHALL match depth-only `"shadow"` draws to visible temporal opaque draws by full entity and submesh/draw identity so entities with multiple submeshes render every submesh into stable overlay depth instead of dropping submeshes after the first.

#### Scenario: Multi-submesh entity in TSAA overlay depth
- **WHEN** a visible entity has multiple submeshes with distinct geometry and materials during TSAA + highlight rendering
- **THEN** `scene.tsaa.overlay.depth` renders every submesh's corresponding depth-only draw rather than duplicating submesh 0

## REMOVED Requirements

### Requirement: RenderViewport 三阶段生命周期契约
**Reason**: Zero production callers remain; all production window and offscreen output acquisition is owned by `FrameScheduler` and `DeviceFrameContext` leases.
**Migration**: Use `FrameScheduler` and `DeviceFrameContext` lease output import for window surfaces; direct RHI tests use `SwapChain` and standalone `DirectFrameContext` directly.

### Requirement: ClientViewport 持有 SwapChain 与 per-image sema
**Reason**: Zero production callers remain and `ClientViewport` duplicated swapchain/semaphore ring state with known resize/indexing defects outside `FrameScheduler`.
**Migration**: Use `FrameScheduler` for swapchain lifecycle and semaphore synchronization.

### Requirement: SwapChainStatus 自查与重建
**Reason**: Superseded by `FrameScheduler`'s native swapchain acquire/recreate/resize handling.
**Migration**: Rely on `FrameScheduler` acquire/present status handling.

### Requirement: 各后端 present 映射
**Reason**: `ClientViewport` is retired; backend-agnostic present mapping is covered directly by `SwapChain` and `FrameScheduler`.
**Migration**: Test and consume backend present semantics through `SwapChain` and `FrameScheduler`.
