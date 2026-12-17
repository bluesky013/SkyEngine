#!/usr/bin/env python3
"""Run GPU-labelled tests on a machine with a real GPU/display backend.

Hosted CI is headless and skips the `gpu` label. This runner is the explicit
local/self-hosted gate for those tests; it does not replace the headless CI
selection.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys


def detect_default_config(build_dir: str) -> str | None:
    cache = Path(build_dir) / "CMakeCache.txt"
    if not cache.is_file():
        return None
    for line in cache.read_text(encoding="utf-8", errors="ignore").splitlines():
        if line.startswith("CMAKE_CONFIGURATION_TYPES:"):
            configs = [item.strip() for item in line.split("=", 1)[1].split(";") if item.strip()]
            if configs:
                return "Debug" if "Debug" in configs else configs[0]
            return None
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Run GPU-labelled CTest targets.")
    parser.add_argument(
        "--build-dir",
        default="cmake-build-debug",
        help="CMake build directory containing CTestTestfile.cmake (default: cmake-build-debug).",
    )
    parser.add_argument(
        "--config",
        default=None,
        help="Configuration for multi-config generators (auto-defaults to Debug when omitted on multi-config builds).",
    )
    parser.add_argument("--timeout", type=int, default=600, help="Per-test timeout in seconds.")
    parser.add_argument(
        "--list",
        action="store_true",
        help="Only list matching tests; do not execute them.",
    )
    args = parser.parse_args()

    config = args.config or detect_default_config(args.build_dir)
    command = ["ctest", "--test-dir", args.build_dir]
    if config:
        command += ["-C", config]
    command += ["--timeout", str(args.timeout)]
    if args.list:
        command.append("-N")
    else:
        command += ["--output-on-failure", "--no-tests=error"]
    command += ["-L", "^gpu$"]

    print("+ " + " ".join(command), flush=True)
    return subprocess.call(command)


if __name__ == "__main__":
    sys.exit(main())
