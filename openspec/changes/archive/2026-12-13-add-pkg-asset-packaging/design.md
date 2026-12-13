## Context

当前运行时资产布局是**零散文件**：

- 桌面：可执行文件旁 `configs/`、`products/<bundle>/`、`products/shaders/`；`GameApplication` 从 `workFs`（bundle 目录）挂载（`engine/framework/src/application/GameApplication.cpp:117-124`）。
- Android：APK `assets/` 下同名布局，经 `AndroidBundleFileSystem` 只读读取。
- Apple：`.app` 内同名布局。

文件抽象很小且以读为主（`engine/core/include/core/file/FileSystem.h:78-195`）：`IFile::ReadData(offset,size,out)`、`ReadAsArchive`、`ReadBin/ReadString`、`GetPath`；**没有 size/seek/tell**，没有 mmap；`MemoryFile`/`RawBufferView` 是空壳。`MultiFileSystem` 只实现 `FileExist/OpenFile/CreateOrOpenFile/IsReadOnly`，**未实现 `CreateSubSystem`/`GetPath`**（`engine/core/src/file/MultiFileSystem.cpp`）。`PackageFileSystem` 只是空壳声明（`FileSystem.h:234-240`），`PackageAssetBundle::IsPacked` 只返回 true 但仍开目录（`AssetProductBundle.h:55-73`）。

打包侧：`package_project.py` 以 `stage_configs` + `stage_bundles` 把零散文件放到平台运行时位置；`products/bundles.json` 是 bundle 选择清单，`product.index` 是路径→UUID，shader 走 `products/shaders/<target>/index.bin` + blobs。外层 `.zip`（Apple）只是分发压缩包，不是运行时容器。压缩只有 LZ4（Framework `CompressionManager`，Core 不可用）。

约束：读取接口尽量不动；首版只读；开发模式（`--project`、按需编译）必须保持零散文件。

## Goals / Non-Goals

**Goals:**
- 发布构建把 `configs/ + products/` 聚合为 `.pkg`，支持按可配置字节上限分成多个卷（例如每 500MB 一卷），运行时只读挂载全部卷，逻辑路径/索引/UUID 寻址完全不变。
- 现有读取调用方（`MountProductBundles`、`OpenGameConfig`、`AssetIndexFile`、`ShaderFileSystem`/`ShaderCacheStore`）无需改动。
- 导出预设可选 `assetPackaging: loose | pkg`；pkg 输出确定性、可复现、原子替换。
- 明确只读边界与失败语义。

**Non-Goals:**
- 压缩（首版 store-only；预留压缩方法字段）、mmap/零拷贝。
- pkg 内写入、目录枚举、从 pkg 做编辑/authoring/cook。
- 逐 bundle 独立 pkg（分卷按大小，不按 bundle）。
- 改造 `IFile` 接口（不加 size/seek）。

## Decisions

### 决策 1：单根 `.pkg`，保持现有逻辑布局

一组 `resource.meta` + `resourceNNN.pkg` 放在 bundle 根（桌面可执行目录/`.app` 内；Android `assets/` 下），内部保留：

```
configs/...
products/bundles.json
products/asset-roots.json
products/<bundle>/product.index
products/<bundle>/<xx>/<uuid>.bin
products/shaders/distribution.json
products/shaders/<target>/index.bin
products/shaders/<target>/blobs/<hex>.bin
```

**Why:** `AssetManager`/`HashedAssetBundle`/`ShaderFileSystem` 全部按逻辑路径 + `product.index` 工作，容器只替换“根文件系统”，无需改任何寻址逻辑。

**Alternatives:** 逐 bundle pkg（`<bundle>.pkg`）→ 多容器/多挂载点，首版复杂度高；configs 留在 pkg 外 → 发布包不完整、易被改。

### 决策 1b：可配置分卷（如每 500MB 一卷），单文件不跨卷

导出预设新增 `assetPackagingVolumeBytes`：`0` 表示单卷；正整数表示每卷的**文件大小上限**。打包时：

