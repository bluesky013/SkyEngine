#!/usr/bin/env python3
"""GitHub PR helper for SkyEngine: branch naming validation, fail-fast CI watching,
and automatic cancellation of sibling workflow runs when any check fails.

Requires GitHub CLI (`gh`) authenticated with repo + workflow scopes.
"""

import argparse
import json
import re
import subprocess
import sys
import time

ALLOWED_BRANCH_TYPES = ("feat", "fix", "refactor", "build", "doc", "ci", "3rd", "tool", "perf")
SLUG_RE = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
FAILURE_STATES = {"FAILURE", "TIMED_OUT", "STARTUP_FAILURE", "ACTION_REQUIRED", "ERROR"}
FAILURE_CONCLUSIONS = {"failure", "timed_out", "startup_failure", "action_required"}
ACTIVE_STATUSES = {"queued", "in_progress", "waiting", "pending", "requested"}
PASS_STATES = {"SUCCESS", "SKIPPED", "NEUTRAL"}


def run_gh(args, check=True):
    proc = subprocess.run(["gh", *args], capture_output=True, text=True)
    if check and proc.returncode != 0:
        msg = proc.stderr.strip() or proc.stdout.strip() or f"gh exited with {proc.returncode}"
        raise RuntimeError(f"gh {' '.join(args)}: {msg}")
    return proc


def run_gh_json(args):
    proc = run_gh(args, check=True)
    text = proc.stdout.strip()
    return json.loads(text) if text else []


def cmd_branch_name(args):
    if args.type not in ALLOWED_BRANCH_TYPES:
        print(f"error: unsupported type '{args.type}', expected one of: {', '.join(ALLOWED_BRANCH_TYPES)}", file=sys.stderr)
        return 2
    slug = re.sub(r"[^a-z0-9-]+", "-", args.slug.strip().lower()).strip("-")
    slug = re.sub(r"-{2,}", "-", slug)
    if not slug or not SLUG_RE.fullmatch(slug):
        print(f"error: invalid topic slug '{args.slug}'", file=sys.stderr)
        return 2
    print(f"{args.type}/{slug}")
    return 0


def get_pr_info(pr_ref):
    return run_gh_json(["pr", "view", str(pr_ref), "--json", "number,url,headRefName,headRefOid,baseRefName,state"])


def get_commit_runs(branch, head_sha):
    runs = run_gh_json([
        "run", "list",
        "--branch", branch,
        "--limit", "30",
        "--json", "databaseId,workflowName,status,conclusion,headSha,url",
    ])
    if head_sha:
        runs = [r for r in runs if r.get("headSha") == head_sha]
    return runs


def cancel_active_runs(runs):
    cancelled = []
    for r in runs:
        if (r.get("status") or "").lower() in ACTIVE_STATUSES:
            run_id = str(r["databaseId"])
            proc = run_gh(["run", "cancel", run_id], check=False)
            if proc.returncode == 0:
                cancelled.append((run_id, r.get("workflowName", "unknown")))
                print(f"[pr-watch] cancelled active run {run_id} ({r.get('workflowName', 'unknown')})", flush=True)
            else:
                print(f"[pr-watch] failed to cancel run {run_id}: {proc.stderr.strip()}", file=sys.stderr, flush=True)
    return cancelled


def dump_failed_logs(failed_runs, tail_lines):
    for r in failed_runs:
        run_id = str(r["databaseId"])
        wf = r.get("workflowName", "unknown")
        print(f"\n========== FAILED RUN {run_id}: {wf} ==========", flush=True)
        print(f"URL: {r.get('url', '')}", flush=True)
        proc = run_gh(["run", "view", run_id, "--log-failed"], check=False)
        output = proc.stdout if proc.returncode == 0 else (proc.stderr or proc.stdout)
        lines = output.splitlines()
        if tail_lines > 0 and len(lines) > tail_lines:
            print(f"... (showing last {tail_lines} of {len(lines)} lines) ...", flush=True)
            lines = lines[-tail_lines:]
        print("\n".join(lines), flush=True)


def cmd_cancel(args):
    branch = args.branch
    head_sha = args.sha
    if args.pr:
        info = get_pr_info(args.pr)
        branch = info["headRefName"]
        head_sha = head_sha or info["headRefOid"]
    if not branch:
        print("error: specify --pr or --branch", file=sys.stderr)
        return 2
    runs = get_commit_runs(branch, head_sha)
    cancelled = cancel_active_runs(runs)
    print(f"[pr-watch] cancelled {len(cancelled)} active run(s) on {branch}" + (f"@{head_sha[:8]}" if head_sha else ""))
    return 0


