## 1. Core pkg container

- [x] 1.1 定义 `.pkg` 头部/TOC 结构：magic、version、packageId、volumeIndex、volumeCount、entryCount、TOC offset；每条目含规范相对路径、offset、size、uncompressedSize、compressionMethod、checksum(CRC32)、alignment
- [x] 1.2 实现 TOC 读取与校验：magic/version/边界/路径规范化（`\`→`/`、拒绝 `..`），非法容器返回错误且不越界
- [x] 1.3 实现 `PackageFile : IFile`（`engine/core/src/file`）：持容器 + `[offset,size)`；`ReadData` 位置读、`ReadBin`/`ReadString` 读取并校验 CRC32、`ReadAsArchive` 读入该条目内存（不读其它条目；后续可优化为切片 stream），`AppendData`/`WriteAsArchive` 失败，`GetPath` 返回逻辑路径
- [x] 1.4 实现 `PackageFileSystem : IFileSystem`（替换 `engine/core/include/core/file/FileSystem.h:234-240` 空壳）：`FileExist`/`OpenFile`/`CreateSubSystem(prefix,false)`/`GetPath()`，`IsReadOnly()==true`，写/rename/lock/remove 返回 Unsupported/null
- [x] 1.5 容器来源用 `FileSystemPtr + path`（非原生路径），支持 Android APK 内的 pkg
- [x] 1.6 多卷支持：`PackageFileSystem` 可由多个卷组成（读 `resource.meta` 得到卷列表/`packageId`/`volumeCount`，打开 `resourceNNN.pkg`）；校验卷号连续、`packageId`/version 一致；同一逻辑路径只在一个卷中；`resource.meta` 解析与缺失/损坏处理

## 2. MultiFileSystem 与挂载

- [x] 2.1 `MultiFileSystem` 补 `CreateSubSystem`（对每个子 FS 建子视图，跳过返回 null 的子 FS）与唯一 `GetPath`
- [x] 2.2 `PackageFileSystem::GetPath` 保证容器身份 + 前缀唯一，避免 `AssetIndexFileCache` 键冲突
- [x] 2.3 验证现有 `MountProductBundles`（`GameApplication.cpp:86-89`）与 `ShaderFileSystem` 的 `CreateSubSystem` 路径在 pkg 根下可用

## 3. 平台与运行时

- [x] 3.1 `Platform::GetBundleFileSystem`（`engine/framework/src/platform/PlatformBase.cpp`）检测 bundle 根 `resource.meta`/`shader.meta`，命中返回由全部卷组成的单一 O(1) `PackageFileSystem`，损坏或不一致返回 null，缺失时回退原 native FS
- [x] 3.2 各平台实现检测：Win32/Linux/macOS/iOS（原生目录）与 Android（APK `assets/`）；读 `resource.meta` 打开全部卷，必要时组合 `MultiFileSystem{pkg, native}`；缺卷/不一致明确报错
- [x] 3.3 桌面 `GameApplication::Init` 改为从 `Platform::Get()->GetBundleFileSystem()` 挂载 products（`GameApplication.cpp:117-124`），`--project` 路径不变
- [x] 3.4 `AndroidBundleFileSystem` 补 `GetPath`（`apk|<basePath>`，子视图各自唯一）
- [x] 3.5 确认写入路径（`ShaderCacheStore`、`AssetManager::PublishProducts`）仍使用可写原生 FS，不落到 pkg
- [x] 3.6 `HashedAssetBundle` 构造改为 `FileSystemPtr`（原 `NativeFileSystemPtr` 会对 pkg 做错误下转型）；`MountProductBundles` 对只读根使用 `PackageAssetBundle`

## 4. 打包 CLI 与导出预设

- [x] 4.1 `configs/export_preset.schema.json`、C++ `ExportPreset` 反射、`python/package_project.py` 三处加入 `assetPackaging`（`loose`/`pkg`，默认 `loose`）与 `assetPackagingVolumeBytes`（0=单卷），不复用 `packing`
- [x] 4.2 在 `package_project.py` 新增 `pack_runtime(root, package_id, volume_bytes)`：按规范路径排序、按字节上限贪心切卷（单文件不跨卷，超大文件独占一卷），卷名 `resourceNNN.pkg`，写完全部临时卷后统一原子替换，最后原子写 `resource.meta` 并删除旧卷/旧 meta
- [x] 4.3 接入 `stage-runtime`（`package_project.py:795-809`）、Android staging、Apple `collect_apple_package`（`:338-359`），仅非 development 且 `assetPackaging=="pkg"` 时打包
- [x] 4.4 打包前运行现有 product audit（`AssetTool --audit-products`），失败则不产出 pkg
- [x] 4.5 Android：Gradle 对 `resource*.pkg`（及 `resource.meta`）设 `noCompress`；**不放 `lib/<abi>/`**；无法配置时明确报错/文档化整卷读入内存的代价
- [x] 4.6 `engine/templates/game/export_presets.json` 增加 pkg 示例/默认说明；`engine/templates/game/native/CMakeLists.txt` 的 Deploy 目标按模式调用
- [x] 4.7 预设新增 `shaderCachePackaging`（`embedded`/`separate`），同步 schema / C++ 反射 / CLI 校验
- [x] 4.8 `separate` 时把 `products/shaders/` 打入 `shader.meta` + `shaderNNN.pkg`，资源组排除该路径；两组共享 `assetPackagingVolumeBytes`，各自分卷/meta

## 5. 测试

- [x] 5.1 `CoreTest`：pkg 多条目读、子路径视图、缺失条目、越界/截断、校验失败、确定性输出
- [x] 5.1b `CoreTest`：多卷读取（跨卷路径解析、缺卷/卷号不连续/`packageId` 不一致报错、单卷等价）
- [x] 5.2 `FrameworkTest`：`CreateBundleFileSystem` 无 meta 回退、多卷挂载、子路径视图（`BundleFileSystemTest`）；product.index/OpenGameConfig 由现有 AssetManager 测试覆盖
- [x] 5.3 shader 路径：`BundleFileSystemTest.ReadsShaderProductsFromPkg` 验证 `products/shaders/...` 在 pkg 子视图下可读（Aurora.CoreTest 未单独加）
- [x] 5.4 Python：`test_export_preset_schema.py` 覆盖 `assetPackaging`/`assetPackagingVolumeBytes`；`test_pkg_packaging.py` 验证分卷/单文件不跨卷/超大文件独占一卷/确定性/旧卷清理/loose 与 development gating
- [x] 5.6 测试可移植性：`ArrayBitFlag.h` 补 `<functional>`；`AssetManagerTest.cpp` 的 `AssetTraits` 特化加 `sky::`（GCC）
- [x] 5.7 测试：Python `separate` 分组（资源组无 shader、shader 组独立、两组 meta/卷、确定性）；Framework 同时挂载 `resource.meta` + `shader.meta`
- [x] 5.5 端到端：非 develop 构建 + `assetPackaging=pkg` + `shaderCachePackaging=separate`，产出 4 个 resource 卷 + 56 个 shader 卷；运行确认 configs/products/shaders 均从 pkg 加载，无 shader/config 错误（呈现仍待 WSI）
- [x] 5.9 Linux headless 工具链验证：`AssetTool` 真实 worker 完成 `Hello → Ready(Linux) → Shutdown`（exit 0）；`Process`/`FrameChannel`/`CookProtocol`/`OutOfProcessCookRunner` 共 22 项测试通过；`AssetTool --cook-all` + `ShaderCookTool` + 打包端到端通过
- [x] 5.8 Linux cook 使能：`engine/aurora/cook` 在 Linux 编译 image/mesh/material/lodgroup/skeleton；mesh 走 assimp/meshoptimizer，图片走 ASTC（BC7/ispc 暂不接）
- [x] 5.10 Linux image/mesh cook 验证：`Aurora.CookTest` 49 项通过（BC7 用例按 `SKY_COOK_HAS_ISPC_TEXCOMP` 跳过）；`AssetTool --cook-all --platform linux` 对 PNG + skinned glTF 产出 14 个 product、0 失败；Linux 预设改用 `tex_mobile`(ASTC)
- [x] 5.11 修复打包 cook 的 `--engine`：`run_cook` 传引擎根（含 `configs/`/`assets/`），而非 `output/bin`（此前缺 `mesh_build_presets.json`）

## 6. 文档与收尾

- [x] 6.1 更新 `docs/features/asset-pipeline.md`（pkg 容器、只读后端、多卷挂载）、`docs/features/game-project-build.md`（pkg 分卷产物布局与命名）
- [x] 6.2 记录 Android pkg 压缩/内存取舍与平台限制
- [x] 6.3 明确 Open Questions 的结论（单根 vs 逐 bundle、configs 是否入包、压缩时机、命名、iOS 支持范围）并回写 design/specs
