"""Shared helpers for packaging, verifying, and fetching prebuilt third-party SDKs.

Pure Python standard library only so CI and developer environments can fetch and
verify prebuilt third-party archives without installing extra pip dependencies.
"""

from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zipfile


REPO_ROOT = Path(__file__).resolve().parent.parent
PREBUILT_CONFIG_RELPATH = Path('cmake/thirdparty_prebuilt.json')
THIRDPARTY_MANIFEST_RELPATH = Path('cmake/thirdparty.json')

METADATA_FILE = 'build_metadata.json'
PREBUILT_MANIFEST_FILE = 'prebuilt_manifest.json'

SUPPORTED_PLATFORMS = ('Win32', 'MacOS-x86', 'MacOS-arm', 'Android', 'HarmonyOS', 'IOS', 'Linux')
SUPPORTED_CONFIGS = ('Debug', 'Release', 'All')
MACOS_ARCHITECTURES = {'MacOS-x86': 'x86_64', 'MacOS-arm': 'arm64'}
IOS_BUILD_TARGETS = {
    'OS64': ('iphoneos', 'arm64'),
    'SIMULATOR64': ('iphonesimulator', 'x86_64'),
    'SIMULATORARM64': ('iphonesimulator', 'arm64'),
}
APPLE_PLATFORMS = ('MacOS-x86', 'MacOS-arm', 'IOS')
ELF_PLATFORMS = ('Linux', 'Android', 'HarmonyOS')
AR_ARCHIVE_MAGIC = b'!<arch>\n'
ELF_MAGIC = b'\x7fELF'
MACHO_MAGICS = {
    b'\xfe\xed\xfa\xce',
    b'\xce\xfa\xed\xfe',
    b'\xfe\xed\xfa\xcf',
    b'\xcf\xfa\xed\xfe',
    b'\xca\xfe\xba\xbe',
    b'\xbe\xba\xfe\xca',
    b'\xca\xfe\xba\xbf',
    b'\xbf\xba\xfe\xca',
}

# GitHub Release single-asset hard limit is 2 GiB.
GITHUB_RELEASE_LIMIT_BYTES = 2 * 1024 * 1024 * 1024
GITHUB_RELEASE_WARN_BYTES = int(1.8 * 1024 * 1024 * 1024)
DOWNLOAD_RETRY_DELAYS = (1, 3, 5)


def normalize_cmake_path(path):
    return str(Path(path).resolve()).replace('\\', '/')


def load_prebuilt_config(engine_root=REPO_ROOT):
    path = Path(engine_root) / PREBUILT_CONFIG_RELPATH
    return json.loads(path.read_text(encoding='utf-8'))


def load_thirdparty_packages(engine_root=REPO_ROOT):
    path = Path(engine_root) / THIRDPARTY_MANIFEST_RELPATH
    return json.loads(path.read_text(encoding='utf-8')).get('packages', [])


def _is_relevant_package_key_field(field, platform):
    if field in ('name', 'platforms'):
        return False
    if field.startswith('options_'):
        if field == f'options_{platform}':
            return True
        if platform == 'HarmonyOS' and field == 'options_Android':
            return True
        return False
    return True


def compute_package_key(package, platform, definitions=None, engine_root=REPO_ROOT, ios_platform='OS64'):
    """Mirror python/third_party.py compute_package_key without importing GitPython."""
    relevant = {k: v for k, v in package.items() if _is_relevant_package_key_field(k, platform)}
    if package.get('dependencies'):
        if definitions is None:
            definitions = {item['name']: item for item in load_thirdparty_packages(engine_root)}
        relevant['dependency_keys'] = {
            dep_name: compute_package_key(
                definitions[dep_name],
                platform,
                definitions=definitions,
                engine_root=engine_root,
                ios_platform=ios_platform,
            )
            for dep_name in package['dependencies']
        }
    if platform in MACOS_ARCHITECTURES:
        relevant['macos_architecture'] = MACOS_ARCHITECTURES[platform]
    elif platform == 'IOS':
        sdk, arch = IOS_BUILD_TARGETS[ios_platform]
        relevant['ios_target'] = {'platform': ios_platform, 'sdk': sdk, 'architecture': arch}
    content = json.dumps(relevant, sort_keys=True)
    return hashlib.sha256(content.encode('utf-8')).hexdigest()[:16]


