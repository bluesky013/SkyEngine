# asset-cook Specification

## Purpose

Define offline asset conversion, builder settings, cook configuration and process communication.

## Scope notes

### asset-cook-ipc

The out-of-process asset cook path: the length-prefixed frame protocol, the
in-process/out-of-process `ICookRunner` seam, the `AssetTool` worker host, response
correlation, post-cook index visibility, and worker lifecycle.

### aurora-mesh-cook

aurora mesh cook 管线:assimp 源导入、交错顶点流组装、meshopt 优化/可选 meshlet、AuroraMesh(v6)+ 独立 AuroraSkin(v2) 资产产物、builder 注册与 presets 配置。
## Requirements
### Requirement: Builders self-describe effective settings

An asset builder SHALL be able to describe, for a given product bundle, the effective settings it
would apply, as ordered key/value pairs. The base implementation SHALL return no settings so existing
builders remain valid.

#### Scenario: Default is empty
- **WHEN** a builder does not override the settings description
- **THEN** describing any bundle SHALL return an empty list

#### Scenario: Builder reports its settings
- **WHEN** an image builder that encodes per bundle is asked to describe a bundle
- **THEN** it SHALL return the effective settings (e.g. encode, srgb, max size, mip generation) as
  key/value pairs

### Requirement: Settings queryable by asset extension

The builder manager SHALL expose a lookup that returns the settings description for an extension and
bundle, resolving to the builder registered for that extension.

#### Scenario: Lookup by extension
- **WHEN** the manager is queried with a registered extension and a bundle
- **THEN** it SHALL return that builder's settings description for the bundle

#### Scenario: Unknown extension
- **WHEN** the manager is queried with an extension that has no builder
- **THEN** it SHALL return an empty list

### Requirement: Source import flow

Importing a source asset SHALL copy it into the writable mount (workspace), assign it a stable identity (a manifest entry), and create its asset-level cook-config entry. Import MUST NOT modify any asset references, and MAY cook the current platform immediately (configurable, default on).

#### Scenario: Import assigns identity

- **WHEN** a source file is imported into the workspace
- **THEN** it SHALL receive a manifest identity and an asset-level cook-config entry, and no reference SHALL change

#### Scenario: Import cooks the current platform

- **WHEN** import is configured to cook immediately
- **THEN** the system SHALL schedule a cook for the current platform's target(s)

### Requirement: Project and asset cook configuration
`CookConfig` SHALL keep `targets` (platform/quality targets supporting `extends` inheritance with cycle detection and `domainSettings`) orthogonal from `bundles` (product output directories), support case-insensitive target/platform lookup, clear stale `distributions` on reload, and provide default presets for `windows`, `macos`, `linux` (`tex_pc`), `ios`, `android`, and `harmonyos` in `configs/asset_build_presets.json`.

#### Scenario: Target inheritance merges settings and rejects cycles
- **WHEN** a target specifies `"extends"` referencing a parent target
- **THEN** child settings override parent settings while cyclic `extends` chains fail configuration loading

### Requirement: Per-asset user cook config

An asset's `cook` block SHALL support a free-form `user` object for asset-specific builder parameters; the effective cook configuration SHALL expose it to the builder.

#### Scenario: User parameters reach the builder

- **WHEN** an asset's `cook.user` sets a builder-specific parameter
- **THEN** the effective cook configuration passed to the builder SHALL include it

### Requirement: Multi-platform target outputs

A source asset configured for several targets SHALL emit one product per target; all products SHALL share the source UUID, each SHALL live in its target bundle, and each bundle's product index SHALL map the logical path to that UUID.

#### Scenario: One texture, two platform products

- **WHEN** a texture is configured for both a BC target and an ASTC target
- **THEN** two products SHALL be emitted under the same UUID, one per target bundle

### Requirement: Cook data compression

Cook MAY compress product data. The product header SHALL record the compression codec, and the loader SHALL decompress via the Framework CompressionManager/ICompressor interface. Framework SHALL provide default LZ4 when SKY_BUILD_COMPRESSION is enabled, without a dynamically loaded compression module. Disabling the built-in SHALL preserve uncompressed loading and explicit unsupported-codec failures. Operations SHALL retain acquired provider handles until their calls finish. Hosts SHALL establish the shared manager before loading modules; acquired handles SHALL retain replacement-provider objects through use and destruction while defining DLL code remains process-resident.

#### Scenario: Compressed product round-trips

- **WHEN** a target is configured to compress and Framework built-in LZ4 is enabled
- **THEN** the loader SHALL decompress the product before deserialization without loading any codec module

#### Scenario: Uncompressed needs no codec

- **WHEN** a product is not compressed
- **THEN** loading SHALL NOT require a compression implementation or module

#### Scenario: Support disabled

- **WHEN** built-in compression is disabled and no explicit codec replacement is provided
- **THEN** requesting an LZ4 product operation SHALL fail explicitly without loading an optional module or changing the encoding

#### Scenario: Replacement removed during retained use

