# 固定 OpenUSD SDK 与接入边界

固定源码审计于 2026-11-26；2026-11-27 用户接受官方 SDK 内部异常/RTTI 机制，2026-12-12 确定开发态工具链（`SandboxEditor` + `AssetTool`）宿主边界。自有代码仍禁止新增 throw、try/catch、dynamic_cast。本文保留版本、部署与错误边界；交付范围与后续平台计划见 [tasks.md](tasks.md)。

## 固定配方

| 对象 | 固定身份 |
| --- | --- |
| OpenUSD | v26.11.1；commit `96c1989167d2aaab5bd34627f32a321a6b79866b`；annotated tag `d3b468cc1f4ec9f7acf84df774fc4d3a776d03ea` |
| oneTBB | v2021.12.0；commit `9afd759b72c0c233cd5ea3c3c06b0894c9da9c54` |
| 生产配方/检查 | `cmake/thirdparty.json`、`python/third_party.py`、`cmake/thirdparty/Findusd.cmake`；保留现 generator 与 `3RD_PATH` |

[固定 Version.cmake](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/cmake/defaults/Version.cmake) 仍为 `0.26.11` / `PXR_VERSION=2611`，宏不足以区分补丁版本；必须同时核对完整 commit、platform/configuration、recipe options、runtime layout 及同配置 oneTBB manifest。不能用系统同名库替代固定 SDK。

采用 64 位 monolithic shared；CMake target 为 `usd_m`，库 basename 为 `usd_ms`。SDK C++17，自有代码 C++20；保留 provider translation units 所需的 RTTI/异常编译支持，不全局改变 engine 编译开关。只支持当前声明的 Windows/macOS desktop dynamic Develop 且 `SKY_BUILD_USD=ON` 条件（宿主仅限 `SandboxEditor` 与离线 `AssetTool`）；游戏运行时（`modules_game.json`）、产品审计（`modules_asset_audit.json`）与 `ShaderCookTool` 均不装载项目 SDK。

Python bindings、imaging/UsdImaging/usdview、exec、USD validation、MaterialX、测试/示例/教程/工具/文档及 GL/Metal/Vulkan、Alembic/Draco/OpenVDB/Ptex/OSL 均关闭；`PXR_PREFER_SAFETY_OVER_SPEED=ON`。本配方外部构建依赖为固定 oneTBB，另需系统 Threads、系统库与 C++ runtime；vendored PEGTL/LZ4 等仍属于分发清单。SDK Python bindings 关闭不等于构建脚本无需 Python。依据：[Options](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/cmake/defaults/Options.cmake)、[Packages](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/cmake/defaults/Packages.cmake)、[上游工具链表](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/VERSIONS.md)。上游要求 CMake 3.27+；工具链列表不构成所有组合已验收。

## 单一 SDK owner 与部署

`SkyUsd.Core` 为共享库，PUBLIC Core、PRIVATE `3rdParty::usd`，公开头不含 pxr。各模块不能各静态链接一份 USD；`Findusd.cmake` 拒绝已有另一 owner 的 `usd_m`/`TBB::tbb`。`3rdParty::usd` 保留上游 usage requirements，并显式接入独立 Debug exports；Develop/MinSizeRel/RelWithDebInfo 映射 Release。Debug 与 Release 的 SDK/TBB、CRT/架构必须匹配。

`sky-sdk.json.required_files` 与检查器共同固定以下文件，缺失或列表/配方不符即失败；这是 pinned layout 的有意依赖，SDK 升级必须更新并验证：

- USD：`pxrConfig.cmake`、`cmake/pxrTargets.cmake`、`cmake/pxrTargets-<config>.cmake`、`lib/usd/plugInfo.json`、`plugin/usd/plugInfo.json`、LICENSE/NOTICE/`SKYENGINE-MODIFICATIONS.txt`。
- oneTBB：`lib/cmake/TBB/{TBBConfig,TBBTargets}.cmake`、配置 target 文件、LICENSE 与完整 `third-party-programs.txt`。

运行库、两组 plugin resources、manifest 与许可材料按版本化 `USD_SDK_ID` 部署，标识包含 tag、commit 与 USD/oneTBB 配方摘要。只允许部署清单里的 plugin，不接受场景指定任意执行代码；共享库存在不能替代资源发现与 module session 初始化验证。macOS 的 RPATH/签名调整记录于随包修改说明，未修改上游源码。详细许可见 [license-review.md](license-review.md)。

macOS x86 Debug/Release 已实际构建部署；Windows x64、macOS arm64、分库 shared、Linux 尚不由本次证据覆盖。项目 SDK 隔离必须检查完整路径，不能因 macOS 自身装载 `/usr/lib/usd/` 就误判为项目依赖泄漏。

## 调用与失败边界

| API / 固定源码依据 | 必须保留的适配契约 |
| --- | --- |
| [UsdStage::Open](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/usd/stage.cpp#L1280) / [SdfLayer::FindOrOpen](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/sdf/layer.cpp#L852) | 同线程 TfErrorMark 加返回句柄双重检查；Layer 内部存在 vendor catch，保留其初始化通知/清理，不在自有层增加 catch。 |
| [USDA parser](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/sdf/textFileFormatParser.cpp#L4794) / [ImportFromString](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/sdf/layer.cpp#L1156) | PEGTL 使用内部异常；字符串导入没有 FindOrOpen 同样的外层转换，不能宣称 bool-only 或 no-exceptions。变更只作用于隔离候选/可恢复准备状态。 |
| [失效 Prim](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/usd/primData.cpp#L273) / [IsValid](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/usd/object.h#L127) | 失效访问会抛 UsdExpiredPrimAccessError。先核 session/revision/identity、持有 Stage 并禁止并发重组，再 resolve/IsValid；失败不调用 GetPath 等其它成员。 |
| [Attribute Get/Set/Clear](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/usd/attribute.h#L467) | 核类型/采样/范围；读取到临时值，bool 与诊断成功才替换输出，区分无值和不支持。 |
| [CompositionErrors](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/usd/stage.cpp#L4035) | Open 和所需工作集加载后检查；LoadNone 无错误不证明未加载 payload/variant/依赖正确。 |
| [TfErrorMark](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/base/tf/errorMark.cpp#L73) | 只收本线程非致命 error，不捕获 C++ 异常或普通 warning；在 mark 生命周期内转成有界引擎诊断，再 Clear。异步任务各自收集并收齐。 |
| [Stage::Save](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/usd/usd/stage.cpp#L3693) | 返回 void、逐层保存且跳匿名层，不证明原子成功。`SkyUsd.Core` 改为显式导出到同目录临时文件后原子重命名落盘，并结合 `TfErrorMark` 检查诊断。 |

权限/resolver/plugin/预算先验证；准备完整成功后才接受源与投影，失败保留有效输出，完成通知前收齐工作。SDK `TfType`/`VtValue` 需要 typeid，部分模板内部 dynamic_cast；接受 vendor 机制不授权自有 RTTI 下转型。依据：[TfType](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/base/tf/type.h#L135)、[VtValue](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/pxr/base/vt/value.h#L549)、[MSVC EHsc](https://github.com/PixarAnimationStudios/OpenUSD/blob/96c1989167d2aaab5bd34627f32a321a6b79866b/cmake/defaults/msvcdefaults.cmake#L8)。

尚不能承诺把 vendor 重抛、第三方回调、标准库分配/线程、SDK/TBB 内部失败或 fatal diagnostic/崩溃全部转为 Result；不新增异常兜底或用 noexcept/终止冒充可恢复错误。不修改 SDK 异常链，始终保持游戏运行时与产品审计 100% 零 USD 依赖。
