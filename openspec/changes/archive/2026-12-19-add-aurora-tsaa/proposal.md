Status: Implementing；已完成 33/34 项，Windows 实现、review 修复及修复后三后端 30 分钟长压已通过，6.5 Metal 实机验收保留待环境。最终改动、验收与拟提交清单见 [commit-plan.md](commit-plan.md)；未 commit、未 archive。

## Why

为 Aurora HDR 场景加入原生分辨率 TSAA（Temporal Super-Sampling Anti-Aliasing），改善细线、几何边缘和高频高光的时序稳定性，并明确运动、历史有效性及失败帧契约。

## What Changes

- 显式 `None / TSAA`，旧场景默认 None；要求 HDR、单采样、等分辨率，不提供 TAAU/TSR 或动态分辨率重建。
- 确定性 jitter、刚体/蒙皮 motion，以及深度拒绝、邻域裁剪和 reactive 加权的 HDR resolve；剔除、拾取与编辑器覆盖层保持稳定。
- 按完整 View/Scene/device-context 管理有界历史，仅由既有 `OnFrameSubmitted(sequence)` 发布 accepted 候选，覆盖丢帧、在途工作、cut/resize 与销毁。
- 沿用 metadata owner、反射面板与撤销编辑；提供诊断及数值、生命周期、原生画质/性能验收。

## Capabilities

### New Capabilities

无；沿用现有领域 ID。

### Modified Capabilities

- `aurora-pipeline`: TSAA 设置、resolve、场景扩展响应、曝光及覆盖层顺序。
- `aurora-renderer`: 时域输入快照、accepted 历史发布、视图隔离与资源退休。

## Impact

- GPU pass/算法归现有 `Aurora.Pipeline.Static`，renderer 快照/生命周期归 `Aurora.Core.Static`，World/配置映射归 adaptor；保留现有 shader 目录与持久化 owner。
- 不新增 target/模块/plugin 或搬迁目录，Core 不依赖 Pipeline、Animation、Weather 实现。
- 复用 `add-scene-render-stages`、`aurora-scene-lighting`、`refactor-aurora-framegraph-contracts`、`complete-weather-initial-release` 的契约；独立的 `add-aurora-auto-exposure` 不是前置依赖，计量/resolve 顺序见 design。
- motion program、资源声明与 cook 入口显式定义，沿用 shader ABI；新增 RHI 格式组合须真实验证。
- 本 change 的实现、测试与 OpenSpec 产物拟一并提交；其他独立 change 和天气示例不纳入。当前未归档，不更新主 spec，不进行 commit/archive。
