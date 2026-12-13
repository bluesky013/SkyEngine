## Why

Shipped builds currently deploy `configs/`、`products/<bundle>/`、`products/shaders/` 等大量零散文件（桌面在可执行文件旁、Android 在 APK assets、Apple 在 `.app` 内）。文件数量多、易被随意改动/替换，也不方便分发和完整性校验。引擎里已有 `PackageFileSystem` 空壳与 `PackageAssetBundle` 的 `IsPacked` 标记，但没有任何容器格式或运行时实现（`engine/core/include/core/file/FileSystem.h:234-240`、`docs/features/asset-pipeline.md:187`）。

本 change 增加一种 **pkg 打包模式**：把发布用零散文件打入 `.pkg`，并在运行时以**只读**文件系统后端挂载，尽量不改现有文件读取接口。卷大小**可配置**（例如每 500MB 一个），打包时按确定顺序切成多个 `.pkg` 卷，运行时自动挂载全部卷。

## What Changes

- **新增只读 `.pkg` 容器**：magic/version + TOC（规范化相对路径、offset、size、压缩方法、校验和、对齐），首版 store-only（不压缩），条目顺序确定、可复现。
- **可配置分卷**：导出预设新增 `assetPackagingVolumeBytes`（0=单卷；如 500MB 一档）。打包按规范路径确定顺序贪心装箱，**单个文件不跨卷**（超过上限的文件独占一卷）。
- **发现入口 `resource.meta` + 分卷**：bundle 根写 `resource.meta`（JSON：formatVersion/packageId/volumeCount/卷文件名与大小），卷名固定为 `resource001.pkg`、`resource002.pkg`…；每卷头记录 `packageId/volumeIndex/volumeCount`。运行时先读 `resource.meta`，再打开全部卷（不依赖目录枚举，适配 Android assets）。
- **shader cache 独立成组（C）**：预设新增 `shaderCachePackaging`（`embedded` 默认 / `separate`）。`separate` 时 `products/shaders/` 单独打包为 `shader.meta` + `shaderNNN.pkg`，资产卷只含 `configs/` + 非 shader 的 `products/`；运行时同时挂载两组，逻辑路径仍是 `products/shaders/...`。
- **实现现有 `PackageFileSystem` 空壳 + `PackageFile`**：`OpenFile`/`FileExist`/`CreateSubSystem`/`GetPath`，`CreateOrOpenFile` 返回 null、`IsReadOnly()==true`；`PackageFile::ReadData/ReadAsArchive/ReadBin/ReadString` 从容器切片读取。
- **运行时挂载**：`Platform::GetBundleFileSystem()` 检测 bundle 根下的 `.pkg`，返回 `PackageFileSystem`（或 `MultiFileSystem{pkg, native}` 以支持覆盖）；桌面 `GameApplication` 改为从 bundle FS 挂载 products（当前从 `workFs` 挂载）。`MultiFileSystem` 补 `CreateSubSystem`/`GetPath`，保证现有 `MountProductBundles`/shader 路径不变。
- **打包模式**：`python/package_project.py` 在 staging 之后把 `configs/` + `products/` 打成单个 `.pkg`（`stage-runtime`、Android、Apple 收集路径）；导出预设新增 `assetPackaging: "loose" | "pkg"`（**不复用**已表示动态/静态模块的 `packing`）。
- **只读边界**：pkg 只用于运行时读取；`ShaderCacheStore`/`AssetManager::PublishProducts` 等写入路径继续使用可写原生 FS；开发模式（`--project`、`SKY_DEVELOP`）保持零散文件与按需编译。
- **明确不做（首版）**：压缩、mmap/零拷贝、目录枚举、pkg 内写入、从 pkg 做编辑/authoring、逐 bundle 独立 pkg（分卷是“按大小”而非“按 bundle”）。

## Capabilities

### New Capabilities
- `asset-pkg-filesystem`: 只读 `.pkg` 容器格式与 `IFileSystem` 后端（TOC/校验/切片读取/子路径视图），以及运行时在 bundle 根发现并挂载**资源组与 shader cache 组**（各自单卷或多卷）的行为。
- `asset-pkg-packaging`: 打包模式：把发布用零散运行文件聚合为 `.pkg`，按可配置字节上限**确定性分卷**（单文件不跨卷），并可把 shader cache 拆成独立组，CLI/preset 驱动、确定性输出。

### Modified Capabilities
- `asset-packaging`: 现有“cooked bundles 放到平台运行时位置 + `products/bundles.json`”的要求扩展出 pkg 形态：产物可以是单个 `.pkg`，运行时挂载的是容器内的同一逻辑布局。
- `export-preset`: 新增 `assetPackaging`（`loose`/`pkg`）、`assetPackagingVolumeBytes`（0=单卷）与 `shaderCachePackaging`（`embedded`/`separate`）字段，要求 manifest、C++ 反射与 CLI 校验保持一致，且不改动既有字段的磁盘格式。

## Impact

- **core**：`engine/core/include/core/file/FileSystem.h`（实现 `PackageFileSystem` 空壳）、`engine/core/src/file/*`（新 `PackageFile`/TOC 解析）、`MultiFileSystem`（`CreateSubSystem`/`GetPath`）
- **framework/platform**：`PlatformBase::GetBundleFileSystem` 与 Win32/Linux/macOS/iOS/Android 平台实现（从卷 0 读取 `volumeCount`，发现并挂载全部卷）；`GameApplication` 桌面挂载源改为 bundle FS；`AssetProductBundle`（`PackageAssetBundle` 可用于 pkg 后端）
- **打包工具**：`python/package_project.py`（`stage-runtime`/Android/Apple 收集后打包，清理旧 pkg）、`configs/export_preset.schema.json`、`engine/templates/game/export_presets.json`、`engine/templates/game/native/CMakeLists.txt`（开发/发布分支）
- **测试/文档**：新增 pkg 读写/挂载测试；更新 `docs/features/asset-pipeline.md`、`docs/features/game-project-build.md`
- **平台风险**：Android APK 可能压缩 `.pkg`，需 `noCompress` 或整包读入内存；现有 `AndroidBundleFileSystem` 缺少 `GetPath` 导致索引缓存键冲突，pkg 实现必须提供唯一 `GetPath`
