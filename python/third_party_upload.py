"""Build (optional), package, and upload prebuilt SkyEngine third-party SDK archives to GitHub Releases.

Examples:
  # Package existing Win32 Debug output only (inspect size breakdown without uploading)
  python python/third_party_upload.py -p Win32 -o D:/Code/Engine/sky_3rd --package-only

  # One-click build and upload Android arm64-v8a Debug archive to v1.0.0
  python python/third_party_upload.py -p Android -o D:/Code/Engine/sky_3rd --build --clobber

  # One-click build and upload both Debug and Release archives for a platform
  python python/third_party_upload.py -p Android -o D:/Code/Engine/sky_3rd --build --config Debug,Release --clobber
"""

import argparse
from pathlib import Path
import shutil
import subprocess
import sys

from third_party_prebuilt import (
    REPO_ROOT,
    SUPPORTED_CONFIGS,
    SUPPORTED_PLATFORMS,
    archive_filename,
    load_prebuilt_config,
    load_thirdparty_packages,
    pack_platform_archive,
    resolve_exclude_set,
    select_prebuilt_packages,
)


def parse_upload_configs(raw):
    items = [item.strip() for item in (raw or 'Debug').split(',') if item.strip()]
    if not items or any(item not in SUPPORTED_CONFIGS for item in items):
        raise ValueError(f'--config must be one or more of {SUPPORTED_CONFIGS} (comma-separated); got {raw!r}')
    if 'All' in items and len(items) > 1:
        raise ValueError('--config All cannot be combined with Debug/Release')
    return list(dict.fromkeys(items))


def parse_args(argv=None):
    config = load_prebuilt_config(REPO_ROOT)
    parser = argparse.ArgumentParser(description='Build (optional), pack, and upload prebuilt SkyEngine third-party archive')
    parser.add_argument('-p', '--platform', required=True, choices=SUPPORTED_PLATFORMS, help='Target platform')
    parser.add_argument('-o', '--output', required=True, help='Third-party output root (parent of <platform>)')
    parser.add_argument('-i', '--intermediate', help='Third-party intermediate root (defaults to <output>/intermediate)')
    parser.add_argument('-e', '--engine', default=str(REPO_ROOT), help='SkyEngine root directory')
    parser.add_argument('--build', action='store_true',
                        help='Build missing/stale required packages via python/third_party.py before packing')
    parser.add_argument('-j', '--jobs', type=int, default=0, help='Parallel build jobs for --build (0=auto)')
    parser.add_argument('-f', '--force', action='store_true', help='Force rebuild when used with --build')
    parser.add_argument('--ios-platform', choices=['OS64', 'SIMULATOR64', 'SIMULATORARM64'],
                        help='iOS SDK/architecture for --build (IOS only)')
    parser.add_argument('--ohos-sdk', help='HarmonyOS native SDK root for --build (HarmonyOS only)')
    parser.add_argument('--config', default=config.get('default_config', 'Debug'),
                        help='Build configuration(s) to build/pack, e.g. Debug, Release, Debug,Release, or All (default: Debug)')
    parser.add_argument('--version', default=config.get('version', 'v1.0.0'), help='Release tag / SDK version')
    parser.add_argument('--repo', default=config.get('repo', 'Zhuyin-Graphics/SkyEngine-3RD'),
                        help='GitHub repository (owner/name) hosting prebuilt Releases')
    parser.add_argument('--stage-dir', help='Directory for staged zip and sha256 (default: <output>/_prebuilt_stage)')
    parser.add_argument('--exclude', action='append', default=[], help='Extra package name to exclude (repeatable)')
    parser.add_argument('--include-optional', action='store_true',
                        help='Include optional packages normally excluded by default_exclude')
    parser.add_argument('--include-pdb', action='store_true', help='Include .pdb files and keep embedded debug symbols')
    parser.add_argument('--no-strip-debug', action='store_true',
                        help='Keep embedded DWARF debug info in .a/.dylib/.so binaries during packaging')
    parser.add_argument('--allow-stale', action='store_true', help='Skip build_metadata.json freshness check')
    parser.add_argument('--allow-oversize', action='store_true', help='Allow archive >= 2 GiB (cannot upload to GitHub Releases)')
    parser.add_argument('--package-only', action='store_true', help='Build zip and sha256 locally without uploading')
    parser.add_argument('--clobber', action='store_true', help='Overwrite existing assets with the same name in the Release')
    parser.add_argument('--compress-level', type=int, default=6, choices=range(0, 10), help='Zip deflate compression level (0-9)')
    parser.add_argument('--dry-run', action='store_true', help='Print selected packages and planned actions without executing')
    args = parser.parse_args(argv)
    if args.ios_platform is not None and args.platform != 'IOS':
        parser.error('--ios-platform is only valid with --platform IOS')
    try:
        args.config_list = parse_upload_configs(args.config)
    except ValueError as err:
        parser.error(str(err))
    return args