- **WHEN** an acquired provider remains referenced while its registry replacement is removed or disabled
- **THEN** the acquired provider object SHALL remain valid until that handle is released, with defining DLL code remaining process-resident, while subsequent acquisition observes the current selection

### Requirement: Manifest per-asset cook override schema

The source manifest (`assets.jsonl`) entry SHALL support an optional `cook` object with a `targets` array
(listing the product bundles to cook for the asset) and a `settings` object keyed by **target/bundle**,
where each value is a **flat**, possibly **sparse** object of scalar settings (string/number/bool). A key
absent from `settings[target]` SHALL fall back to the global per-bundle preset. Non-scalar values and
`settings` keys that are not cooked targets SHALL be ignored.

#### Scenario: Parse targets and per-target settings

- **WHEN** an entry's `cook` block is `{"targets":["common","tex_mobile"],"settings":{"tex_mobile":{"maxSize":512,"generateMip":false}}}`
- **THEN** the target set is `["common","tex_mobile"]` and the `tex_mobile` override is `{maxSize:512, generateMip:false}`

#### Scenario: Sparse override falls back to the global preset

- **WHEN** a target override sets only `encode`
- **THEN** every other key (srgb/quality/block/maxSize/generateMip) is taken from the global preset for that bundle

#### Scenario: Ignore invalid entries

- **WHEN** a `settings` value is an object/array, or is keyed by a target absent from the cooked target set
- **THEN** the value is ignored and does not affect resolution

### Requirement: Effective cook settings resolution
Effective cook settings SHALL resolve bundle defaults overlaid with per-target `domainSettings` and per-asset sparse overrides consistently across in-process editor cooking and stateless `AssetTool` batch cooking.

#### Scenario: Sparse asset override beats target and bundle defaults
- **WHEN** an asset specifies sparse cook settings for a target
- **THEN** overridden keys take precedence while unset keys inherit from the target/bundle preset

### Requirement: Manifest write API for cook overrides
`AssetDataBase::SetCookJson` SHALL validate that any non-empty cook JSON payload parses as a valid JSON object before persisting it to `assets.jsonl`.

#### Scenario: Malformed or non-object cook JSON is rejected
- **WHEN** a caller passes invalid JSON or a JSON array to `SetCookJson`
- **THEN** `SetCookJson` rejects the write without modifying the directory manifest

### Requirement: Builder-declared reflected settings type

An `AssetBuilder` SHALL declare a reflected cook-settings type via `GetSettingsType()` (a type registered
with the process-wide `SerializationContext`), SHALL materialize the effective settings (preset overlaid
with the sparse override) into a reflected `Any` via `MakeSettings(bundle, override)`, and SHALL compute the
sparse override that reproduces an edited settings object via `DiffSettings(bundle, edited)`. A builder
without a settings type SHALL expose none. The editor SHALL inspect and edit these settings **only** through
the generic reflected form (`ReflectedFormView` bound to `PropertyObject{obj, node}`), never through
hand-rolled per-field controls.

#### Scenario: Image builder declares its settings type

- **WHEN** the image builder's settings type is queried
- **THEN** it is a reflected type whose members are `encode` (enum NONE/BC7/ASTC), `srgb` (bool), `quality` (enum), `block` (int), `maxSize` (int), `generateMip` (bool)

#### Scenario: Effective settings reflect the override

- **WHEN** `MakeSettings(bundle, override)` is called with an override that changes `maxSize`
- **THEN** the returned reflected object has the override `maxSize` and the preset values for the other members

#### Scenario: Diff yields only changed keys

- **WHEN** `DiffSettings(bundle, edited)` is called with an object differing only in `maxSize`
- **THEN** the result contains only `maxSize`, so the persisted override is sparse

### Requirement: aurora cook 模块与 builder 注册

AuroraCook.Static SHALL retain the offline builder implementation and Aurora.Cook its module entry. Aurora.Cook SHALL depend on Aurora.Metadata and SHALL NOT invoke AuroraReflection. Its RegisterMeta SHALL register image cook settings and image/mesh/material/material-instance/LOD/skeleton builders once per process definition. Init/Shutdown SHALL NOT repeat persistent registration. Existing tool/editor build and module manifests SHALL load the declared metadata dependency before its consumers.

#### Scenario: Cook and runtime share Aurora metadata
- **WHEN** Aurora.Cook and Aurora.Render coexist or restart in the same process
- **THEN** shared asset handlers remain owned by Aurora.Metadata and builders remain registered once by Aurora.Cook

### Requirement: Image builder 契约与输出

`AuroraImageBuilder : AssetBuilder` SHALL 声明扩展名 `.png` / `.jpg` / `.jpeg` / `.hdr` / `.ktx` / `.image`，`QueryType(ext)` SHALL 返回 `AssetTraits<sky::aurora::Texture>::ASSET_TYPE`（`"AuroraTexture"`）。`Request` SHALL 产出 `sky::aurora::ImageAssetData`（`version = CURRENT_VERSION`），填充 `format` / `type` / `width`/`height`/`depth` / `mipLevels` / `arrayLayers` / 每个 mip+layer 的 `ImageSliceHeader` 与 `rawData`，并通过 `AssetManager::SaveAsset` 写入目标 bundle。SHALL 支持 2D、Cube（6 层）与 2D Array。

