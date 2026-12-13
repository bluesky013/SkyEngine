# UUID v5 verification - 2026-12-02

## Implementation

`Uuid::CreateNameV5(namespace, name)` is additive in the existing Core target. It uses canonical namespace
octets, exact name bytes and fixed-size local SHA-1 state. Existing v4/seeded creation, storage, parser and
formatter implementations are unchanged. No dependency or target was added. Text encoding and name
canonicalization remain caller responsibilities; empty names and nil namespaces are valid.

## Build and functional checks

| Check | Result |
|---|---|
| `cmake -S . -B cmake-build-debug` | Passed using the existing VS 2022 cache |
| `cmake --build cmake-build-debug --config Debug --parallel --target Core CoreTest` | Passed; existing SFMT/gtest missing-PDB linker warnings only |
| `CoreTest.exe --gtest_filter=UuidV5Test.*:UtilTest.*` | 14 passed: 7 new v5 tests and 7 existing utility tests |
| `python python/tests/test_cmake_source_ownership.py` | 26 passed in normal toolchain environment |
| `python projects/CityLab/tests/native_baseline.py` | Passed: 9 GLBs, 63 actors, 503,308 triangles, 54,561,508 source GLB bytes |
| Strict OpenSpec validation | Both `add-core-uuid-v5` and updated `add-native-pcg-city` passed |
| clang-format dry-run, new-file ASCII, relative links and whitespace/diff checks | Passed |

The first source-ownership run in the restricted environment failed all compiler-discovery probes with
`No CMAKE_CXX_COMPILER could be found`. Rerunning outside that restriction passed; no test or build rule
was changed to bypass the failure. Build/test logs are ignored local artifacts under
`projects/CityLab/artifacts/uuid-v5-{build,tests,source-ownership}.log`; gtest XML is `uuid-v5-tests.xml`.

## Vector coverage and limits

- RFC 9562 Appendix A.4 DNS vector, plus independently generated Python `uuid`/`hashlib` values.
- Namespace-inclusive SHA-1 padding/block transitions, multiple blocks and a one-million-byte name.
- Empty/default views, nil namespaces, embedded NUL, sliced views, all 256 byte values and UTF-8 names.
- Case and composed/decomposed Unicode stay distinct; version/variant bits and text round-trip are checked.
- Repeated/interleaved calls and unchanged seeded UUID calls; City World, mesh, actor and collision names.

The length guard is reviewed before arithmetic and input reads. Its multi-exabyte limit is not exercised
by constructing an invalid oversized string_view. Tests ran on Windows x64 Debug; other platforms have
not been executed. The one-million-byte case is a functional test, not a production performance benchmark.
No renderer/shader/geometry generation changes were made or native street performance claimed.

## Architecture follow-up

Native City design/tasks now consume the Core v5 API. SHA-256/Network ownership remains a separate
pending prerequisite; native City production targets and generation integration are still pending.

## Commit preparation

The UUID-v5 requirement is synchronized to `openspec/specs/core/spec.md` (one requirement, six scenarios).
Implementation, tests, main spec and this change's six artifacts form the Core-only commit scope. City
design/project changes remain separate. All five tasks are complete; the user approved archive, commit and
push to `origin/dev_refactor_rhi` on 2026-12-02.