def build_third_party_command(args, engine_root, excluded):
    if 'All' in args.config_list or set(args.config_list) == {'Debug', 'Release'}:
        configs_arg = 'Debug,Release'
    else:
        configs_arg = ','.join(args.config_list)
    cmd = [
        sys.executable,
        str(Path(engine_root) / 'python' / 'third_party.py'),
        '-p', args.platform,
        '-o', str(args.output),
        '-e', str(engine_root),
        '--configs', configs_arg,
    ]
    if args.intermediate:
        cmd.extend(['-i', str(args.intermediate)])
    if args.jobs:
        cmd.extend(['-j', str(args.jobs)])
    if args.force:
        cmd.append('-f')
    if args.ios_platform:
        cmd.extend(['--ios-platform', args.ios_platform])
    if args.ohos_sdk:
        cmd.extend(['--ohos-sdk', args.ohos_sdk])
    for pkg in sorted(excluded):
        cmd.extend(['--exclude', pkg])
    return cmd


def format_mb(num_bytes):
    return f'{num_bytes / (1024 * 1024):.1f} MB'


def print_size_report(result):
    print('\nPackage size breakdown (sorted by compressed size):')
    print(f"{'Package':<20} {'Files':>7} {'Raw':>12} {'Compressed':>12}")
    print('-' * 56)
    total_files = 0
    total_raw = 0
    total_comp = 0
    for item in sorted(result['stats'], key=lambda x: x['compressed_bytes'], reverse=True):
        total_files += item['files']
        total_raw += item['raw_bytes']
        total_comp += item['compressed_bytes']
        print(
            f"{item['name']:<20} {item['files']:>7} "
            f"{format_mb(item['raw_bytes']):>12} {format_mb(item['compressed_bytes']):>12}"
        )
    print('-' * 56)
    print(f"{'TOTAL':<20} {total_files:>7} {format_mb(total_raw):>12} {format_mb(result['size_bytes']):>12}")
    print(f"\nArchive : {result['archive_path']}")
    print(f"SHA-256 : {result['sha256']} ({result['sha256_path']})")
    if result.get('stripped_files'):
        print(f"Stripped: {result['stripped_files']} binaries (-{format_mb(result.get('saved_raw_bytes', 0))} raw)")
    if result['warn_oversize']:
        print('[warn] Archive is close to the 2 GiB GitHub Releases single-asset limit.')


def run_gh(cmd, check=True):
    return subprocess.run(cmd, check=check, text=True, capture_output=True)


