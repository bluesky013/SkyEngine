---
name: skyengine-github-pr
description: >-
  Manage SkyEngine GitHub submissions end-to-end: create a clean branch from origin/main
  using the repository's unified naming convention, open a PR targeting main, monitor
  GitHub Actions checks, cancel wasted sibling runs immediately on failure, fix the
  failure locally, and push again until CI passes. Use whenever the user asks to push,
  submit, open a PR/MR to main, or monitor and fix PR CI checks.
---

# SkyEngine GitHub PR & CI Fail-Fast Workflow

Use this skill whenever the user asks to push changes to GitHub, open a PR/MR to `main`,
or monitor and fix GitHub Actions checks on a PR.

## 1. Unified Branch Naming & Base Contract

- **Always base new submission branches on the latest `origin/main`** (`git fetch origin main`).
  Never push unrelated new work onto an already-merged branch.
- **Linear history & Rebase-only merge**: `main` only allows **Rebase and merge** (merge commits and squash merges are disabled in GitHub repository settings and the `main` ruleset). When updating an in-progress PR branch with upstream `main`, always use `git fetch origin main && git rebase origin/main` (then `git push --force-with-lease`) — **never** run `git merge origin/main` into a PR branch, because merge commits break Rebase and merge.
- **Branch format**: `<type>/<kebab-case-topic>`
  - `<type>` MUST be one of the repository prefixes (aligned with `skyengine-commit-format`):
    `feat`, `fix`, `refactor`, `build`, `doc`, `ci`, `3rd`, `tool`, `perf`.
  - `<kebab-case-topic>` MUST be concise lowercase ASCII `[a-z0-9-]` (2–5 words).
  - Examples: `feat/network-stack-v2`, `fix/network-msvc-includes`, `refactor/aurora-framegraph`, `ci/linux-debug`.
- Validate/normalize a branch name when needed:
  ```bash
  python3 .agents/skills/skyengine-github-pr/scripts/pr_watch.py branch-name --type feat --slug network-stack-v2
  ```
- **Respect `AGENTS.md` confirmation rules**:
  - Before `openspec archive` or `git commit`, present the archive status / commit message + file list and wait for explicit user confirmation unless the user already authorized it in the current request.
  - Exclude local untracked build artifacts (e.g., `build_linux/`, `cmake-build-debug/`, `.opencode/package-lock.json`).

## 2. Create Branch, Commit, Push & Open PR

1. Fetch and create the branch from `origin/main` (if currently on `main` or an already-merged branch):
   ```bash
   git fetch origin main
   git checkout -b <type>/<topic> origin/main
   ```
   *(If changes are already committed on an older branch, cherry-pick onto `<type>/<topic>` and verify tests on top of `origin/main` before pushing.)*
2. Stage only intended files (code + archived OpenSpec + updated `openspec/specs/` together per `AGENTS.md`) and commit using `skyengine-commit-format`.
3. Push and open the PR targeting `main` (default the PR title to the branch's primary commit subject in `<prefix>(<scope>): <summary>` form — for a single-commit branch you can reuse it directly via `gh pr create --fill` or pass the exact commit subject to `--title` — and attach `--label auto-delete-branch` by default so the remote branch is automatically deleted after merge unless the user explicitly asks to keep it):
   ```bash
   git push -u origin <type>/<topic>
   gh pr create --base main --head <type>/<topic> --label auto-delete-branch --title "<primary commit subject>" --body "<summary + verification>"
   ```
   *(If an open PR already exists for `<type>/<topic>`, pushing automatically updates it and triggers new CI runs. To keep a specific PR's branch after merge, omit `--label auto-delete-branch` or remove that label on the PR page before merging.)*
4. Merge via **Rebase and merge** (or `gh pr merge <PR_NUMBER> --rebase --delete-branch` when merging from CLI) so `main` keeps linear history and original commit subjects without `Merge pull request #... from ...` commits. Remote head branches on PRs carrying `auto-delete-branch` are also deleted automatically on merge by `.github/workflows/pr-auto-delete-branch.yml` (whether merged in the GitHub Web UI or via CLI).

## 3. Monitor PR Checks with Fail-Fast Cancel & Repair Loop

Immediately after creating or updating the PR, run the fail-fast watcher in the background
(do **NOT** busy-poll with shell `sleep` loops; let the background task wake you on completion):

```bash
python3 .agents/skills/skyengine-github-pr/scripts/pr_watch.py watch --pr <PR_NUMBER> --interval 20
```

### Exit Codes & Actions

| Exit code | Meaning | Next step |
| :---: | :--- | :--- |
| `0` | All GitHub Actions checks passed | Report PR URL and green check summary to the user |
| `1` | At least one check failed; watcher **already cancelled** still-running sibling workflows on the same commit and printed `--log-failed` | Enter the **Fix & Re-trigger** loop below |
| `2` / `3` / `4` | Auth/API error, all runs cancelled, or timeout | Inspect `gh pr checks <PR_NUMBER>` and report status to the user |

### Fix & Re-trigger Loop (max 3 automatic rounds, then escalate)

1. Read the failure log printed by `pr_watch.py` (or `gh run view <run_id> --log-failed`).
2. Fix the root cause cleanly (for cross-platform build errors like missing STL headers on MSVC/AppleClang, audit sibling modified files for the same issue so the next push stays green across all OS jobs).
3. Run the relevant local build and unit tests (plus `python3 python/tests/test_cmake_source_ownership.py` if CMake changed).
4. Commit the fix on the same `<type>/<topic>` branch (use a clear `fix(<scope>): ...` commit since Rebase and merge preserves each commit on `main`; avoid history rewrites/force-push unless rebasing onto `origin/main` or the user explicitly asks to amend/squash, in which case use `git push --force-with-lease`) and push:
   ```bash
   git push origin <type>/<topic>
   ```
   *(Note: if `AGENTS.md` commit confirmation has not yet been granted for follow-up CI-fix commits, confirm with the user first unless the user explicitly instructed an autonomous fix-and-retrigger loop.)*
5. Re-launch `pr_watch.py watch --pr <PR_NUMBER> --interval 20` until exit code `0`.

## 4. Standalone Emergency Cancel

To stop all active workflow runs on a PR or branch immediately without watching:

```bash
python3 .agents/skills/skyengine-github-pr/scripts/pr_watch.py cancel --pr <PR_NUMBER>
```
