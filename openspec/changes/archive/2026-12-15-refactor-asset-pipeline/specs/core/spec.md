## ADDED Requirements

### Requirement: Checked thread-safe file size and range reads
`IFile` SHALL expose `bool GetSize(uint64_t &outSize) const` and `FileReadResult ReadRange(uint64_t offset, uint64_t size, uint8_t *out) const` returning explicit `FileReadError` (`None`, `NotFound`, `OutOfRange`, `ShortRead`, `Corrupt`, `IOError`, `END`) and actual bytes read. Implementations on Native (Win32 `FILE_FLAG_OVERLAPPED` with per-call event / POSIX `pread`), Android (`AAsset_openFileDescriptor64` + `pread64`), HarmonyOS (`OH_ResourceManager_GetRawFileDescriptor64` + `pread64`), and `PackageFile` SHALL support concurrent positional reads without mutating shared seek cursors and SHALL guard against signed offset overflow and resource handle leaks.

#### Scenario: Concurrent positional reads on a shared file handle
- **WHEN** multiple worker threads invoke `IFile::ReadRange` concurrently at disjoint offsets on the same `IFile`
- **THEN** each call returns exact bytes for its requested range without interfering with other threads

#### Scenario: Out-of-range read returns explicit error
- **WHEN** a caller calls `ReadRange(offset, size, out)` with `offset + size` exceeding file size
- **THEN** `ReadRange` returns `FileReadError::OutOfRange` without reading out of bounds

### Requirement: Unified logical path canonicalization and consistent FilePath hashing
`core` SHALL provide `NormalizeLogicalPath(std::string_view raw, std::string &out, bool allowEmpty = false)` that normalizes separators to `/`, collapses duplicate slashes and leading `./`, and rejects `..` traversal, absolute paths, and `:` prefixes. `FilePath::HashValue()` SHALL hash the normalized path string so equal `FilePath` values always produce equal hashes. `FileTransaction` SHALL retry `EINTR` on atomic POSIX writes and flush parent directories (`FlushDirectory`).

#### Scenario: Path traversal and absolute paths are rejected
- **WHEN** `NormalizeLogicalPath` receives `"../secret"`, `"/abs/path"`, or `"C:/foo"`
- **THEN** it returns `false` without mutating caller state

## MODIFIED Requirements

### Requirement: PackageFileSystem implements the existing read interface
`PackageFileSystem` SHALL implement `IFileSystem` and `PackageFile` SHALL implement `IFile`, including positional `GetSize` and `ReadRange` backed by the underlying volume `IFile`.

#### Scenario: PackageFile supports concurrent positional reads
- **WHEN** multiple threads call `PackageFile::ReadRange` on files within a mounted `.pkg` volume
- **THEN** each read translates the entry offset against the volume `IFile::ReadRange` without shared seek state

### Requirement: Sub-path views and unique identity
`PackageFileSystem::CreateSubSystem` SHALL return scoped sub-views with unique identity paths suitable for mounting binary `product.idx` and product bundles inside packages.

#### Scenario: Scoped sub-view mounts bundle product.idx
- **WHEN** a caller creates a sub-system for `"products/common"` inside a `PackageFileSystem`
- **THEN** `OpenFile("product.idx")` resolves only the `products/common/product.idx` entry within that scope

### Requirement: Multi-volume packages are discovered and mounted together
`PackageFileSystem` SHALL discover and mount all companion volume files referenced by the package metadata, and SHALL validate each physical volume's `IFile::GetSize()` against both its metadata `expectedSize` and `tocOffset + tocSize` before accepting the mount.

#### Scenario: Truncated or trailing-corrupt volume is rejected on mount
- **WHEN** a `.pkg` volume file is truncated or shorter than its declared `expectedSize` or `tocOffset + tocSize`
- **THEN** `PackageFileSystem` fails to mount and rejects reads from the corrupt package