#### Scenario: png 产出 aurora 纹理

- **WHEN** 构建一个 `.png` 源
- **THEN** 生成 `sky::aurora::ImageAssetData`，`type = TEXTURE_2D`，`mipLevels >= 1`，`slices` 与 `rawData` 一致，且可被 `CreateTextureFromAsset` 消费

#### Scenario: cube 与 array 类型

- **WHEN** 源为 6 面 cube 或含多层 array
- **THEN** `type` 分别为 `TEXTURE_CUBE` / `TEXTURE_2D_ARRAY`，`arrayLayers` 与切片层数一致

### Requirement: 源解码与 KTX 读取

PNG/JPG/JPEG/HDR SHALL 通过 `stb_image` 解码为 RGBA8（HDR 为浮点）。`.ktx` SHALL 由内置 `KtxReader` 解析，支持 KTX1（`glInternalFormat`）与 KTX2（`vkFormat`）容器，映射为 `sky::aurora::PixelFormat`；KTX2 `supercompressionScheme != 0` SHALL 被拒绝并记录错误，SHALL NOT 静默解压或按错误布局解析。块压缩载荷（BC/ETC/ASTC）SHALL 原样透传，不做二次解码。

#### Scenario: 读取未压缩 KTX

- **WHEN** 读入 `supercompressionScheme == 0` 的 KTX1/KTX2
- **THEN** 正确解析维度、mip、layer 与格式，像素/块数据进入对应切片

#### Scenario: 拒绝超压缩 KTX2

- **WHEN** 读入 `supercompressionScheme != 0` 的 KTX2
- **THEN** 构建失败并记录错误，不产出资产

### Requirement: mip 生成与压缩管线
`ImageCompressor` SHALL synchronize `ispc_texcomp` dynamic module initialization with a mutex for wave-parallel cooking, validate RGBA8/mip bounds, and report explicit failure status (`HasSucceeded()`/`GetError()`) on missing symbols or `astcenc_*` errors instead of emitting zeroed blocks. `AuroraImageBuilder` SHALL skip 8-bit LDR block compression for `RGBA32_SFLOAT` HDR sources and SHALL propagate `ImageCompressor` errors as `AssetBuildRetCode::FAILED`. `ImageSource` (`ParseKtx1`/`ParseKtx2`) SHALL bounds-check header lengths, dimensions, mip/layer counts, layer-stride OOM, and slice offsets without clobbering output on failure.

#### Scenario: HDR texture under compressed bundle preset preserves float format
- **WHEN** a `.hdr` source is cooked against a bundle configured for BC7 or ASTC compression
- **THEN** `AuroraImageBuilder` emits uncompressed `RGBA32_SFLOAT` instead of feeding float data into an 8-bit LDR encoder

#### Scenario: Malformed KTX header is rejected before allocation
- **WHEN** `LoadKtx` receives a truncated KTX1/KTX2 buffer or one with oversized `kvBytes`/`layers`/`levelCount`
- **THEN** `LoadKtx` returns `false` without allocating oversized buffers or clobbering caller output

### Requirement: per-bundle 格式策略与产品 bundle
`AuroraImageBuilder` SHALL return `IsPlatformDependent() == true`, resolve image build presets using `request.bundle` (falling back to `request.target` only when `request.bundle` is empty), and ship valid `Quality` enumerators in `configs/image_build_presets.json`.

#### Scenario: Image products are marked platform-dependent
- **WHEN** `CookCache` evaluates a texture cooked for `windows` (`BC7`) while cooking `android` (`ASTC`)
- **THEN** `AuroraImageBuilder::IsPlatformDependent() == true` prevents cross-target portable reuse

### Requirement: Per-asset image cook override

`AuroraImageBuilder` SHALL apply the resolved per-asset override (from `AssetBuildRequest.settings`) over
the bundle config it resolves from `configs/image_build_presets.json`, for the keys `encode`, `srgb`,
`quality`, `block`, `maxSize`, and `generateMip`, before decoding/processing. `DescribeSettings(bundle,
override)` SHALL report the effective (global overlaid with override) values. An unrecognized override key
SHALL be ignored.

#### Scenario: Override resolution limit and mip generation

- **WHEN** the `tex_mobile` bundle is ASTC with `maxSize=1024`/`generateMip=true` and the asset override sets `maxSize=512`/`generateMip=false`
- **THEN** the produced texture is ASTC 4x4 (per the bundle), clamped to 512, with a single mip

#### Scenario: Override encode and block

- **WHEN** an asset's `tex_pc` override sets `encode=BC7` and `quality=SLOW`
- **THEN** the `tex_pc` product is encoded as BC7 at the SLOW quality

#### Scenario: Unset keys use the bundle preset

- **WHEN** an asset override sets only `srgb=false`
- **THEN** the effective encode/quality/block/maxSize/generateMip are the bundle preset values and `srgb=false` is applied

#### Scenario: ASTC block 6x6