def upload_to_github_release(repo, version, archive_path, sha_path, platform, build_config, clobber=False):
    gh = shutil.which('gh')
    if not gh:
        raise RuntimeError('GitHub CLI (gh) not found in PATH; install gh or use --package-only')

    auth = run_gh([gh, 'auth', 'status'], check=False)
    if auth.returncode != 0:
        raise RuntimeError(f'gh is not authenticated; run `gh auth login` first.\n{auth.stderr.strip()}')

    assets = [str(archive_path), str(sha_path)]
    view = run_gh([gh, 'release', 'view', version, '-R', repo], check=False)
    if view.returncode != 0:
        notes = (
            f'Prebuilt SkyEngine third-party SDK archives for {version}.\n\n'
            f'Initial asset: `{archive_path.name}` ({platform} / {build_config}).'
        )
        print(f'[upload] creating release {version} in {repo} and uploading {archive_path.name}...')
        cmd = [gh, 'release', 'create', version, *assets, '-R', repo, '--title', f'SkyEngine 3rdParty {version}', '--notes', notes]
        subprocess.run(cmd, check=True)
    else:
        print(f'[upload] uploading {archive_path.name} to existing release {version} in {repo}...')
        cmd = [gh, 'release', 'upload', version, *assets, '-R', repo]
        if clobber:
            cmd.append('--clobber')
        subprocess.run(cmd, check=True)

    print(f'[upload] done: https://github.com/{repo}/releases/tag/{version}')


def main(argv=None):
    args = parse_args(argv)
    engine_root = Path(args.engine).resolve()
    prebuilt_config = load_prebuilt_config(engine_root)
    excluded = resolve_exclude_set(
        prebuilt_config,
        extra_exclude=args.exclude,
        include_optional=args.include_optional,
    )
    packages = load_thirdparty_packages(engine_root)
    selected = select_prebuilt_packages(packages, args.platform, excluded=excluded)
    stage_dir = Path(args.stage_dir) if args.stage_dir else (Path(args.output) / '_prebuilt_stage')

    print(f'[upload] platform={args.platform} configs={",".join(args.config_list)} version={args.version} repo={args.repo}')
    print(f'[upload] selected ({len(selected)}): {", ".join(pkg["name"] for pkg in selected)}')
    if excluded:
        print(f'[upload] excluded ({len(excluded)}): {", ".join(sorted(excluded))}')

    if args.dry_run:
        if args.build:
            print(f'[dry-run] build : {" ".join(build_third_party_command(args, engine_root, excluded))}')
        for cfg in args.config_list:
            filename = archive_filename(prebuilt_config, args.version, args.platform, cfg)
            action = 'pack only' if args.package_only else f'pack + upload to {args.repo}@{args.version}'
            print(f'[dry-run] {cfg:<7}: {stage_dir / filename} ({action})')
        return 0

    if args.build:
        build_cmd = build_third_party_command(args, engine_root, excluded)
        print(f'\n[build] running: {" ".join(build_cmd)}')
        subprocess.run(build_cmd, check=True)

    for cfg in args.config_list:
        filename = archive_filename(prebuilt_config, args.version, args.platform, cfg)
        archive_path = stage_dir / filename
        print(f'\n[pack] platform={args.platform} config={cfg} version={args.version}')
        result = pack_platform_archive(
            output_root=args.output,
            platform=args.platform,
            archive_path=archive_path,
            version=args.version,
            build_config=cfg,
            engine_root=engine_root,
            excluded=excluded,
            include_pdb=args.include_pdb,
            strip_debug=not (args.include_pdb or args.no_strip_debug),
            ohos_sdk=args.ohos_sdk,
            allow_stale=args.allow_stale,
            allow_oversize=args.allow_oversize,
            intermediate_root=args.intermediate,
            compresslevel=args.compress_level,
        )
        print_size_report(result)

        if args.package_only:
            print(f'\n[pack] --package-only specified; skipped GitHub Release upload for {filename}.')
            continue

        upload_to_github_release(
            repo=args.repo,
            version=args.version,
            archive_path=result['archive_path'],
            sha_path=result['sha256_path'],
            platform=args.platform,
            build_config=cfg,
            clobber=args.clobber,
        )

    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as exc:
        print(f'[error] command failed with exit code {exc.returncode}', file=sys.stderr)
        sys.exit(exc.returncode or 1)
    except Exception as exc:
        print(f'[error] {exc}', file=sys.stderr)
        sys.exit(1)
