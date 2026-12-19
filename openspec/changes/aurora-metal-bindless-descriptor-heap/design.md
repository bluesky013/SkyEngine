> Status (2026-12-18): **Debt record** (unimplemented, unscheduled). Design stub preserving architectural boundaries for future Metal/Vulkan tier2 bindless work; do not treat as approved for implementation until a fresh capability probe and model review against the current pinned Slang toolchain are completed.

# Design Stub: aurora-metal-bindless-descriptor-heap (Debt Record)

## Context

`aurora/rhi/DescriptorHeap.h` currently models tier2 bindless as an index-based heap (`VK_EXT_descriptor_heap` / DX12 SM6.6 `ResourceDescriptorHeap[]`). DX12 implements tier2; Vulkan (`VK_EXT_descriptor_heap`) and Metal (`feature.descriptorHeap = false`) do not.

Slang compiles Metal bindless via pointer/address-based `DescriptorHandle<T>` (`device T*` / `uint64_t` handle table) rather than argument-buffer `[[id]]` indexing. Bridging both models requires reconciling RHI tier2 contracts before implementing Metal or Vulkan backends.

## Pending Architectural Decisions (Require Probe Before Scheduling)

1. **Unified tier2 RHI abstraction**: Decide whether `DescriptorHeap` extends to support both index-based (DX12 / Vulkan `VK_EXT_descriptor_heap`) and address/handle-based (Metal `DescriptorHandle<T>`) models, or exposes a shared logical bindless handle contract lowered per backend.
2. **Metal residency and frame retirement**: Define `useResource:` / `useHeap:` residency tracking integrated with `DeviceFrameLease` retirement so handle tables never reference retired buffers/images.
3. **First production consumer & Slang probe**: Re-verify Slang `DescriptorHandle<T>` emit and uniform-array codegen on the current pinned Slang version with a concrete material/scene consumer before expanding detailed specs or scheduling implementation.

## Non-Goals (While Debt Record)

- Modifying current tier1 `ResourceGroup`, `ShaderParameterUpdate`, or production FrameGraph binding paths.
- Treating historical 2026-10-11 Slang version notes as current toolchain guarantees.