- **WHEN** an asset's target override sets `encode=ASTC` and `block=6`
- **THEN** the product format is `ASTC_6x6` (6x6 is a supported block size alongside 4 and 8)

### Requirement: Material builder（.mat）

AuroraMaterialBuilder SHALL read the reflected typed .mat schema, validate MaterialAssetData and publish a versioned product with explicit technique stage/source/entry records and typed properties. New source values SHALL use canonical Material keys; legacy alias migration SHALL be checked against complete declaration metadata during preparation. Shader paths SHALL remain logical paths rather than UUID assets. Texture UUIDs SHALL register product and applicable source dependencies. A generic number/string JSON inference table SHALL NOT replace the typed source schema or shader-key validation.

#### Scenario: Typed material product
- **WHEN** a valid .mat with tagged stage programs and typed texture/value properties is cooked
- **THEN** the product preserves those values and records texture dependencies

#### Scenario: Invalid semantic value
- **WHEN** a property's stored value does not match its declared semantic type
- **THEN** cook fails before publishing a successful product

### Requirement: MaterialInstance builder（.mati）

AuroraMaterialInstanceBuilder SHALL read a typed MaterialInstanceSource, retain the parent UUID and persist value/texture/sampler overrides with semantic validation. Parent and texture UUIDs SHALL register product and applicable source dependencies. Complete key ownership and static-option restrictions SHALL be checked against the resolved parent schema during preparation; the builder SHALL NOT invent keys or shader layouts from JSON scalar shapes.

#### Scenario: Instance product
- **WHEN** a valid typed instance source is cooked
- **THEN** the product contains the parent and sparse overrides with their asset dependencies

#### Scenario: Wrong value type
- **WHEN** an override's semantic type disagrees with its stored value
- **THEN** cook returns failure without treating the mismatched payload as valid bytes

### Requirement: LodGroup builder（.lod）

`AuroraLodGroupBuilder : AssetBuilder` SHALL 声明扩展名 `.lod`，`QueryType` SHALL 返回 `AssetTraits<LodGroup>::ASSET_TYPE`。`Request` SHALL 解析 `.lod` JSON 产出 `LodGroupAssetData`（`version = CURRENT_VERSION`）：`levels` 每项 `{ screenSize, mesh(Uuid) }` → `LodGroupLevelData{ screenSize, mesh Uuid }`；mesh `Uuid` SHALL 写 product 依赖，是已注册源时兼登 source 依赖。

#### Scenario: .lod 产出 LOD 组

- **WHEN** 构建含多级 `{ screenSize, mesh }` 的 `.lod`
- **THEN** 产出 `LodGroupAssetData`；`levels[i].mesh` 为对应 mesh 资产 `Uuid` 且登记依赖

### Requirement: Skeleton builder（.skeleton）

`AuroraSkeletonBuilder : AssetBuilder` SHALL 声明扩展名 `.skeleton`，QueryType SHALL 返回 `AssetTraits<sky::Skeleton>::ASSET_TYPE`（`AuroraSkeleton`）。Request SHALL 解析版本化 JSON bones（name、parent、translation、scale、xyzw rotation）并产出逐骨层级与参考姿势。发布前 SHALL 校验数量、唯一身份、父索引/无环、TRS 有限且可用；错误 SHALL 返回诊断，不构建依赖断言兜底的运行骨架。产品 SHALL 携带布局签名。

#### Scenario: .skeleton 产出骨架
- **WHEN** 构建含有效多级 bones 的 .skeleton
- **THEN** 产物 boneData/name/parentIndex/refPos SHALL 对应源定义并具有可重现布局签名

#### Scenario: 无效骨架
- **WHEN** bones 含环、重复身份、非法父索引、缺失参考姿势或非有限数据
- **THEN** 构建 SHALL 失败并报告具体骨骼，不发布新成功产品

### Requirement: Mesh builder 产出 skeleton

AuroraMeshBuilder SHALL 在启用 skinning 且源有蒙皮时，生成相互独立的 Mesh、AuroraSkin 和 AuroraSkeleton 产品。Mesh SHALL 保存 JOINTS / WEIGHTS、输入槽契约与 mesh-space 槽 bounds，不保存 inverse bind 或 Skin / Skeleton UUID；导入元数据 SHALL 提供默认 mesh/skin/skeleton 组合。Skin SHALL 保存输入槽、inverse bind 和骨标识，不固定 Skeleton UUID。骨架 SHALL 保留祖先闭包 / helper，rig 索引与 skin 槽 SHALL 独立。每份原始绑定 SHALL 先转换到约定模型空间并验证，SHALL NOT 全局按骨名吞掉后续 offsetMatrix。非蒙皮源 SHALL 不生成 Skin / Skeleton 组合。

#### Scenario: 蒙皮网格引用 skeleton
- **WHEN** 构建有效蒙皮源
- **THEN** SHALL 生成独立 mesh/skin/skeleton 产品及稳定默认组合，组件可按组合写入三项显式 UUID

#### Scenario: 非蒙皮网格无 skeleton
- **WHEN** 构建非蒙皮源
- **THEN** Mesh SHALL 不包含 skin bulk 或骨架引用，导入元数据 SHALL 无蒙皮组合

