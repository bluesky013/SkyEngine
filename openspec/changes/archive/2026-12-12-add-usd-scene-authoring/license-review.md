# 固定 OpenUSD 许可证与分发记录

范围：OpenUSD v26.11.1（`96c1989167d2aaab5bd34627f32a321a6b79866b`）、oneTBB v2021.12.0（`9afd759b72c0c233cd5ea3c3c06b0894c9da9c54`）及当前最小 SDK 配方。2026-11-27 固定源码核对，2026-12-03 补齐分发材料。本文件保留工程接入结论，不替代完整产品发行审查。

## 许可结论

| 范围 | 结论与约束 |
| --- | --- |
| USD 主许可 | Tomorrow Open Source Technology License 1.0（TOST），不是纯 Apache 2.0。第1/2/4节允许闭源商业使用、修改和二进制分发，未要求公开 SkyEngine 自有代码或付许可费。 |
| 分发 | 带许可文本、保留适用权利声明和 NOTICE、标注修改。接口链接本身不使自有代码变为衍生作品；复制入产物的代码/模板须另按其许可判断。 |
| 专利/商标 | 专利授权有贡献范围及诉讼终止条件；不是全面清权。TOST 第6节商标许可比 Apache 2.0 更窄，不授予徽标、背书或认证权；不宣称未经核实的 OSI/SPDX 或认证身份。 |
| 用户内容 | 使用 SDK 编辑自有场景、cook World/Mesh 或渲染图像，不仅因此将内容改为 TOST；第三方模型、纹理和示例资产仍分别核权。 |

依据：[固定 LICENSE](https://github.com/PixarAnimationStudios/OpenUSD/blob/v26.11.1/LICENSE.txt)、[TOST 文本](https://disneystreaming.github.io/TOST-1.0.txt)、[Apache 2.0](https://www.apache.org/licenses/LICENSE-2.0)、[AOUSD 改名说明](https://forum.aousd.org/t/upcoming-openusd-license-update/1561)。SDK 仅随开发态工具（Editor / AssetTool）分发、不进入游戏运行包，这是工程边界，非闭源商用的许可前提。

## 完整声明与已落地材料

- USD 最小配方仍含 RapidJSON、LZ4、PEGTL、robin-map、IlmBase half、Apple 样例来源等 MIT/BSD/Apple 条款。保留上游完整 LICENSE，不因关闭 imaging 就裁剪声明。合并声明含 JSON_checker，但本固定目录/编译表未发现该 checker；不能将总声明内全部条目都当作实际装载组件。[完整声明](https://github.com/PixarAnimationStudios/OpenUSD/blob/v26.11.1/LICENSE.txt)
- oneTBB 为 Apache 2.0，另有 ITT/hwloc 等 BSD、doctest MIT、GCC workaround 的 GPL 3.0 + GCC Runtime Library Exception 3.1。该例外有 Eligible Compilation Process 条件，既不能省略，也不能等同普通 GPL 迫使 SkyEngine 开源。当前 AppleClang/libc++ 不命中 workaround 的 `__GLIBCXX__` 4.7–5.x 条件；构建关闭 TBB4PY/TBBMALLOC/TBB_TEST/HWLOC 自动查找。[LICENSE](https://github.com/uxlfoundation/oneTBB/blob/v2021.12.0/LICENSE.txt)、[第三方声明](https://github.com/uxlfoundation/oneTBB/blob/v2021.12.0/third-party-programs.txt)、[源码条件](https://github.com/uxlfoundation/oneTBB/blob/v2021.12.0/src/tbb/exception.cpp)
- bootstrap/部署现在包含 USD LICENSE、[NOTICE](https://github.com/PixarAnimationStudios/OpenUSD/blob/v26.11.1/NOTICE.txt)、oneTBB LICENSE 与完整 `third-party-programs.txt`，并生成 `SKYENGINE-MODIFICATIONS.txt`：记录 upstream commit、平台/配置、macOS dylib RPATH 和 ad-hoc 签名处理，上游源码未改。
- `sky-sdk.json.required_files`、Python 预检和 Findusd 核对上述材料及配置 exports/plugin roots；不裁剪原许可。当前 macOS x86 Debug/Release 包已核验。Windows/arm64 分发仍需各平台实证，完整外发工具包的审查不能由本记录替代。

官方 Kitchen Set 有独立 EULA，限制个人非商业测试及分发，不能当作 SDK 同许可素材加入商业样例。[资产许可](https://openusd.org/release/dl_kitchen_set.html) 当前 Sponza 几何验证也不自动授权把任意来源素材纳入发行包。

## 固定许可文件 SHA-256

| 文件 | SHA-256 |
| --- | --- |
| USD LICENSE.txt | `4d6e8e3a9bd0104e10c48e3bc6af2f0976448a70a377d20cef674740f96f4452` |
| USD NOTICE.txt | `f6ad9d41f77b1bd8edaecd64bd1e13f4224876b010e2415e308267a84862bc14` |
| oneTBB LICENSE.txt | `c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4` |
| oneTBB third-party-programs.txt | `b10997cc50652ba6ab365e3bc43e13057681cd4a56533b46171529bd249749f3` |