- 条目按规范相对路径排序，贪心装入当前卷；加入后若超过上限则开新卷。
- **单个条目永不跨卷**；若某条目自身超过上限，它独占一卷（该卷允许超过上限，日志告警）。
- 卷名固定：`resource001.pkg`、`resource002.pkg`…（三位零填充，从 001 开始）。
- 每卷是独立可读容器，卷头含 `packageId`（由逻辑包名派生）、`volumeIndex`（1-based）、`volumeCount`；同一包的所有卷 `packageId/version` 必须一致。
- 旁路元数据 `resource.meta`（JSON）与卷放在同一根：
  ```json
  { "formatVersion": 1, "packageId": "…", "volumeCount": 2,
    "volumes": [ { "file": "resource001.pkg", "size": 524288000 },
                 { "file": "resource002.pkg", "size": 12345678 } ] }
  ```
  它是运行时**唯一的发现入口**（固定路径、无需目录枚举，Android assets 可读）。
- 体积上限把 header+TOC 计入；TOC 放在数据之后或用可预先计算的大小，保证确定性装箱。

**Why:** 用户需要按大小切分（500MB 一档）以便分发/更新/平台限制；以“文件为最小单位”切分避免跨卷读取，保持 `PackageFile` 的切片模型不变。

**Alternatives:** 跨卷流式切分 → `PackageFile` 需跨文件拼接、随机读复杂；按 bundle 切分 → 不满足“按大小”诉求，且 bundle 大小不可控。

运行时挂载：平台先读 bundle 根的 `resource.meta` / `shader.meta`，通过 `PackageFileSystem::Create` 打开所有分组与卷并构建**单一 O(1) 合并索引**（核对 `formatVersion`/`packageId`/`volumeIndex`/`volumeCount`/`size` 及跨卷路径唯一性）；`resource.meta` 保持为少量 loose 文件（或 Android assets 中的固定 asset），不放进卷内。

### 决策 1c：shader cache 独立成组（C）

预设新增 `shaderCachePackaging`：

- `embedded`（默认）：保持当前行为，`products/shaders/` 和其它 `products/` 一起进资源卷。
- `separate`：`products/shaders/` 单独打包为 `shader.meta` + `shaderNNN.pkg`；资源卷（`resource.meta` + `resourceNNN.pkg`）只含 `configs/` 与除 `products/shaders/` 外的 `products/`。

两组共享 `assetPackagingVolumeBytes` 上限；每组各自分卷（0=该组单卷），组内单文件不跨卷。两组 `packageId` 由逻辑包名加组名派生（`<name>:resource` / `<name>:shader`），不要求跨组一致。

运行时同时读 `resource.meta` 与 `shader.meta`（存在则挂载），由 `PackageFileSystem::Create` 合并为一张 O(1) 索引表；逻辑路径不变，`ShaderFileSystem` 仍通过 `CreateSubSystem("products/shaders")` 找到 shader 组。shader cache 因此可以独立更新/单独分发，而无需重打资源卷。

**Why:** shader cache 体积/更新频率与资源不同；独立成组便于热更新、按需分发和分卷控制。

**Alternatives:** 全部 embedded（当前）→ 更新 shader 必须重打资源卷；元数据副本放进资源卷 → 无法独立替换。

### 决策 2：store-only 容器 + TOC + 校验和，预留压缩字段

48 字节卷头含：`magic[8]("SKYPGK1\0")`、`version(u32)`、`packageId(u64)`、`volumeIndex(u32)`、`volumeCount(u32)`、`entryCount(u32)`、`tocOffset(u64)`、`tocSize(u32)`、`tocCrc32(u32)`。运行时单次读取整块 TOC 并校验 `tocCrc32` 与边界，避免按条目多次打开卷文件并拦截截断/损坏。

TOC 每条目记录：规范化相对路径、offset、size、uncompressedSize、compressionMethod、CRC32 校验和、alignment。

**Why:** 读取接口无 size/seek，`PackageFile` 必须从 TOC 拿大小；Core 不能用 Framework 的 `CompressionManager`；store-only 可保证任意 offset 随机读、无需解压整包。校验和用于检测损坏/截断。首版不压缩，避免与已压缩 product payload 二次压缩。

**Alternatives:** zip/miniz → 引入 Core 依赖与随机访问 inflate 复杂度；LZ4 整包 → 违背按条目随机读；压缩延后为可选字段。

### 决策 3：实现现有 `PackageFileSystem` 空壳 + `PackageFile`，不改 `IFile`