def cmd_watch(args):
    info = get_pr_info(args.pr)
    pr_num = info["number"]
    branch = info["headRefName"]
    head_sha = info["headRefOid"]
    print(f"[pr-watch] watching PR #{pr_num} ({branch}@{head_sha[:8]} -> {info['baseRefName']}): {info['url']}", flush=True)

    deadline = time.monotonic() + args.timeout if args.timeout > 0 else None
    seen_any = False
    empty_polls = 0

    while True:
        runs = get_commit_runs(branch, head_sha)
        if not runs:
            empty_polls += 1
            if empty_polls > args.startup_grace_polls and not seen_any:
                print(f"[pr-watch] no workflow runs appeared for {branch}@{head_sha[:8]} after {empty_polls} polls", flush=True)
                return 2
            print(f"[pr-watch] waiting for workflow runs to start ({empty_polls})...", flush=True)
        else:
            seen_any = True
            failed = [r for r in runs if (r.get("conclusion") or "").lower() in FAILURE_CONCLUSIONS]
            active = [r for r in runs if (r.get("status") or "").lower() in ACTIVE_STATUSES]
            passed = [r for r in runs if (r.get("conclusion") or "").lower() in {"success", "skipped", "neutral"}]
            cancelled = [r for r in runs if (r.get("conclusion") or "").lower() == "cancelled"]

            summary = ", ".join(
                f"{r.get('workflowName')}={r.get('conclusion') or r.get('status')}"
                for r in sorted(runs, key=lambda x: x.get("workflowName", ""))
            )
            print(f"[pr-watch] {len(passed)} passed, {len(failed)} failed, {len(active)} active, {len(cancelled)} cancelled | {summary}", flush=True)

            if failed:
                if args.fail_fast and active:
                    cancel_active_runs(active)
                dump_failed_logs(failed, args.log_tail)
                return 1

            if not active:
                if cancelled and not passed:
                    print("[pr-watch] all runs were cancelled", flush=True)
                    return 3
                print(f"[pr-watch] ALL CHECKS PASSED for PR #{pr_num} ({head_sha[:8]})", flush=True)
                return 0

        if deadline is not None and time.monotonic() >= deadline:
            print(f"[pr-watch] timed out after {args.timeout}s waiting for PR #{pr_num}", file=sys.stderr, flush=True)
            return 4

        time.sleep(args.interval)


def main():
    parser = argparse.ArgumentParser(description="SkyEngine GitHub PR branch & fail-fast CI watcher")
    sub = parser.add_subparsers(dest="command", required=True)

    p_branch = sub.add_parser("branch-name", help="Validate and print unified branch name (<type>/<kebab-slug>)")
    p_branch.add_argument("--type", required=True, help=f"Branch prefix ({', '.join(ALLOWED_BRANCH_TYPES)})")
    p_branch.add_argument("--slug", required=True, help="Short kebab-case topic")
    p_branch.set_defaults(func=cmd_branch_name)

    p_cancel = sub.add_parser("cancel", help="Cancel all active workflow runs for a PR or branch/SHA")
    p_cancel.add_argument("--pr", help="PR number or URL")
    p_cancel.add_argument("--branch", help="Branch name (if --pr omitted)")
    p_cancel.add_argument("--sha", help="Optional exact head commit SHA")
    p_cancel.set_defaults(func=cmd_cancel)

    p_watch = sub.add_parser("watch", help="Watch PR CI runs; fail-fast cancels sibling runs and dumps failed logs")
    p_watch.add_argument("--pr", required=True, help="PR number or URL")
    p_watch.add_argument("--interval", type=int, default=20, help="Poll interval in seconds (default: 20)")
    p_watch.add_argument("--timeout", type=int, default=3600, help="Overall timeout in seconds (default: 3600)")
    p_watch.add_argument("--startup-grace-polls", type=int, default=6, help="Polls to wait for initial runs (default: 6)")
    p_watch.add_argument("--log-tail", type=int, default=120, help="Failed log tail lines per run (default: 120)")
    p_watch.add_argument("--no-fail-fast", dest="fail_fast", action="store_false", help="Do not cancel sibling runs on failure")
    p_watch.set_defaults(func=cmd_watch, fail_fast=True)

    args = parser.parse_args()
    try:
        return args.func(args)
    except RuntimeError as exc:
        print(f"[pr-watch] error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
