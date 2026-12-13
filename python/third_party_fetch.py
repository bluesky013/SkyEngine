"""Fetch and verify prebuilt SkyEngine third-party SDK archive from GitHub Releases.

Examples:
  # Fetch Win32 Debug archive pinned by cmake/thirdparty_prebuilt.json
  python python/third_party_fetch.py -p Win32 -o ./sky_3rd

  # Verify/extract from a local zip (offline testing)
  python python/third_party_fetch.py -p Win32 -o ./sky_3rd --local-archive path/to/sky_3rd_v1.0.0_Win32_Debug.zip
"""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from third_party_prebuilt import (
    REPO_ROOT,
    SUPPORTED_CONFIGS,
    SUPPORTED_PLATFORMS,
    archive_filename,
    compute_file_sha256,
    download_file,
    extract_archive_safely,
    load_prebuilt_config,
    parse_sha256_text,
    release_download_url,
    resolve_exclude_set,
    verify_platform_packages,
    write_cmake_cache,
)


def parse_args(argv=None):
    config = load_prebuilt_config(REPO_ROOT)
    parser = argparse.ArgumentParser(description='Fetch and verify prebuilt SkyEngine third-party SDK archive')
    parser.add_argument('-p', '--platform', required=True, choices=SUPPORTED_PLATFORMS, help='Target platform')
    parser.add_argument('-o', '--output', required=True, help='Third-party output root (parent of <platform>)')
    parser.add_argument('-i', '--intermediate', help='Third-party intermediate root (defaults to <output>/intermediate)')
    parser.add_argument('-e', '--engine', default=str(REPO_ROOT), help='SkyEngine root directory')
    parser.add_argument('--config', default=config.get('default_config', 'Debug'), choices=SUPPORTED_CONFIGS,
                        help='Build configuration to fetch (default: Debug)')
    parser.add_argument('--version', default=config.get('version', 'v1.0.0'), help='Release tag / SDK version')
    parser.add_argument('--repo', default=config.get('repo', 'Zhuyin-Graphics/SkyEngine-3RD'),
                        help='GitHub repository (owner/name) hosting prebuilt Releases')
    parser.add_argument('--exclude', action='append', default=[], help='Extra package name to exclude (repeatable)')
    parser.add_argument('--include-optional', action='store_true',
                        help='Verify optional packages normally excluded by default_exclude')
    parser.add_argument('--local-archive', help='Use a local zip file instead of downloading from GitHub Releases')
    parser.add_argument('--skip-sha256', action='store_true', help='Skip .sha256 verification')
    parser.add_argument('--force', action='store_true', help='Force re-download/re-extract even if local SDK is up to date')
    parser.add_argument('--fallback-build', action='store_true',
                        help='Invoke python/third_party.py to build missing/stale packages after extraction')
    return parser.parse_args(argv)


def fallback_build_packages(engine_root, platform, output_root, intermediate_root, package_names):
    script = Path(engine_root) / 'python/third_party.py'
    for pkg in package_names:
        cmd = [sys.executable, str(script), '-p', platform, '-o', str(output_root), '-e', str(engine_root), '-t', pkg]
        if intermediate_root:
            cmd.extend(['-i', str(intermediate_root)])
        print(f'[fetch] fallback building {pkg}: {" ".join(cmd)}')
        subprocess.run(cmd, check=True)


def verify_sha256(archive_path, sha_path):
    expected = parse_sha256_text(Path(sha_path).read_text(encoding='utf-8'))
    actual = compute_file_sha256(archive_path)
    if actual != expected:
        raise RuntimeError(f'SHA-256 mismatch for {archive_path.name}: expected {expected}, got {actual}')
    print(f'[fetch] SHA-256 verified: {actual[:16]}...')


def main(argv=None):
    args = parse_args(argv)
    engine_root = Path(args.engine).resolve()
    output_root = Path(args.output).resolve()
    platform_root = output_root / args.platform
    prebuilt_config = load_prebuilt_config(engine_root)
    excluded = resolve_exclude_set(
        prebuilt_config,
        extra_exclude=args.exclude,
        include_optional=args.include_optional,
    )

    if not args.force:
        ok_pkgs, issues = verify_platform_packages(
            output_root,
            args.platform,
            args.config,
            engine_root=engine_root,
            excluded=excluded,
            intermediate_root=args.intermediate,
        )
        if not issues:
            write_cmake_cache(output_root, args.platform, engine_root=engine_root)
            print(f'[fetch] up to date ({len(ok_pkgs)} packages verified under {platform_root})')
            return 0

    filename = archive_filename(prebuilt_config, args.version, args.platform, args.config)
    token = os.environ.get('GITHUB_TOKEN') or os.environ.get('GH_TOKEN')

    if args.local_archive:
        archive_path = Path(args.local_archive).resolve()
        if not archive_path.is_file():
            raise RuntimeError(f'local archive not found: {archive_path}')
        sha_path = archive_path.with_name(archive_path.name + '.sha256')
        if not args.skip_sha256 and sha_path.is_file():
            verify_sha256(archive_path, sha_path)
        print(f'[fetch] extracting local archive {archive_path} -> {platform_root}')
        extract_archive_safely(archive_path, platform_root, intermediate_root=args.intermediate)
    else:
        url = release_download_url(args.repo, args.version, filename)
        sha_url = url + '.sha256'
        with tempfile.TemporaryDirectory(prefix='sky_3rd_fetch_') as tmp_dir:
            tmp_root = Path(tmp_dir)
            archive_path = tmp_root / filename
            print(f'[fetch] downloading {url}')
            download_file(url, archive_path, token=token)
            if not args.skip_sha256:
                sha_path = tmp_root / (filename + '.sha256')
                print(f'[fetch] downloading {sha_url}')
                download_file(sha_url, sha_path, token=token)
                verify_sha256(archive_path, sha_path)
            print(f'[fetch] extracting {filename} -> {platform_root}')
            extract_archive_safely(archive_path, platform_root, intermediate_root=args.intermediate)

    ok_pkgs, issues = verify_platform_packages(
        output_root,
        args.platform,
        args.config,
        engine_root=engine_root,
        excluded=excluded,
        intermediate_root=args.intermediate,
    )
    if issues and args.fallback_build:
        stale_names = [name for name, _, _ in issues if name != 'build_metadata.json']
        fallback_build_packages(engine_root, args.platform, output_root, args.intermediate, stale_names)
        ok_pkgs, issues = verify_platform_packages(
            output_root,
            args.platform,
            args.config,
            engine_root=engine_root,
            excluded=excluded,
            intermediate_root=args.intermediate,
        )

    if issues:
        details = '\n  - '.join(f'{name} [{state}]: {detail}' for name, state, detail in issues)
        raise RuntimeError(
            f'prebuilt SDK verification failed for {args.platform} ({args.config}):\n  - {details}\n'
            f'Update cmake/thirdparty_prebuilt.json and upload a matching archive, '
            f'or rerun with --fallback-build.'
        )

    cache_path = write_cmake_cache(output_root, args.platform, engine_root=engine_root)
    print(f'[fetch] OK: {len(ok_pkgs)} packages ready at {platform_root} (cache: {cache_path})')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Exception as exc:
        print(f'[error] {exc}', file=sys.stderr)
        sys.exit(1)