def resolve_exclude_set(prebuilt_config, extra_exclude=None, include_optional=False):
    excluded = set() if include_optional else set(prebuilt_config.get('default_exclude', []))
    if extra_exclude:
        excluded.update(extra_exclude)
    return excluded


def select_prebuilt_packages(packages, platform, excluded=None):
    excluded = set(excluded or ())
    selected = []
    for pkg in packages:
        name = pkg.get('name', '')
        if not name or name in excluded:
            continue
        platforms = pkg.get('platforms')
        if platforms and platform not in platforms:
            continue
        selected.append(pkg)
    return selected


def archive_filename(prebuilt_config, version, platform, build_config):
    pattern = prebuilt_config.get('archive_pattern', 'sky_3rd_{version}_{platform}_{config}.zip')
    return pattern.format(version=version, platform=platform, config=build_config)


def release_download_url(repo, version, filename):
    return f'https://github.com/{repo}/releases/download/{version}/{filename}'


def compute_file_sha256(file_path):
    digest = hashlib.sha256()
    with open(file_path, 'rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def write_sha256_file(archive_path):
    archive_path = Path(archive_path)
    digest = compute_file_sha256(archive_path)
    sha_path = archive_path.with_name(archive_path.name + '.sha256')
    sha_path.write_text(f'{digest}  {archive_path.name}\n', encoding='utf-8')
    return sha_path, digest


def parse_sha256_text(text):
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped:
            continue
        token = stripped.split()[0]
        if len(token) == 64:
            return token.lower()
    raise ValueError('invalid sha256 file format')


def should_include_package_file(pkg_name, rel_path, platform, build_config, install_layout=None, include_pdb=False):
    """Filter files inside <output>/<platform>/<pkg_name> for prebuilt packaging."""
    parts = [part.lower() for part in Path(rel_path).parts]
    if not parts:
        return False

    if not include_pdb and parts[-1].endswith('.pdb'):
        return False

    # Finddxcompiler.cmake only consumes include/ and bin/{dxcompiler,dxil}.dll;
    # LLVM static libraries under lib/ are unused and inflate Win32 archives.
    if pkg_name == 'dxcompiler' and platform == 'Win32' and parts[0] == 'lib':
        return False

    if install_layout == 'config-prefix':
        if build_config != 'All' and parts[0] in ('debug', 'release') and parts[0] != build_config.lower():
            return False
        return True

    if build_config != 'All' and len(parts) >= 2 and parts[0] == 'lib' and parts[1] in ('debug', 'release'):
        return parts[1] == build_config.lower()

    return True


def _validate_package_symlink(entry_path, root_dir, label):
    link_target = os.readlink(entry_path)
    if not link_target or Path(link_target).is_absolute():
        return f'unsafe symlink in {label}: {entry_path} -> {link_target}'
    resolved = entry_path.resolve()
    if not resolved.exists():
        return f'broken symlink in {label}: {entry_path} -> {link_target}'
    if not resolved.is_relative_to(root_dir.resolve()):
        return f'symlink escapes {label}: {entry_path} -> {link_target}'
    return None


def collect_package_files(platform_root, package, platform, build_config, include_pdb=False, intermediate_root=None):
    """Return list of (source_path, archive_rel_posix) for one package."""
    name = package['name']
    if package.get('is_tool'):
        tool_root = Path(intermediate_root or (Path(platform_root).parent / 'intermediate')) / name
        if not tool_root.is_dir():
            return [], f'tool directory missing: {tool_root}'
        collected = []
        for file_path in sorted(tool_root.rglob('*')):
            rel = file_path.relative_to(tool_root)
            if '.git' in rel.parts:
                continue
            if file_path.is_symlink():
                err = _validate_package_symlink(file_path, tool_root, name)
                if err:
                    return [], err
                if file_path.resolve().is_dir():
                    continue
            elif not file_path.is_file():
                continue
            collected.append((file_path, (Path('_tools') / name / rel).as_posix()))
        return collected, None

    pkg_dir = Path(platform_root) / name
    if not pkg_dir.is_dir():
        return [], f'package directory missing: {pkg_dir}'

    install_layout = package.get('install_layout')
    collected = []
    for file_path in sorted(pkg_dir.rglob('*')):
        is_link = file_path.is_symlink()
        if not is_link and not file_path.is_file():
            continue
        rel = file_path.relative_to(pkg_dir)
        if not should_include_package_file(
            name,
            rel,
            platform,
            build_config,
            install_layout=install_layout,
            include_pdb=include_pdb,
        ):
            continue
        if is_link:
            err = _validate_package_symlink(file_path, pkg_dir, name)
            if err:
                return [], err
            if file_path.resolve().is_dir():
                continue
        collected.append((file_path, (Path(name) / rel).as_posix()))

    if not collected:
        return [], f'no files matched for {name} ({build_config}) under {pkg_dir}'

    if (
        build_config in ('Debug', 'Release')
        and not package.get('header_only')
        and not package.get('custom_only')
        and not (name == 'dxcompiler' and platform == 'Win32')
        and install_layout != 'config-prefix'
    ):
        expected_prefix = f'{name}/lib/{build_config}/'.lower()
        has_config_lib = any(arc.lower().startswith(expected_prefix) for _, arc in collected)
        has_split_lib_dirs = (pkg_dir / 'lib' / 'Debug').is_dir() or (pkg_dir / 'lib' / 'Release').is_dir()
        if not has_config_lib and has_split_lib_dirs:
            return [], f'missing lib/{build_config} artifacts for {name} under {pkg_dir}'

    return collected, None


def write_cmake_cache(output_root, platform, engine_root=REPO_ROOT):
    """Write thirdparty_cache_<platform>.cmake matching python/third_party.py."""
    output_root = Path(output_root)
    output_root.mkdir(parents=True, exist_ok=True)
    cache_path = output_root / f'thirdparty_cache_{platform}.cmake'
    platform_root = output_root / platform
    lines = [
        '# Auto-generated by python/third_party_prebuilt.py',
        '# Do not edit manually.',
        f'set(SKY_THIRD_PARTY_PLATFORM "{platform}" CACHE STRING "SkyEngine third-party platform" FORCE)',
        f'set(SKY_THIRD_PARTY_ENGINE_ROOT "{normalize_cmake_path(engine_root)}" CACHE PATH "SkyEngine root" FORCE)',
        f'set(SKY_THIRD_PARTY_OUTPUT_ROOT "{normalize_cmake_path(output_root)}" CACHE PATH "SkyEngine third-party output root" FORCE)',
        f'set(SKY_THIRD_PARTY_{platform}_PATH "{normalize_cmake_path(platform_root)}" CACHE PATH "SkyEngine third-party path for {platform}" FORCE)',
        f'set(3RD_PATH "{normalize_cmake_path(platform_root)}" CACHE PATH "SkyEngine 3rd path" FORCE)',
        '',
    ]
    cache_path.write_text('\n'.join(lines), encoding='utf-8')
    return cache_path


def verify_platform_packages(
    output_root,
    platform,
    build_config,
    engine_root=REPO_ROOT,
    excluded=None,
    intermediate_root=None,
):
    """Validate extracted/built platform directory against cmake/thirdparty.json.

    Returns (ok_packages, issues) where issues is a list of (pkg_name, state, detail).
    """
    output_root = Path(output_root)
    platform_root = output_root / platform
    meta_path = platform_root / METADATA_FILE
    packages = load_thirdparty_packages(engine_root)
    definitions = {item['name']: item for item in packages}
    selected = select_prebuilt_packages(packages, platform, excluded=excluded)

    if not meta_path.is_file():
        return [], [(METADATA_FILE, 'MISSING', f'metadata not found: {meta_path}')]

    metadata = json.loads(meta_path.read_text(encoding='utf-8'))
    ok_packages = []
    issues = []

    for pkg in selected:
        name = pkg['name']
        expected_key = compute_package_key(pkg, platform, definitions=definitions, engine_root=engine_root)
        entry = metadata.get(name)
        if not entry:
            issues.append((name, 'MISSING', 'absent from build_metadata.json'))
            continue
        if entry.get('key') != expected_key or entry.get('platform') != platform:
            issues.append((name, 'STALE', f"meta={entry.get('key')} expected={expected_key}"))
            continue
        files, err = collect_package_files(
            platform_root,
            pkg,
            platform,
            build_config,
            include_pdb=True,
            intermediate_root=intermediate_root,
        )
        if err or not files:
            issues.append((name, 'INVALID', err or 'empty package output'))
            continue
        ok_packages.append(name)

    return ok_packages, issues


def _find_ndk_llvm_strip():
    candidates = []
    for env_key in ('ANDROID_NDK_HOME', 'ANDROID_NDK_ROOT'):
        val = os.environ.get(env_key)
        if val:
            candidates.append(Path(val))
    sdk_root = os.environ.get('ANDROID_HOME') or os.environ.get('ANDROID_SDK_ROOT')
    if sdk_root:
        ndk_parent = Path(sdk_root) / 'ndk'
        if ndk_parent.is_dir():
            candidates.extend(sorted(ndk_parent.iterdir(), reverse=True))
    exe_name = 'llvm-strip.exe' if os.name == 'nt' else 'llvm-strip'
    for ndk_dir in candidates:
        prebuilt = ndk_dir / 'toolchains/llvm/prebuilt'
        if not prebuilt.is_dir():
            continue
        for host_dir in sorted(prebuilt.iterdir()):
            tool = host_dir / 'bin' / exe_name
            if tool.is_file():
                return str(tool)
    return shutil.which('llvm-strip')


def _find_ohos_llvm_strip(ohos_sdk=None):
    sdk = ohos_sdk or os.environ.get('OHOS_SDK_NATIVE')
    if sdk:
        exe_name = 'llvm-strip.exe' if os.name == 'nt' else 'llvm-strip'
        tool = Path(sdk) / 'llvm/bin' / exe_name
        if tool.is_file():
            return str(tool)
    return shutil.which('llvm-strip')


def resolve_strip_tool(platform, ohos_sdk=None):
    """Return (mode, strip_exe, codesign_exe) for stripping embedded debug sections."""
    if platform in APPLE_PLATFORMS:
        if sys.platform != 'darwin':
            return None, None, None
        strip_exe = shutil.which('strip')
        if not strip_exe:
            return None, None, None
        return 'apple', strip_exe, shutil.which('codesign')
    if platform == 'Android':
        strip_exe = _find_ndk_llvm_strip()
        return ('elf', strip_exe, None) if strip_exe else (None, None, None)
    if platform == 'HarmonyOS':
        strip_exe = _find_ohos_llvm_strip(ohos_sdk=ohos_sdk)
        return ('elf', strip_exe, None) if strip_exe else (None, None, None)
    if platform == 'Linux':
        strip_exe = shutil.which('llvm-strip') or (shutil.which('strip') if sys.platform.startswith('linux') else None)
        return ('elf', strip_exe, None) if strip_exe else (None, None, None)
    return None, None, None


def classify_strippable_binary(file_path, strip_mode):
    """Return 'archive' or 'shared' if file_path is a real binary matching strip_mode, else None."""
    path = Path(file_path)
    if path.is_symlink():
        return None
    name = path.name.lower()
    if strip_mode == 'apple':
        is_archive = name.endswith('.a')
        is_shared = name.endswith('.dylib')
    elif strip_mode == 'elf':
        is_archive = name.endswith('.a')
        is_shared = name.endswith('.so') or '.so.' in name
    else:
        return None

    if not (is_archive or is_shared):
        return None

    try:
        with open(path, 'rb') as stream:
            header = stream.read(8)
    except OSError:
        return None

    if is_archive and header.startswith(AR_ARCHIVE_MAGIC):
        return 'archive'
    if is_shared:
        if strip_mode == 'apple' and len(header) >= 4 and header[:4] in MACHO_MAGICS:
            return 'shared'
        if strip_mode == 'elf' and header.startswith(ELF_MAGIC):
            return 'shared'
    return None


def strip_debug_copy(src_path, dst_path, strip_mode, binary_kind, strip_exe, codesign_exe=None):
    """Copy src_path to dst_path and strip embedded debug info without mutating src_path."""
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src_path, dst_path)
    # Static libs from read-only installs may lack owner write bit needed by strip.
    if os.name != 'nt':
        os.chmod(dst_path, dst_path.stat().st_mode | 0o200)

    if strip_mode == 'apple':
        cmd = [strip_exe, '-S', str(dst_path)]
    elif strip_mode == 'elf':
        cmd = [strip_exe, '--strip-debug', str(dst_path)]
    else:
        raise ValueError(f'unsupported strip mode: {strip_mode}')

    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f'strip failed for {src_path}: {res.stderr.strip() or res.stdout.strip()}')

    if strip_mode == 'apple' and binary_kind == 'shared' and codesign_exe:
        sign = subprocess.run([codesign_exe, '--force', '--sign', '-', str(dst_path)], capture_output=True, text=True)
        if sign.returncode != 0:
            raise RuntimeError(f'codesign failed for {src_path}: {sign.stderr.strip() or sign.stdout.strip()}')

    if os.name != 'nt':
        os.chmod(dst_path, Path(src_path).stat().st_mode)
    return dst_path