#### Scenario: Helper 节点和节点空间
- **WHEN** mesh 节点与关节之间存在非单位变换或非 deform helper 祖先
- **THEN** 输出 SHALL 保留正确层级/空间，参考姿势蒙皮 SHALL 重现烘焙顶点

#### Scenario: Multiple bindings preserve shared geometry
- **WHEN** source bindings use identical geometry, weights, input slot contract and model space but different rigs/inverse binds
- **THEN** cook SHALL retain separate Skin/Skeleton combinations and MAY share the identical Mesh product; unrecoverable source binding associations SHALL fail explicitly

### Requirement: mesh 源导入

Cook SHALL 通过现有 Assimp importer 读取受支持的 gltf/glb/fbx/obj 数据，保留原始节点身份、每 mesh-binding 的 offset matrices、rig 关联和 influence。蒙皮导入 SHALL 在限制权重或优化节点/mesh 之前验证原始输入，SHALL NOT 用 LimitBoneWeights 静默截断或以全局骨名表吞掉不同绑定。转换空间与共享判定 SHALL 遵守 aurora-cook；不能可靠恢复的绑定关联 SHALL 返回 Unsupported。静态三角化、法线/UV/切线生成仍使用现有管线。

#### Scenario: OBJ quad 导入
- **WHEN** 导入有效的带 pos/uv/normal 的 OBJ quad
- **THEN** SHALL 产出三角形 primitive、有效属性与材质槽

#### Scenario: 无效源拒绝
- **WHEN** 导入无法解析的字节或无法区分的骨架绑定
- **THEN** SHALL 返回具体失败，不发布错误或不完整产品

#### Scenario: 原始权重超限
- **WHEN** 原始顶点包含超过四个不同的正权重骨骼
- **THEN** SHALL 在任何裁剪前报错，不把 Assimp 已裁剪结果当作合法原始输入

### Requirement: 交错顶点流组装

Cook SHALL 按 POSITION/NORMAL/TANGENT/UV1/COLOR/JOINTS/WEIGHTS 的既有顺序与格式组装每个可合并几何组，JOINTS 使用 U_RGBA8 槽索引。位置 SHALL 烘焙 mesh 节点变换，法线 SHALL 使用 inverse-transpose，切线 SHALL 使用线性变换再相对变换后的法线正交化；镜像变换 SHALL 同步修正切线 handedness 与三角形绕序。index 类型 SHALL 按顶点数选择 U16/U32，几何 bounds 与 mesh-space 槽 bounds SHALL 从最终顶点流构造。

#### Scenario: 属性表与 stride
- **WHEN** 组装含 pos/normal/tangent/uv 的源
- **THEN** 属性 SHALL 紧凑排列且 stride 为 48，vertex/index 尺寸与计数一致

#### Scenario: tangent 可关
- **WHEN** 配置 tangents=false
- **THEN** 属性表 SHALL 不含 TANGENT

#### Scenario: 非均匀与镜像变换
- **WHEN** mesh 节点有可逆非均匀缩放或镜像
- **THEN** 烘焙后的法线/切线 SHALL 正交且绕序/handedness 与变换一致

### Requirement: meshopt 优化与 meshlet

配置 `optimize=true` 时 SHALL 执行 meshopt vertex cache → overdraw → vertex fetch（顶点重映射）,submesh 索引范围保持不变。配置 `meshlets=true` 时 SHALL 构建 meshlet（默认 64 顶点/124 三角形）并计算包围球/锥剔除 bounds。

#### Scenario: 优化保持拓扑计数

- **WHEN** 对 cooked mesh 执行优化
- **THEN** index 计数与 submesh 范围不变，vertex/index 数据尺寸一致

#### Scenario: meshlet 段

- **WHEN** 开启 meshlets cook 一个 quad
- **THEN** 产出 1 个 meshlet，vertices/triangles/bounds 三段与 meshlet 计数一致

### Requirement: Mesh 几何产品与独立 Skin 产品

新版 MeshAssetData SHALL 保存版本、属性/计数/stride/indexType、材质引用、几何 bulk、输入槽布局/模型空间契约与槽 bounds；SHALL 移除 v5 skin bulk 和 Skeleton 引用，不恢复旧 v2 skin UUID 或已删除 meshlet 字段。Skin SHALL 作为版本化 AuroraSkin 子产品，组件组合与稳定身份 SHALL 遵守 aurora-cook 和 asset-source-identity。旧产品 SHALL 返回 recook 诊断。

#### Scenario: 新几何产品往返
- **WHEN** 新版 Mesh 产品完成 Save/Load
- **THEN** 几何、材质与输入槽契约 SHALL 保持一致，SHALL 不包含选定 Skin/Skeleton

#### Scenario: 旧产品拒绝
- **WHEN** 加载旧 v2 或 v5 Mesh 产品
- **THEN** SHALL 返回版本/recook 诊断，不按新布局解析

