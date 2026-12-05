## 1. Geometry and ownership

- [x] 1.1 Reuse Core TriangleMesh/Bvh/RayQuery and validate indexed geometry transactionally.
- [x] 1.2 Provide generic exact-version, unculled geometry/material inputs with lazy decoding and frozen ownership.
- [x] 1.3 Cache mesh-local BVHs/staging, update instances incrementally and bound CPU retention/cache work.
- [x] 1.4 Keep GI/Lit semantics in Pipeline and all production sources under their existing owners.

## 2. GI methods and authoring

- [x] 2.1 Implement budgeted software Probe tracing, irradiance/distance integration and Lit composition.
- [x] 2.2 Implement fixed-volume VCT, incremental dirty regions, 4/7 cones and a forced-full reference.
- [x] 2.3 Reuse VCT with the Probe irradiance cache and bounded accepted-frame refresh.
- [x] 2.4 Register validated settings in the existing Environment reflection and preserve disabled defaults.
- [x] 2.5 Export shared shader declarations and verify active Lit bindings for shader targets/variants.

## 3. Incremental state and recovery

- [x] 3.1 Retain GPU geometry, upload changed ranges and repack unchanged mesh blocks through generic copies.
- [x] 3.2 Publish geometry/history/settings changes only after matching accepted submission; recover rejected frames.
- [x] 3.3 Preserve equivalent world geometry across local scales and conservative dirty coverage at large origins.
- [x] 3.4 Retry same-version CPU retention after budget release without changing frozen snapshots or GPU residency.

## 4. Verification and performance

- [x] 4.1 Build affected production libraries/modules/tests and validate source ownership and OpenSpec.
- [x] 4.2 Cover CPU/shader contracts, disabled GI, off-screen bounce, dynamic updates, settings rollback and budget retry.
- [x] 4.3 Run Vulkan/DX12 native scale and incremental/full comparisons with meaningful nonblack references.
- [x] 4.4 Run moved build-side Sponza A/B with independent GI GPU stages, matching controls and recorded uncertainty.
- [x] 4.5 Preserve results and reproducible test commands; remove temporary application power policy.

## 5. Delivery preparation

- [x] 5.1 Consolidate the current design and validation summary; retain raw history under ignored build output.
- [x] 5.2 Prepare one implementation/spec commit with an exact file list, excluding local project assets and unrelated changes.

Performance acceptance is qualified: 16/24 net-GI cases and 98/100 nonzero update/copy stages met the recorded budget; the remainder are inconclusive, not confirmed regressions. See [verification.md](verification.md). Commit and OpenSpec archive still require explicit user confirmation and have not been performed.
