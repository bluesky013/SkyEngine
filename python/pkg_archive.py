"""Read-only .pkg asset volume packer (`resource.meta` + `resourceNNN.pkg`).

Container layout matches `PackageFileSystem` in engine/core:
  header(48) | 16-byte-aligned entry payloads | TOC
Header: magic[8]("SKYPGK1\\0"), version u32, packageId u64, volumeIndex u32,
        volumeCount u32, entryCount u32, tocOffset u64, tocSize u32, tocCrc32 u32.
"""

import json
import os
import shutil
import struct
import sys
import zlib
from pathlib import Path

PKG_MAGIC = b"SKYPGK1\0"
PKG_FORMAT_VERSION = 1
PKG_ALIGNMENT = 16
PKG_META_NAME = "resource.meta"
PKG_VOLUME_PREFIX = "resource"
SHADER_META_NAME = "shader.meta"
SHADER_VOLUME_PREFIX = "shader"
PKG_GROUPS = (
    (PKG_VOLUME_PREFIX, PKG_META_NAME),
    (SHADER_VOLUME_PREFIX, SHADER_META_NAME),
)
PKG_MAX_VOLUMES = 999
PKG_HEADER = struct.Struct("<8sIQIIIQII")
PKG_TOC_FIXED = 2 + 8 + 8 + 8 + 1 + 4 + 4
PKG_ASSET_MODES = ("loose", "pkg")
PKG_SHADER_MODES = ("embedded", "separate")


def _align_up(value, alignment=PKG_ALIGNMENT):
    return (value + alignment - 1) // alignment * alignment