#### Scenario: 蒙皮产品组合
- **WHEN** cook 有效蒙皮模型且 skinning=true
- **THEN** SHALL 发布独立 Mesh/Skin/Skeleton 产品，默认组合存入导入元数据而非 Mesh 依赖表

### Requirement: builder 注册与 presets
`AuroraMeshBuilder` SHALL resolve mesh build presets using `request.bundle` (falling back to `request.target` only when `request.bundle` is empty). `AssetBuilderManager` SHALL guard builder lookups with `std::shared_mutex`, detach before draining on `UnRegisterBuilder`, and deduplicate/reject self-loops in `AssetBuilder::AddAssetDependency`.

#### Scenario: Mesh builder resolves presets by bundle key
- **WHEN** `AuroraMeshBuilder::Request` receives distinct `request.target` and `request.bundle`
- **THEN** it resolves presets using `request.bundle`

### Requirement: Deterministic constrained tetrahedral binding
The authoring algorithm SHALL retain mandatory control-point identities, positions and modes, construct validated positive-volume tetrahedra, and assign every binding position to a containing tetrahedron with at most four nonnegative normalized bone weights. Automatic fitting SHALL use the display position as its binding position. Explicit supplied-cage displacement binding MAY use a persisted positive binding-position scale without modifying the display geometry or physical cage. The algorithm SHALL reject invalid coverage or insufficient budgets without silently moving constraints or using nearest-four binding.

#### Scenario: Generate a four-influence seal binding
- **WHEN** a supported closed seal shell and valid author constraints are supplied
- **THEN** generation reproduces the rest mesh, preserves the constraints and produces no vertex with more than four positive influences

#### Scenario: Mandatory point would create invalid cells
- **WHEN** a required insertion produces unacceptable tetrahedron quality
- **THEN** generation returns a control-specific diagnostic and leaves the previous valid output unchanged

### Requirement: Configurable exact control budget
The recipe SHALL persist an optional exact-budget setting whose absent value retains maximum-budget behavior. Small budgets SHALL use a valid six-point shell seed when the larger seed cannot fit. Exact generation SHALL reach the requested count through conforming boundary-edge subdivision before complete stored-precision validation, without adding unused controls or relaxing production quality defaults. An unattainable count SHALL fail and preserve the previous output.

#### Scenario: Generate the performance rig matrix
- **WHEN** exact budgets 30, 25, 20, 15 and 10 are requested for the same supported source and mandatory points
- **THEN** each successful rig contains exactly its requested total, retains the mandatory identities and four-weight binding, and reports its own measured proxy quality

### Requirement: Bounded competing cage candidates
The generator SHALL evaluate the existing radial star candidate and a deterministic bounded support-plane candidate without changing the source geometry, verified center, mandatory controls or requested control budget. The support candidate SHALL begin with six axis-aligned source support planes, use scale-aware safety margins and incremental convex clipping, and accept only cuts within the available boundary-vertex budget. Both candidates SHALL pass the same stored-precision geometry, mandatory insertion, full triangle coverage, surface-distance, tetrahedron-quality, binding and descriptor checks before selection. The generator SHALL publish the valid candidate with the smaller cage volume, retain the star candidate on an equal-volume tie, and preserve the previous output if neither is valid or the request is cancelled.

#### Scenario: Support planes improve a constrained seal cage
- **WHEN** the support-plane candidate passes all shared checks and has lower volume than the valid star candidate
- **THEN** it is selected without increasing the control budget or changing mandatory IDs, positions, modes, the source mesh or the four-influence binding limit

#### Scenario: Support candidate fails a quality gate
- **WHEN** the support-plane candidate fails coverage, distance, tetrahedron quality or binding validation and the star candidate remains valid
- **THEN** the generator publishes the complete valid star candidate rather than an incomplete or invalid support result

### Requirement: Distinguish measured cage quality from acceptance limits
The generator SHALL report volume excess, sampled cage-to-source surface distance, a certified upper bound over the complete cage boundary, and rest-geometry support offsets for -X, +X, -Y, +Y, -Z and +Z. The distance certificate SHALL be one-way nearest distance from cage boundary to source surface; it SHALL NOT be presented as a bidirectional Hausdorff bound. Full source-triangle coverage SHALL be validated separately. Axis support offsets SHALL compare boundary and source extrema and exclude collision radius; they SHALL NOT be presented as dynamic settling or contact validation. General defaults SHALL remain 0.16 m distance and 85% excess volume, while the seal demonstration recipe SHALL persist tighter limits of 0.12 m and 50% with its 30-control maximum and unchanged mandatory points.

#### Scenario: Compare proxy quality under the same budget
- **WHEN** cage candidates are compared or an acceptance threshold changes
- **THEN** measured distances, the certified bound, volume excess and support offsets are reported separately from thresholds, and changing a threshold alone is not reported as a geometry improvement

### Requirement: One recipe owns mesh and softbody products
A versioned authoring recipe SHALL own stable Mesh, Skin, Skeleton and SoftBody child identities. Editor and cook SHALL use the same algorithm owner. Mesh import and product construction SHALL reuse the existing mesh cook provider through interfaces, without linking the softbody builder to runtime, adaptor or editor implementations.

