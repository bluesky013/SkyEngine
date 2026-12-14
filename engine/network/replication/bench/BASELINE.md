# Network Replication Benchmark Baseline

Purpose: a stable reference table so future refactors/optimizations can be compared.

Run:

```
cmake --build <build_dir> --target NetworkBenchmark --config Release
output/bin/Release/NetworkBenchmark.exe
```

Config: payload 12 bytes, iterations 2000, Win32 / MSVC / Release (single thread).

## Baseline (recorded 2026-09-25)

### Scale — opaque records, all entities change each tick

| entities | build ms/tick | apply ms/tick |
|---|---|---|
| 100 | 0.0179 | 0.0005 |
| 1000 | 0.1944 | 0.0048 |
| 5000 | 0.9780 | 0.0262 |

### Field delta — 2000 entities, 8 fields x 4 bytes

| changed fields | bytes/tick |
|---|---|
| 1 | 52,008 |
| 2 | 64,008 |
| 4 | 88,008 |
| 8 (full) | 136,008 |

### Dormancy — 2000 unchanged, revision-tracked, client acks each tick

| metric | value |
|---|---|
| build ms/tick | 0.0182 |
| bytes/tick | 8 (header only) |

Revision tracking skips encoding unchanged records: ~0.34 ms/tick (no revision, repair each tick) -> 0.018 ms/tick.

### Split — 2000 entities, all change

| maxMessageBytes | messages/tick | bytes/tick |
|---|---|---|
| 256 | 286 | 70,288 |
| 512 | 143 | 69,144 |
| 1200 | 58 | 68,464 |

### AoI — 2000 entities, cull entities divisible by N

| cullEveryN | culled | bytes/tick |
|---|---|---|
| 2 | 1000 | 34,008 |
| 4 | 500 | 51,008 |
| 8 | 250 | 59,508 |

### Multi-connection — 1000 entities, all change, per tick (shared encode cache)

| connections | no-cache ms/tick | cache ms/tick | speedup |
|---|---|---|---|
| 4 | 0.668 | 0.577 | 1.16x |
| 16 | 3.144 | 2.632 | 1.19x |
| 64 | 12.338 | 10.553 | 1.17x |

### Resume token — HMAC-SHA256

| operation | rate |
|---|---|
| issue | ~1.22 M/s |
| verify | ~1.23 M/s |

## Observations

- Delta + field masking cut bandwidth substantially (1/8 fields changed: 52 KB vs 136 KB full, -62%).
- Revision tracking turns dormancy from a bandwidth-only win into a CPU win (near-zero encode, 0.017 ms/tick).
- The shared encoding cache reduces per-connection encoding from O(C x N) to O(N), but the measured
  end-to-end speedup is only ~1.17x: the **dominant per-connection cost is the gather + sort + delta +
  payload build**, not `Encode`. The next optimization is a per-tick shared *gather* (encode and gather
  once, then per-connection only delta/split/filter), which the cache is a prerequisite for.

## Replication v2 Update (recorded 2026-12-13, Linux / GCC / -O3)

After landing `TickSnapshotFrame` shared gather, 128-bit `RecordKey`, empty-dormancy skip, and selective-ack
`baseSequence` header (12 bytes):

- **Dormancy (2000 unchanged)**: `0.0204 ms/tick`, **`0 bytes/tick`** (down from 8 bytes/tick header-only).
- **Multi-connection (1000 entities, all change, per tick, no AoI culling)**:
  - 4 connections: `0.610 ms` (no-cache) -> `0.499 ms` (cache) -> **`0.430 ms` (shared gather, 1.42x)**
  - 16 connections: `2.497 ms` (no-cache) -> `1.965 ms` (cache) -> **`1.549 ms` (shared gather, 1.61x)**
  - 64 connections: `9.858 ms` (no-cache) -> `7.935 ms` (cache) -> **`6.183 ms` (shared gather, 1.59x)**
- **Resume token v2 (256-bit `ResumeKeyRing`, 69B)**: `~1.00 M/s` issue, `~1.01 M/s` verify.

## Phase 4A Async & Parallel Replication Update (recorded 2026-12-15, Linux / GCC / -O3)

After landing immutable shared `NetByteBlob` across `EncodedRecordCache` / `ConnectionState` / `PendingSnapshot`,
sharded `NetBufferPool`, per-lane `NetworkHost` inbound queues, and optional `sky::ThreadPool` parallel Stage 2
in `ReplicationHost::SetWorkerPool(...)`:

- **Scale (opaque, all change)**: 100 entities `0.0204 ms`, 1000 entities `0.1507 ms`, 5000 entities `0.8172 ms`.
- **Dormancy (2000 unchanged)**: `0.0174 ms/tick`, `0 bytes/tick`.
- **Multi-connection (1000 entities, all change, per tick, no AoI culling)**:

| connections | no-cache ms | cache ms | shared-1T ms | parallel-4T ms | total speedup (vs no-cache) | parallel speedup (4T vs 1T) |
|---|---|---|---|---|---|---|
| 4 | 0.687 | 0.548 | 0.455 | **0.322** | 2.13x | 1.41x |
| 16 | 3.047 | 2.029 | 1.655 | **0.813** | 3.75x | 2.04x |
| 64 | 12.470 | 8.009 | 6.124 | **2.452** | 5.08x | 2.50x |
| 128 | 24.529 | 15.843 | 12.245 | **4.382** | 5.60x | 2.79x |

- **LZ4 optional snapshot compression (500 entities x 64B semi-repetitive state)**:
  - Raw: `43,012 B` (`0.132 ms`) -> Compressed: **`6,358 B`** (`0.148 ms`), **`6.77x` ratio** (+`0.016 ms` CPU).
- **Resume token v2 (256-bit `ResumeKeyRing`, 69B)**: `~1.05 M/s` issue, `~1.06 M/s` verify.



