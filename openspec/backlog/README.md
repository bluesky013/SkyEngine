# 未展开草案

未形成完整 delta / 验收计划的规划草案保留在此目录，不列入 `openspec list` 的当前变更。当前接受的契约从 [领域索引](../README.md) 进入。

| 草案 | 状态 | 说明与展开条件 |
| --- | --- | --- |
| [audio-animation-bridge](audio-animation-bridge/proposal.md) | ready | 前置依赖均已交付：`AnimationEvent` 与 `IAnimationPoseQuery` 已随 `animation` 主规范交付，`Audio.World` 已随 `audio` 主规范交付；展开时需明确事件-音频映射表资产形式与独立 bridge target 归属 |

重新排期时将完整目录移回 `changes/`，按最新代码重审 proposal，补齐 design、canonical 领域 delta（`audio` / `animation`）和验收任务，再运行 `openspec validate --all --strict`。历史已完结草案（`animation-events`、`audio-world-integration`、`aurora-cook-schema-layering`）均已落地并移除。
