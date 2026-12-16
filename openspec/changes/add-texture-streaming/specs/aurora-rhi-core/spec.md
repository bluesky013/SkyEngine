## ADDED Requirements

### Requirement: Device exposes a low-frequency memory budget query

`Device` SHALL expose a memory budget query returning `DeviceMemoryInfo { valid, budgetBytes, usageBytes, availableBytes, isUnifiedMemory, source }`. Backends SHALL fill it from native sources: Vulkan `VK_EXT_memory_budget` when available, otherwise VMA heap budgets / `VkPhysicalDeviceMemoryProperties` plus current allocation usage; DX12 `IDXGIAdapter3::QueryVideoMemoryInfo(DXGI_MEMORY_SEGMENT_GROUP_LOCAL)` with `DXGI_ADAPTER_DESC1::DedicatedVideoMemory` as fallback; Metal `recommendedMaxWorkingSetSize`/`currentAllocatedSize` where available, with an iOS fallback (`os_proc_available_memory()` or a conservative system-memory fraction). An unsupported or failed query SHALL return `valid = false` and SHALL NOT fail device initialization. The query SHALL NOT stall the GPU and SHALL be intended for startup, device restore and low-frequency refresh, not per-frame polling.

#### Scenario: Vulkan budget source

- **WHEN** the Vulkan device supports a memory-budget extension or has VMA heap budgets
- **THEN** `QueryMemoryInfo` reports valid budget/usage/available values and the source

#### Scenario: DX12 budget source

- **WHEN** the DX12 adapter exposes `QueryVideoMemoryInfo` for the local segment
- **THEN** the query reports the local budget, current usage and available bytes

#### Scenario: Metal budget source

- **WHEN** the Metal device exposes a recommended working-set size
- **THEN** the query reports the working-set budget, current allocation and available bytes

#### Scenario: Unsupported query

- **WHEN** the backend cannot provide a budget
- **THEN** the query returns `valid = false` with a source indicating the fallback, and device initialization still succeeds

#### Scenario: Unified memory is reported

- **WHEN** the device uses unified memory
- **THEN** `isUnifiedMemory` is true so the streamer can choose a lower resident fraction

#### Scenario: Low-frequency use

- **WHEN** the streamer needs the cap
- **THEN** it queries at startup/restore or a configured interval and reuses the last valid snapshot rather than querying every frame

### Requirement: Sparse binding is not enabled by this change

`DeviceFeature::sparseBinding` SHALL remain false and no sparse image descriptor or sparse creation path SHALL be added by this change. Sparse image creation, binding and page residency are reserved for the separate virtual-texturing change.

#### Scenario: Sparse remains unavailable

- **WHEN** any backend reports features after this change
- **THEN** `sparseBinding` is false and no sparse image path is callable

#### Scenario: VT change owns the flip

- **WHEN** virtual texturing is implemented
- **THEN** that separate change enables the feature and adds the native sparse path rather than relying on this change