#### Scenario: Save and recook a generated binding
- **WHEN** a saved recipe is reopened and recooked with unchanged inputs and algorithm version
- **THEN** it reproduces the same binding layout and stable child identities, and publishes one complete validated candidate

### Requirement: Validated supplied center-fan binding
The versioned recipe SHALL support an explicit supplied center-fan mode containing ordered controls, a center index, fixed tetrahedra and a positive binding-position scale. It SHALL preserve the supplied physical positions, identities, modes and topology without automatic insertion, fitting, budget filling or collision-cage expansion. It SHALL validate positive finite tetrahedra, index uniqueness, opposite shared-face orientation, a closed connected convex degree-one boundary, use of every control and minimum quality. Complete embedded-triangle coverage SHALL be established independently of the source display shell's star-shapedness. The default automatic mode SHALL remain unchanged.

#### Scenario: Preserve a saved fifteen-point displacement rig
- **WHEN** a valid saved fifteen-control center fan with center index fourteen and binding-position scale 0.7 is supplied
- **THEN** the original physical control order and topology remain unchanged, each display vertex receives at most four normalized nonnegative weights, and the original display rest positions are reproduced by reference/inverse-bind skinning

#### Scenario: Reject an invalid supplied cage atomically
- **WHEN** supplied topology has an invalid index, duplicate or inverted cell, open or non-convex boundary, exterior center, insufficient quality or uncovered binding position
- **THEN** generation fails explicitly without replacing the previous complete output or silently fitting a different cage

### Requirement: Constant-anchor attachments and explicit skin normal policy
An attachment MAY request a model-space binding anchor whose single normalized tetrahedral weight tuple applies to its entire primitive. Version-two recipes and products SHALL persist an explicit normal policy. Standard skinning SHALL publish no custom normal palette and SHALL retain the existing render skin-normal path; automatic assets SHALL continue to default to tetrahedral-gradient normals. Version-one input SHALL preserve its previous defaults. New enums SHALL reject exclusive END and out-of-range raw values before conversion.

#### Scenario: Eye and pupil retain their relative shape
- **WHEN** an eye and its pupil use the same constant binding anchor under a translating control cage
- **THEN** both use the same at-most-four-weight displacement, retain their size and relative offset, and use the selected standard-skinning normal behavior

### Requirement: Distinguish embedding diagnostics and preserve material slots
Supplied-cage diagnostics SHALL distinguish scaled binding-space coverage and binding-position reconstruction from rest skinning and unscaled physical/display geometry quality. Recipes MAY persist a material-product UUID slot table that the existing mesh compiler SHALL preserve together with primitive material indices and product dependencies. Empty tables SHALL retain the prior behavior; material preservation SHALL NOT rewrite geometry, UVs or vertex colors.

#### Scenario: Cook a multi-material supplied animal
- **WHEN** a supplied body and explicit attachments use several saved material slots
- **THEN** their Mesh, Skin, Skeleton and SoftBody products preserve the slot references, original display attributes, normal policy and recipe ownership without introducing another importer or build target

### Requirement: Multi-file sublayer filtering and incremental cook fingerprinting

Builders with auxiliary disk inputs (including `WorldBuilder`, `SoftBodyBuilder`, and `NaviMeshBuilder`) SHALL implement `IsPrimarySource` (where auxiliary files share an extension) and `CollectAdditionalInputFiles` so `AssetDataBase` skips auxiliary sublayers/prefabs as standalone products and `CookCache` fingerprints all transitively referenced source files (including every local sublayer and every referenced `.prefab.world`) to invalidate cached products whenever any auxiliary input changes or becomes unreadable.

#### Scenario: Editing a sublayer or referenced Prefab invalidates the dependent World cook key
- **WHEN** `assets/levels/town.world` references `layers/town/base.layer.world` and `prefabs/lamp.prefab.world`, and either auxiliary file is modified on disk
- **THEN** `AssetDataBase::Load` SHALL register only `town.world` as a standalone `World` source asset
- **AND** `WorldBuilder::CollectAdditionalInputFiles` SHALL report both auxiliary paths so `CookCache` computes a new `CookKey` and re-cooks `town.world`

### Requirement: Strict USD World compilation fails closed on missing schemas or unresolved references

Compiling a composed native layered `SceneStage` to `WorldAssetData` (via `CompileSceneStageToWorld` and `WorldBuilder::Request`) SHALL fail explicitly with diagnostic messages when encountering unregistered components, unregistered World subsystem configs, cyclic sublayer or Prefab references, duplicate prim UUIDs, out-of-range narrow integers, unregistered enum tokens, cyclic parent references, or non-empty asset references that cannot be resolved.

#### Scenario: Unknown component, cyclic Prefab, or missing asset reference aborts cook
- **WHEN** a layered `.world` scene declares an unregistered component, introduces a cyclic Prefab reference, or references a missing mesh/material path
- **THEN** `CompileSceneStageToWorld` and `WorldBuilder::Request` SHALL return an explicit failure without publishing a partial or silently stripped `World` product