- `PackageFileSystem : IFileSystem`：`FileExist`、`OpenFile`、`CreateSubSystem(prefix,false)`（带前缀视图）、`GetPath()`（唯一容器身份 + 前缀）、`IsReadOnly()==true`；`CreateOrOpenFile`/`MakeDir`/`RemoveFile`/写事务返回 Unsupported/null。
- `PackageFile : IFile`：持有容器 + `[offset,size)`；`ReadData` 做范围检查后读切片；`ReadAsArchive` 用切片 streambuf（不整包复制）；`AppendData`/`WriteAsArchive` 返回失败/空；`GetPath` 返回逻辑路径。

**Why:** 现有调用方只依赖 `IFileSystem`/`IFile` 这几个方法；实现空壳即可零改动接入。

**Alternatives:** 新 `IPackageReader` 并行抽象 → 调用方要改；继承 `MemoryFile` → 仍在空壳状态且需整包入内存。

### 决策 4：容器来源用 `FileSystemPtr + path`，而非原生路径

`PackageFileSystem` 构造接受一个可读 `FileSystemPtr` 与 pkg 逻辑路径，内部通过该 FS 做 positional `ReadData`。

**Why:** Android 的 pkg 位于 APK assets，不是原生文件；这样同一实现覆盖桌面与 Android。

### 决策 5：`Platform::GetBundleFileSystem()` 负责检测并返回 pkg 后端

- 若 bundle 根存在 `resource.meta` 和/或 `shader.meta` → 按各自 `volumes` 构建卷组并把它们组合为 `MultiFileSystem`（都缺失时回退原生 FS）；
- 若需要 loose 覆盖 → `MultiFileSystem{pkg, native}`，因此需补 `MultiFileSystem::CreateSubSystem`/`GetPath`（否则 `MountProductBundles` 的 `CreateSubSystem` 返回 null）。
- 桌面 `GameApplication` 改为从 `Platform::GetBundleFileSystem()` 挂载 products；`--project` 路径不变。`MountProductBundles` 对只读根使用 `PackageAssetBundle`，对可写原生目录使用 `HashedAssetBundle`（后者构造参数改为 `FileSystemPtr`，避免把 pkg 下转型成 `NativeFileSystem`）。

**Why:** 这是运行时唯一“根 FS”入口（`PlatformBase::GetBundleFileSystem`），所有 config/shader/product 查找都从它派生。`PackageFileSystem::GetPath` 必须唯一，否则 `AssetIndexFileCache` 键冲突（`AssetIndexFile.cpp:176-182`）。

### 决策 6：打包由导出预设 `assetPackaging` 驱动，发布模式才打包

- 新预设字段 `assetPackaging: "loose" | "pkg"` 与 `shaderCachePackaging: "embedded" | "separate"`（**不复用** `packing`，后者表示 dynamic/static 模块）。
- 在 `stage-runtime`、Android staging、Apple 收集之后（非 development）执行 `pack_runtime`：按确定顺序遍历 `configs/` + `products/`，按 `assetPackagingVolumeBytes` 切卷，写完全部临时卷后统一原子替换为 `resourceNNN.pkg`，最后原子写 `resource.meta`（先删旧 meta，保证“没有 meta 就绝不挂半包”），并删除旧卷/零散目录（保留 launcher、模块库）。
- development / `--project` 不打包，保持零散文件与 shader 源码。
- `products/bundles.json`、`asset-roots.json` 留在 pkg 内，现有挂载/审计逻辑不变；`AssetTool --audit-products` 在打包前运行。

**Why:** 打包只是发布产物形态变化，不改变 cook/stage/索引语义，且可复用现有 staging 流程。

### 决策 7：平台差异与 Android 处理

**容器格式、分卷、`resource.meta` 与打包逻辑平台无关**；平台只影响三处：

1. staging 目的地：桌面可执行目录 / macOS `Contents/Resources` / iOS app 根 / Android `assets/` / HarmonyOS `resources/rawfile/`。
2. 运行时入口：原生目录 vs Android `AssetManager`（均通过固定路径 `resource.meta` 发现，避免目录枚举）。
3. Android APK 压缩：`assets/` 中的 `resourceNNN.pkg` 会被 AAPT2 压缩，`AAsset_seek64` 随机读不可靠 → Gradle 必须对 `resource*.pkg`（及 `resource.meta`）配置 `noCompress`；无法配置时只能整卷读入内存（500MB 不现实，需明确报错/降级）。