def _fnv1a64(data):
    value = 0xCBF29CE484222325
    for byte in data:
        value ^= byte
        value = (value * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return value


def _validate_volume_and_shader(volume_bytes, shader_cache):
    if not isinstance(volume_bytes, int) or isinstance(volume_bytes, bool) or volume_bytes < 0:
        print("pkg: assetPackagingVolumeBytes must be a non-negative integer", file=sys.stderr)
        return None
    if not isinstance(shader_cache, str) or shader_cache not in PKG_SHADER_MODES:
        print("pkg: invalid shaderCachePackaging (expected 'embedded' or 'separate')", file=sys.stderr)
        return None
    return volume_bytes, shader_cache


def validate_pkg_preset(preset):
    mode = preset.get("assetPackaging", "loose")
    if not isinstance(mode, str) or mode not in PKG_ASSET_MODES:
        print("pkg: invalid assetPackaging (expected 'loose' or 'pkg')", file=sys.stderr)
        return None
    rest = _validate_volume_and_shader(
        preset.get("assetPackagingVolumeBytes", 0),
        preset.get("shaderCachePackaging", "embedded"),
    )
    if rest is None:
        return None
    return (mode,) + rest


def is_pkg_mode(preset, development=False):
    return not development and preset.get("assetPackaging", "loose") == "pkg"


def iter_pkg_files(root):
    root = Path(root)
    paths = []
    for prefix, meta_name in PKG_GROUPS:
        paths.append(root / meta_name)
        paths.extend(sorted(root.glob(prefix + "[0-9][0-9][0-9].pkg")))
    return paths


def remove_stale_pkg(root):
    root = Path(root)
    for prefix, meta_name in PKG_GROUPS:
        for path in root.glob(prefix + "[0-9][0-9][0-9].pkg*"):
            if path.is_file() or path.is_symlink():
                path.unlink()
        for name in (meta_name, meta_name + ".tmp"):
            meta = root / name
            if meta.is_file() or meta.is_symlink():
                meta.unlink()


def _collect_pkg_entries(root, include_prefix=None, exclude_prefix=None):
    entries = []
    for top in ("configs", "products"):
        base = Path(root) / top
        if base.is_symlink():
            raise ValueError("pkg: runtime directory must not be a symlink: {}".format(base))
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.is_symlink():
                raise ValueError("pkg: runtime file must not be a symlink: {}".format(path))
            if not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            if include_prefix and not (rel == include_prefix or rel.startswith(include_prefix + "/")):
                continue
            if exclude_prefix and (rel == exclude_prefix or rel.startswith(exclude_prefix + "/")):
                continue
            entries.append((rel, path, path.stat().st_size))
    entries.sort(key=lambda entry: entry[0])
    return entries


def _split_pkg_volumes(entries, volume_bytes):
    volumes = []
    current = []
    current_total = PKG_HEADER.size
    for rel, path, size in entries:
        cost = _align_up(size) + PKG_TOC_FIXED + len(rel.encode("utf-8"))
        if current and volume_bytes and current_total + cost > volume_bytes:
            volumes.append(current)
            current = []
            current_total = PKG_HEADER.size
        current.append((rel, path, size))
        current_total += cost
    if current:
        volumes.append(current)
    return volumes


def _write_pkg_volume(path, entries, package_id, index, count):
    records = []
    with Path(path).open("wb") as output:
        output.write(b"\0" * PKG_HEADER.size)
        offset = PKG_HEADER.size
        for rel, source, size in entries:
            padding = _align_up(offset) - offset
            if padding:
                output.write(b"\0" * padding)
                offset += padding
            data_offset = offset
            crc = 0
            written = 0
            with Path(source).open("rb") as handle:
                while True:
                    chunk = handle.read(1 << 20)
                    if not chunk:
                        break
                    output.write(chunk)
                    crc = zlib.crc32(chunk, crc)
                    written += len(chunk)
            if written != size:
                raise ValueError("pkg: input changed size while packing: {}".format(rel))
            offset += size
            records.append((rel, data_offset, size, crc & 0xFFFFFFFF))
        toc_offset = offset
        toc = bytearray()
        for rel, data_offset, size, crc in records:
            encoded = rel.encode("utf-8")
            if len(encoded) > 0xFFFF:
                raise ValueError("pkg: entry path exceeds 65535 bytes: {}".format(rel))
            toc.extend(struct.pack("<H", len(encoded)))
            toc.extend(encoded)
            toc.extend(struct.pack("<QQQBII", data_offset, size, size, 0, crc, PKG_ALIGNMENT))
        if len(toc) > 0xFFFFFFFF:
            raise ValueError("pkg: TOC exceeds 4 GiB limit")
        output.write(toc)
        toc_crc = zlib.crc32(toc) & 0xFFFFFFFF
        output.seek(0)
        output.write(PKG_HEADER.pack(
            PKG_MAGIC, PKG_FORMAT_VERSION, package_id, index, count, len(records), toc_offset, len(toc), toc_crc))


def _pack_group(root, entries, package_id, volume_bytes, meta_name, prefix):
    if not entries:
        return True
    volumes = _split_pkg_volumes(entries, volume_bytes)
    if len(volumes) > PKG_MAX_VOLUMES:
        print("pkg: {} volumes exceed the {} limit".format(len(volumes), PKG_MAX_VOLUMES), file=sys.stderr)
        return False
    for volume in volumes:
        for rel, _, size in volume:
            entry_total = PKG_HEADER.size + size + PKG_TOC_FIXED + len(rel.encode("utf-8"))
            if volume_bytes and entry_total > volume_bytes:
                print("pkg: '{}' ({} bytes) exceeds the volume limit and gets its own volume".format(rel, size), file=sys.stderr)

    package_id_value = _fnv1a64(str(package_id).encode("utf-8"))
    final_volumes = []
    temporary = []
    meta_path = Path(root) / meta_name
    meta_temp = meta_path.with_name(meta_path.name + ".tmp")
    try:
        for index, volume in enumerate(volumes, start=1):
            final = Path(root) / "{}{:03d}.pkg".format(prefix, index)
            temp = final.with_name(final.name + ".tmp")
            temporary.append((temp, final))
            _write_pkg_volume(temp, volume, package_id_value, index, len(volumes))
            final_volumes.append({"file": final.name, "size": 0, "entries": len(volume)})
        for temp, final in temporary:
            os.replace(temp, final)
        for volume, (_, final) in zip(final_volumes, temporary):
            volume["size"] = final.stat().st_size
        meta = {
            "formatVersion": PKG_FORMAT_VERSION,
            "packageId": "{:016x}".format(package_id_value),
            "volumeCount": len(final_volumes),
            "volumes": final_volumes,
        }
        meta_temp.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
        os.replace(meta_temp, meta_path)
    except (OSError, ValueError) as error:
        for temp, final in temporary:
            for path in (temp, final):
                if path.exists():
                    path.unlink()
        for path in (meta_temp, meta_path):
            if path.exists():
                path.unlink()
        print("pkg: failed to write volumes: {}".format(error), file=sys.stderr)
        return False

    print("pkg: {} volume(s) -> {}".format(len(final_volumes), meta_path))
    return True


def pack_runtime(root, package_id, volume_bytes=0, shader_cache="embedded"):
    """Pack staged runtime files into resourceNNN.pkg (+ shaderNNN.pkg when separate)."""
    root = Path(root)
    if _validate_volume_and_shader(volume_bytes, shader_cache) is None:
        return False

    remove_stale_pkg(root)
    try:
        if shader_cache == "separate":
            groups = (
                (_collect_pkg_entries(root, include_prefix="products/shaders"), str(package_id) + ":shader", SHADER_META_NAME, SHADER_VOLUME_PREFIX),
                (_collect_pkg_entries(root, exclude_prefix="products/shaders"), str(package_id) + ":resource", PKG_META_NAME, PKG_VOLUME_PREFIX),
            )
        else:
            groups = (
                (_collect_pkg_entries(root), str(package_id) + ":resource", PKG_META_NAME, PKG_VOLUME_PREFIX),
            )
        if not any(entries for entries, _, _, _ in groups):
            print("pkg: no staged configs/products under {}".format(root), file=sys.stderr)
            return False
        ok = True
        for entries, group_id, meta_name, prefix in groups:
            if not _pack_group(root, entries, group_id, volume_bytes, meta_name, prefix):
                ok = False
                break
    except (OSError, ValueError) as error:
        print(str(error), file=sys.stderr)
        ok = False
    if not ok:
        # A failed second group must not leave the first one mountable.
        remove_stale_pkg(root)
        return False

    for top in ("configs", "products"):
        loose = root / top
        if loose.is_dir():
            shutil.rmtree(loose)
    return True


def maybe_pack_runtime(preset, root, package_id, development=False):
    validated = validate_pkg_preset(preset)
    if validated is None:
        return False
    mode, volume_bytes, shader_cache = validated
    if development or mode != "pkg":
        remove_stale_pkg(root)
        return True
    return pack_runtime(root, package_id, volume_bytes, shader_cache)
