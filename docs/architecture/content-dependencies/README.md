# SkyEngine 模块与 plugins 依赖图

`skyengine-dependencies.png` 展示 2026-11-28 工作区的实现边界与依赖。`dependencies.json` 是经过源码核对的绘图快照，`render.py` 使用 Pillow 确定性导出 PNG。

```powershell
python docs/architecture/content-dependencies/render.py
```

默认使用 Windows 微软雅黑，依赖 Pillow；其他环境可传入 `--font`、`--bold-font` 指定支持中文的字体。`--scale` 控制分辨率，默认 1.5。

- 实线箭头：直接编译 / 链接依赖；虚线箭头：显式模块装载依赖。
- 箭头指向被依赖方。每条泳道重复绘制被依赖目标，同名引用表示同一 target。
- 同一源框合并静态实现与模块入口，也可合并紧密相关的 target；出边是组内直接对外依赖的并集。组内链接省略，斜线分隔的引用框同理。
- 数据取自对应 `CMakeLists.txt`、`plugins/plugins.json`、`configs/modules_editor.json`、`configs/modules_game.json`、`configs/modules_asset_tool.json` 和编辑器 fallback。该快照不是 CMake 解析器，架构调整时需同步核对数据。
- 包含 plugin 清单全部 10 项，以及 Core、Framework、Content、Animation、Aurora、Sandbox 和关联 Audio、Particle、Weather 子系统。
- 不展开三方库、测试、生成工具、平台附加依赖与组内静态链接；不把构建/部署顺序误画成链接关系。显示完整仓库能力而非当前配置的启用集合。
- Terrain/Vegetation 当前实际结构保持原样：命名为 Render 的入口未直接链接 Aurora，TerrainBuilder 仍复用混合实现库。Jolt/Recast 的持久 metadata 当前仍归 runtime 入口。

生产代码与图源分离；生成图片不会改变构建配置。