**不要把 pkg 放到 Android 原生库目录**（`lib/<abi>/`）：该目录只接受 `.so`，并受 `extractNativeLibs`/ABI 拆分影响，任意 `.pkg` 不可靠。统一放 `assets/`。

> 分发备注：单卷 500MB 在 Google Play 基础 APK（150MB）下需要 App Bundle/Asset Delivery/OBB；本 change 只负责生成 `resourceNNN.pkg`，分发策略另议。

## Risks / Trade-offs

- **Core/Framework 压缩分层** → 首版不压缩；未来按条目 LZ4 需在 Core 引入解压回调或依赖。
- **Android AAPT 压缩破坏随机访问** → `noCompress`；否则整包读入内存。
- **`MultiFileSystem` 缺 `CreateSubSystem`/`GetPath`** → 必须补，否则 pkg+native 组合会破坏 `MountProductBundles`/shader 根。
- **缓存键冲突** → `PackageFileSystem::GetPath` 必须含容器身份+前缀；顺带修复 `AndroidBundleFileSystem` 未覆盖 `GetPath`。
- **重复挂载 loose 与 pkg** → 只挂一个来源；否则 `product.index` 路径→UUID 可能冲突（`AssetManager` 已拒绝不同 UUID）。
- **写入路径误用只读 FS** → `ShaderCacheStore`/`PublishProducts` 只用可写原生 FS；pkg 仅作读根。
- **大 pkg 内存/启动开销** → 切片读取避免整包复制；TOC 常驻内存，条目数需可控。
- **确定性** → TOC 条目按规范路径排序、固定时间戳/权限字段，保证可复现。
- **两组 meta 不一致** → 任一组 meta/卷损坏或缺卷时明确报错；只有一组存在时按单组挂载。
- **分卷完整性** → `resource.meta` 是唯一发现入口；缺卷、卷号不连续或 `packageId` 不一致时挂载失败并明确报错；meta 最后写入，避免挂半包。
- **超大单文件** → 超过卷上限的条目独占一卷（允许超限并告警）；不跨卷切分。
- **卷号 ≥ 1000** → `resourceNNN.pkg` 固定三位，打包时超过 999 卷直接报错（或扩展位数）。

## Migration Plan

1. Core：新增 TOC 读写 + `PackageFile`/`PackageFileSystem`（先单测：多条目、子路径、越界、校验失败）。
2. `MultiFileSystem` 补 `CreateSubSystem`/`GetPath`。
3. 平台：`GetBundleFileSystem` 检测 pkg；桌面 `GameApplication` 改挂载源。
4. 打包：`package_project.py` 的 `pack_runtime` + 预设字段 + schema/反射/CLI 校验。
5. 端到端：示例工程 `assetPackaging=pkg` → 产物只有 `.pkg` + 模块/可执行文件；运行时挂载、加载资产/着色器/配置。
6. 回滚：预设改回 `loose` 即恢复旧布局；pkg 与 loose 产物互斥，不共存。

## Resolved decisions

- **单根包 + 按大小分卷**（非逐 bundle）：`resource.meta` + `resourceNNN.pkg`。
- **默认单卷**：`assetPackagingVolumeBytes = 0`；示例 500MB 在预设里显式设置。
- **`resource.meta` 用 JSON**：可读、易调试；卷内 TOC 二进制。
- **configs 进包**：发布包完整；后续如需外部可改配置再拆分。
- **首版 store-only**：按条目 LZ4 增量后续做。
- **平台顺序**：桌面 + Android 先落地；iOS/macOS/HarmonyOS 代码路径已接入（`CreateBundleFileSystem` + HAP/Apple 分发校验），未在对应真机验证。
- **Linux cook**：已启用完整 cook（material/lodgroup/skeleton + assimp/meshoptimizer mesh + ASTC image）；BC7/`ispc_texcomp` 暂不接 Linux，Linux 图片预设使用 ASTC（`tex_mobile`）。
- **shader cache 策略**：默认 `embedded`，可选 `separate`（`shader.meta` + `shaderNNN.pkg`），两组共享卷上限。

## Open Questions

- 500MB 分卷在 Google Play 基础 APK 限制下的分发策略（App Bundle / Asset Delivery / OBB）何时跟进。

