# SkyEngine Agent Skills

This directory is the **single source of truth** for project-local Agent Skills in SkyEngine.
`.agents/skills/<name>/SKILL.md` follows the open Agent Skills standard and is discovered natively by Antigravity, OpenCode, GitHub Copilot / VS Code, Codex, and Cursor without maintaining per-agent copies.

## Layout

### Project & Workflow
- `skyengine-project-reference/` — Repository structure, target map, module dependencies, and build flags
- `skyengine-build-reference/` — Third-party bootstrap, CMake configure, cross-platform build, and test workflows
- `skyengine-commit-format/` — Repository-aligned commit prefix and subject conventions
- `skyengine-github-pr/` — Unified branch naming (`<type>/<kebab-case-topic>`), commit-based PR titles, rebase-only merge to `main`, and fail-fast CI watching (`scripts/pr_watch.py`)
- `docs-generate/` — Generate or update English technical documentation under `docs/`, with optional local PDF export to `docs/pdf/`

### Coding & Architecture
- `skyengine-coding-rules/` — General SkyEngine C++ conventions, error handling, casting, enum validation, and `#include` boundaries
- `skyengine-clang-style/` — Repository `.clang-format` and `.clang-tidy` policy for authoring and review
- `skyengine-cpp-file-creation/` — New C/C++ file authoring rules (ASCII-only content, preamble style, logger usage)
- `skyengine-cross-platform-determinism/` — Cross-platform determinism constraints for simulation, networking, and reproducible assets
- `skyengine-architecture-review/` — Review changes against module layering, plugin boundaries, and runtime/editor/builder separation

### Rendering & Performance
- `skyengine-aurora-reference/` — Aurora module ownership, FrameGraph renderer, shared shader declarations, techniques, and test targets
- `skyengine-aurora-shader/` — Authoring and migrating Aurora shaders, shared declarations, and module resource registrations
- `skyengine-pc-gpu-review/` — Desktop GPU cost, backend fit, pass integration, and `tex_pc` asset-path review
- `skyengine-mobile-gpu-review/` — Android/iOS mobile GPU scalability, backend compatibility, fallbacks, and `tex_mobile` review
- `skyengine-cpu-review/` — CPU cost, hot-path ownership, profiling/SIMD assumptions, and runtime gating review
- `vulkan-spec-quick-index/` — Fast topic map and navigation paths for the Vulkan specification

### OpenSpec
- `openspec-explore/` — Explore ideas, specs, and changes before proposing or implementing
- `openspec-propose/` — Propose a new OpenSpec change with proposal, design, specs, and tasks
- `openspec-apply-change/` — Implement tasks from an active OpenSpec change
- `openspec-archive-change/` — Archive a completed OpenSpec change (requires explicit user confirmation per `AGENTS.md`)
- `openspec-change-hygiene/` — Keep the OpenSpec change backlog clean and free of stale or dangling references

## Maintenance

- Add or edit skills **only** under `.agents/skills/<name>/`; do not create duplicate copies under `.opencode/skills/` or `.github/skills/`.
- Keep `SKILL.md` frontmatter vendor-neutral (`name`, `description`, optional `license` / tool `compatibility` / `metadata`).
- Preserve exact repository paths, CMake targets, commands, and option names when updating skill content.