def pack_platform_archive(
    output_root,
    platform,
    archive_path,
    version,
    build_config,
    engine_root=REPO_ROOT,
    excluded=None,
    include_pdb=False,
    strip_debug=None,
    ohos_sdk=None,
    allow_stale=False,
    allow_oversize=False,
    intermediate_root=None,
    compresslevel=6,
):
    """Pack selected packages from <output_root>/<platform> into a versioned zip."""
    output_root = Path(output_root)
    platform_root = output_root / platform
    archive_path = Path(archive_path)
    want_strip = (not include_pdb) if strip_debug is None else bool(strip_debug)
    strip_mode, strip_exe, codesign_exe = resolve_strip_tool(platform, ohos_sdk=ohos_sdk) if want_strip else (None, None, None)

    packages = load_thirdparty_packages(engine_root)
    definitions = {item['name']: item for item in packages}
    selected = select_prebuilt_packages(packages, platform, excluded=excluded)
    if not selected:
        raise RuntimeError(f'no third-party packages selected for platform {platform}')

    meta_path = platform_root / METADATA_FILE
    existing_meta = json.loads(meta_path.read_text(encoding='utf-8')) if meta_path.is_file() else {}

    filtered_metadata = {}
    manifest_packages = {}
    package_entries = []
    errors = []

    for pkg in selected:
        name = pkg['name']
        expected_key = compute_package_key(pkg, platform, definitions=definitions, engine_root=engine_root)
        meta_entry = existing_meta.get(name)
        if not allow_stale:
            if not meta_entry:
                errors.append(f'{name}: missing from {meta_path}')
                continue
            if meta_entry.get('key') != expected_key or meta_entry.get('platform') != platform:
                errors.append(
                    f"{name}: stale build metadata (local={meta_entry.get('key')}, expected={expected_key})"
                )
                continue

        files, err = collect_package_files(
            platform_root,
            pkg,
            platform,
            build_config,
            include_pdb=include_pdb,
            intermediate_root=intermediate_root,
        )
        if err:
            errors.append(f'{name}: {err}')
            continue

        filtered_metadata[name] = {'key': expected_key, 'platform': platform}
        manifest_packages[name] = {
            'key': expected_key,
            'tag': pkg.get('tag', ''),
            'commit': pkg.get('commit', ''),
            'header_only': bool(pkg.get('header_only', False)),
            'file_count': len(files),
        }
        package_entries.append((name, files))

    if errors:
        joined = '\n  - '.join(errors)
        raise RuntimeError(f'cannot pack {platform} ({build_config}) due to validation errors:\n  - {joined}')

    prebuilt_manifest = {
        'schema_version': 1,
        'version': version,
        'platform': platform,
        'config': build_config,
        'excluded': sorted(set(excluded or ())),
        'include_pdb': bool(include_pdb),
        'strip_debug': bool(strip_mode),
        'created_at': datetime.now(timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
        'packages': manifest_packages,
    }

    archive_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = archive_path.with_suffix(archive_path.suffix + '.tmp')
    if tmp_path.exists():
        tmp_path.unlink()

    stats = []
    stripped_files = 0
    saved_raw_bytes = 0
    with tempfile.TemporaryDirectory(prefix='sky_3rd_strip_') as strip_tmp:
        strip_root = Path(strip_tmp)
        with zipfile.ZipFile(tmp_path, 'w', compression=zipfile.ZIP_DEFLATED, compresslevel=compresslevel) as zf:
            for name, files in package_entries:
                raw_bytes = 0
                comp_bytes = 0
                for src_path, arc_name in files:
                    if src_path.is_symlink():
                        link_target = os.readlink(src_path)
                        link_info = zipfile.ZipInfo(arc_name)
                        link_info.create_system = 3
                        link_info.external_attr = (stat.S_IFLNK | 0o777) << 16
                        link_info.compress_type = zipfile.ZIP_DEFLATED
                        zf.writestr(link_info, link_target.encode('utf-8'))
                    else:
                        write_path = src_path
                        if strip_mode:
                            binary_kind = classify_strippable_binary(src_path, strip_mode)
                            if binary_kind:
                                staged_copy = strip_root / arc_name
                                orig_size = Path(src_path).stat().st_size
                                write_path = strip_debug_copy(
                                    src_path,
                                    staged_copy,
                                    strip_mode,
                                    binary_kind,
                                    strip_exe,
                                    codesign_exe=codesign_exe,
                                )
                                stripped_files += 1
                                saved_raw_bytes += max(0, orig_size - write_path.stat().st_size)
                        zf.write(write_path, arc_name)
                        if write_path != src_path and write_path.exists():
                            write_path.unlink()
                    info = zf.getinfo(arc_name)
                    raw_bytes += info.file_size
                    comp_bytes += info.compress_size
                stats.append({'name': name, 'files': len(files), 'raw_bytes': raw_bytes, 'compressed_bytes': comp_bytes})

            zf.writestr(METADATA_FILE, json.dumps(filtered_metadata, indent=2, ensure_ascii=False) + '\n')
            zf.writestr(PREBUILT_MANIFEST_FILE, json.dumps(prebuilt_manifest, indent=2, ensure_ascii=False) + '\n')

    os.replace(tmp_path, archive_path)
    total_size = archive_path.stat().st_size
    if total_size >= GITHUB_RELEASE_LIMIT_BYTES and not allow_oversize:
        raise RuntimeError(
            f'archive {archive_path.name} is {total_size / (1024 ** 3):.2f} GiB, '
            f'exceeding GitHub Releases 2 GiB single-asset limit'
        )

    sha_path, sha256 = write_sha256_file(archive_path)
    return {
        'archive_path': archive_path,
        'sha256_path': sha_path,
        'sha256': sha256,
        'size_bytes': total_size,
        'warn_oversize': total_size >= GITHUB_RELEASE_WARN_BYTES,
        'stripped_files': stripped_files,
        'saved_raw_bytes': saved_raw_bytes,
        'stats': stats,
        'manifest': prebuilt_manifest,
    }


def extract_archive_safely(archive_path, platform_root, intermediate_root=None):
    """Extract a prebuilt zip into platform_root, rejecting path traversal."""
    platform_root = Path(platform_root).resolve()
    intermediate_root = Path(intermediate_root or (platform_root.parent / 'intermediate')).resolve()

    staging_root = platform_root.parent / f'.{platform_root.name}.extract_tmp'
    if staging_root.exists():
        shutil.rmtree(staging_root)
    staging_root.mkdir(parents=True, exist_ok=True)

    try:
        staging_resolved = staging_root.resolve()
        with zipfile.ZipFile(archive_path, 'r') as zf:
            for member in zf.infolist():
                rel = Path(member.filename)
                if rel.is_absolute() or '..' in rel.parts:
                    raise RuntimeError(f'unsafe archive entry: {member.filename}')
                if member.is_dir():
                    continue
                if rel.parts and rel.parts[0] == '_tools':
                    base_root = intermediate_root
                    rel_under_base = Path(*rel.parts[1:])
                else:
                    base_root = staging_resolved
                    rel_under_base = rel
                target = Path(os.path.normpath(base_root / rel_under_base))
                if not target.is_relative_to(base_root):
                    raise RuntimeError(f'unsafe archive entry: {member.filename}')
                # Reject traversal through any pre-existing symlinked parent directory.
                cursor = base_root
                for parent_part in target.relative_to(base_root).parts[:-1]:
                    cursor = cursor / parent_part
                    if cursor.is_symlink():
                        raise RuntimeError(f'unsafe symlinked directory in archive: {member.filename}')
                target.parent.mkdir(parents=True, exist_ok=True)
                mode_bits = member.external_attr >> 16
                if stat.S_ISLNK(mode_bits):
                    link_target = zf.read(member).decode('utf-8')
                    if not link_target or Path(link_target).is_absolute():
                        raise RuntimeError(f'unsafe symlink target in archive: {member.filename} -> {link_target}')
                    link_dest = Path(os.path.normpath(target.parent / link_target))
                    if not link_dest.is_relative_to(base_root):
                        raise RuntimeError(f'unsafe symlink target escapes root: {member.filename} -> {link_target}')
                    if os.name == 'nt':
                        raise RuntimeError(f'cannot extract POSIX symlink on Windows: {member.filename}')
                    if target.exists() or target.is_symlink():
                        target.unlink()
                    os.symlink(link_target, target)
                    continue
                if target.is_symlink():
                    target.unlink()
                with zf.open(member, 'r') as src, open(target, 'wb') as dst:
                    shutil.copyfileobj(src, dst, length=1024 * 1024)
                if os.name != 'nt':
                    mode = mode_bits & 0o777
                    if mode:
                        os.chmod(target, mode)

        if platform_root.exists():
            shutil.rmtree(platform_root)
        shutil.move(str(staging_root), str(platform_root))
    finally:
        if staging_root.exists():
            shutil.rmtree(staging_root)


def download_file(url, dest_path, token=None):
    """Download url to dest_path with retries and atomic rename."""
    dest_path = Path(dest_path)
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = dest_path.with_suffix(dest_path.suffix + '.part')

    headers = {'User-Agent': 'SkyEngine-ThirdParty-Fetch/1.0'}
    if token:
        headers['Authorization'] = f'Bearer {token}'

    last_error = None
    for attempt, delay in enumerate((0, *DOWNLOAD_RETRY_DELAYS), start=1):
        if delay:
            print(f'[download] retry {attempt}/{len(DOWNLOAD_RETRY_DELAYS) + 1} after {delay}s: {url}')
            time.sleep(delay)
        try:
            req = urllib.request.Request(url, headers=headers)
            with urllib.request.urlopen(req, timeout=120) as resp, open(tmp_path, 'wb') as out:
                shutil.copyfileobj(resp, out, length=1024 * 1024)
            os.replace(tmp_path, dest_path)
            return dest_path
        except (urllib.error.URLError, TimeoutError, OSError) as err:
            last_error = err
            if tmp_path.exists():
                tmp_path.unlink()
            print(f'[download] attempt {attempt} failed: {err}')

    raise RuntimeError(f'failed to download {url}: {last_error}')