### Requirement: Versioned SHA-256 CookCache and cross-target portable reuse
`CookCache` SHALL compute deterministic length-prefixed SHA-256 `CookKey` fingerprints (incorporating `sourceUuid`, builder id/version, `IsPlatformDependent`, target, effective settings, source bytes, additional input hashes, and direct dependency cook keys), persist atomic per-`(target, bundle)` `.cookstate` files with collision-free filenames, skip unchanged cooks after fast 64B `SPRD v2` header validation, and reuse portable (`!IsPlatformDependent()`) products across targets via native hardlink (or atomic byte copy fallback) while refreshing `ProductIndexCache`.

#### Scenario: Warm cook skips unchanged assets and cross-target reuses portable outputs
- **WHEN** `AssetTool --cook-all` runs a second time unchanged, and then runs for another target platform
- **THEN** the warm run skips all unchanged assets and the cross-target run reuses portable products while re-cooking only platform-dependent assets

### Requirement: Orphan product reclamation
`CookCache::ReclaimOrphanProducts` SHALL remove stale `<uuid>.bin` files and stale `product.idx` entries not present in the active product set for every targeted bundle (including bundles whose sources were all deleted), reporting explicit failure if directory traversal or existing `product.idx` loading fails.

#### Scenario: Deleting a source reclaims its orphan product and index entry
- **WHEN** a source asset is deleted and `AssetTool --cook-all` completes with zero failures
- **THEN** its orphan `.bin` file and `product.idx` entry are removed from the targeted bundle

### Requirement: Stateless batch AssetTool CLI
`AssetTool` SHALL operate as a stateless batch CLI supporting `--cook-all`, `--cook-ids <csv>`, `--target`/`--platform <name>`, `--bundles <csv>`, `--audit-products <manifest>`, `--dump-index <product.idx>`, `--migrate`, and `--help`, executing independent sources within each topological wave concurrently on `AssetExecutor::cookPool`.

#### Scenario: Batch CLI inspects binary product.idx and filters bundles
- **WHEN** `AssetTool --cook-all --target macos --bundles common` and `AssetTool --dump-index <path>` are invoked
- **THEN** only the `common` bundle is cooked and `--dump-index` prints all `SPDI v1` entries

### Requirement: Builder Path Validation and Thread-Safe Registries
`SoftBodyBuilder` SHALL resolve materials using `request.bundle` (fallback `request.target`) and resolve source mounts via `AssetDataBase::CaptureSource`. `NaviMeshBuilder` SHALL validate `source.scene` via `NormalizeLogicalPath` (rejecting traversal/absolute/colon paths), guard null `GetWorkSpaceFs()`, check `NaviMeshExportMode::END`, load the source world headlessly with `skipMetadataOnlyComponents = true` (skipping registered metadata-only components without runtime factories while still rejecting unknown or duplicate component types), and record `source.scene` only as a build-time source dependency (not a runtime product dependency). `UsdComponentAdapterRegistry` SHALL protect adapter maps with `mutable std::shared_mutex`.

#### Scenario: NaviMeshBuilder rejects path traversal without polluting runtime dependencies
- **WHEN** a `.navmesh` source specifies `scene` as `"../outside.world"`
- **THEN** `NaviMeshBuilder::Request` fails with `AssetBuildRetCode::FAILED` without reading files outside the workspace

#### Scenario: Headless navigation cook skips registered metadata-only components
- **WHEN** `AssetTool` cooks a `.navmesh` referencing a `.world` containing render components registered only as persistent metadata (`Aurora.Metadata` without `Aurora.Render`)
- **THEN** `LoadWorldJson(..., skipMetadataOnlyComponents = true)` instantiates available physics/navigation components, skips registered metadata-only components, and still rejects unknown or duplicate component types

### Requirement: AssetTool supports plugin-backed scene export without linking OpenUSD

`AssetTool` SHALL expose `--export-scene <scene.world> --format <id> --output <path>` (with `--flatten`, `--no-meshes`, `--no-materials`, `--include-custom-components` flags) dispatched through `SceneInterchangeRegistry`. When `SKY_BUILD_USD=ON`, `AssetTool` SHALL load `SkyUsd.Metadata` and `SkyUsd.Exporter` (validating the compiled SDK manifest once per process and preserving third-party licenses in distribution packages) to provide `format=usd`; when `SKY_BUILD_USD=OFF`, `AssetTool` SHALL continue cooking all native `.world` scenes and SHALL return an explicit error only if a `usd` export command is invoked.

#### Scenario: AssetTool cooks native scenes without USD and exports USD when SkyUsd.Exporter is enabled
- **WHEN** `AssetTool --cook-all` runs with `SKY_BUILD_USD=OFF` on a project containing layered `.world` scenes and Prefabs
- **THEN** all `World` products SHALL cook cleanly without loading any `SkyUsd.*` module
- **AND** when `SKY_BUILD_USD=ON` and `AssetTool --export-scene` runs with `--format usd`, `SkyUsd.Exporter` SHALL write standard `.usda`/`.usd` output without `AssetTool` linking `3rdParty::usd`

