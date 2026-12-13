"""Unit tests for the pkg asset packaging (resource.meta + resourceNNN.pkg).

Run with::

    python python/tests/test_pkg_packaging.py
"""

import json
import os
import struct
import sys
import tempfile
import unittest
import zipfile
import zlib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "python"))

import package_project as pp


def _write_tree(root, files):
    for rel, payload in files.items():
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(payload)


def _parse_volume(path):
    data = path.read_bytes()
    magic, version, package_id, index, count, entry_count, toc_offset, toc_size, toc_crc = pp.PKG_HEADER.unpack_from(data, 0)
    assert magic == pp.PKG_MAGIC
    toc_bytes = data[toc_offset:toc_offset + toc_size]
    assert len(toc_bytes) == toc_size
    assert (zlib.crc32(toc_bytes) & 0xFFFFFFFF) == toc_crc
    assert toc_offset + toc_size == len(data)
    entries = {}
    pos = toc_offset
    for _ in range(entry_count):
        (length,) = struct.unpack_from("<H", data, pos)
        pos += 2
        rel = data[pos:pos + length].decode("utf-8")
        pos += length
        offset, size, usize, compression, crc, alignment = struct.unpack_from("<QQQBII", data, pos)
        pos += 8 + 8 + 8 + 1 + 4 + 4
        assert size == usize
        assert compression == 0
        assert offset % alignment == 0
        payload = data[offset:offset + size]
        assert (zlib.crc32(payload) & 0xFFFFFFFF) == crc
        entries[rel] = payload
    assert pos == len(data)
    return {
        "version": version,
        "packageId": package_id,
        "index": index,
        "count": count,
        "entries": entries,
    }


class PkgPackagingTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        _write_tree(self.root, {
            "configs/modules_game.json": b'{"modules":[]}\n',
            "products/bundles.json": b'{"bundles":["common"]}\n',
            "products/common/product.index": b'{"path":"a","id":"1"}\n',
            "products/common/aa/aaa.bin": bytes(range(64)),
            "products/common/bb/bbb.bin": bytes([7]) * 300,
        })

    def tearDown(self):
        self._tmp.cleanup()

    def _pack(self, volume_bytes=0):
        self.assertTrue(pp.pack_runtime(self.root, "TestGame", volume_bytes))
        meta = json.loads((self.root / pp.PKG_META_NAME).read_text(encoding="utf-8"))
        return meta

    def test_single_volume(self):
        meta = self._pack(0)
        self.assertEqual(meta["formatVersion"], pp.PKG_FORMAT_VERSION)
        self.assertEqual(meta["volumeCount"], 1)
        self.assertEqual(len(meta["volumes"]), 1)
        volume = _parse_volume(self.root / meta["volumes"][0]["file"])
        self.assertEqual(volume["count"], 1)
        self.assertEqual(volume["index"], 1)
        self.assertEqual(volume["entries"]["configs/modules_game.json"], b'{"modules":[]}\n')
        self.assertEqual(volume["entries"]["products/common/bb/bbb.bin"], bytes([7]) * 300)
        self.assertFalse((self.root / "configs").exists())
        self.assertFalse((self.root / "products").exists())

    def test_split_by_size(self):
        meta = self._pack(256)
        self.assertGreater(meta["volumeCount"], 1)
        seen = {}
        for volume in meta["volumes"]:
            parsed = _parse_volume(self.root / volume["file"])
            self.assertEqual(parsed["count"], meta["volumeCount"])
            self.assertEqual(parsed["packageId"], int(meta["packageId"], 16))
            for rel, payload in parsed["entries"].items():
                self.assertNotIn(rel, seen)
                seen[rel] = payload
        self.assertEqual(set(seen), {
            "configs/modules_game.json",
            "products/bundles.json",
            "products/common/product.index",
            "products/common/aa/aaa.bin",
            "products/common/bb/bbb.bin",
        })

    def test_oversized_entry_gets_own_volume(self):
        _write_tree(self.root, {"products/common/big.bin": bytes(1024)})
        meta = self._pack(256)
        for volume in meta["volumes"]:
            parsed = _parse_volume(self.root / volume["file"])
            if "products/common/big.bin" in parsed["entries"]:
                self.assertEqual(len(parsed["entries"]), 1, "oversized entry must be alone")

    def test_deterministic(self):
        first = self._pack(256)
        first_meta = (self.root / pp.PKG_META_NAME).read_bytes()
        first_volumes = {v["file"]: (self.root / v["file"]).read_bytes() for v in first["volumes"]}

        _write_tree(self.root, {
            "configs/modules_game.json": b'{"modules":[]}\n',
            "products/bundles.json": b'{"bundles":["common"]}\n',
            "products/common/product.index": b'{"path":"a","id":"1"}\n',
            "products/common/aa/aaa.bin": bytes(range(64)),
            "products/common/bb/bbb.bin": bytes([7]) * 300,
        })
        second = self._pack(256)
        self.assertEqual((self.root / pp.PKG_META_NAME).read_bytes(), first_meta)
        self.assertEqual(set(first_volumes), {v["file"] for v in second["volumes"]})
        for name, payload in first_volumes.items():
            self.assertEqual((self.root / name).read_bytes(), payload)

    def test_stale_output_removed(self):
        (self.root / "resource009.pkg").write_bytes(b"stale")
        (self.root / pp.PKG_META_NAME).write_text("{}", encoding="utf-8")
        meta = self._pack(0)
        self.assertFalse((self.root / "resource009.pkg").exists())
        self.assertEqual(meta["volumeCount"], 1)
        self.assertTrue((self.root / "resource001.pkg").exists())

    def test_maybe_pack_gating_and_switch_back_to_loose_removes_stale_pkg(self):
        # loose (default): nothing is packed and loose files stay
        self.assertTrue(pp.maybe_pack_runtime({}, self.root, "TestGame"))
        self.assertTrue((self.root / "configs").is_dir())
        self.assertFalse((self.root / pp.PKG_META_NAME).exists())

        # pkg mode: packed and loose removed
        self.assertTrue(pp.maybe_pack_runtime(
            {"assetPackaging": "pkg", "assetPackagingVolumeBytes": 0}, self.root, "TestGame"))
        self.assertTrue((self.root / pp.PKG_META_NAME).exists())
        self.assertTrue((self.root / "resource001.pkg").exists())
        self.assertFalse((self.root / "configs").exists())
        self.assertFalse((self.root / "products").exists())

        # switching back to loose removes stale pkg and meta so runtime does not mount old pkg
        _write_tree(self.root, {"configs/modules_game.json": b'{"modules":[]}\n'})
        self.assertTrue(pp.maybe_pack_runtime({"assetPackaging": "loose"}, self.root, "TestGame"))
        self.assertFalse((self.root / pp.PKG_META_NAME).exists())
        self.assertFalse((self.root / "resource001.pkg").exists())
        self.assertTrue((self.root / "configs/modules_game.json").is_file())

        # development: pkg mode is ignored and stale pkg is cleaned up
        (self.root / pp.PKG_META_NAME).write_text("{}", encoding="utf-8")
        (self.root / "resource001.pkg").write_bytes(b"stale")
        self.assertTrue(pp.maybe_pack_runtime(
            {"assetPackaging": "pkg", "cacheVariables": {"SKY_DEVELOP": "ON"}}, self.root, "TestGame"))
        self.assertFalse((self.root / pp.PKG_META_NAME).exists())
        self.assertFalse((self.root / "resource001.pkg").exists())

    def test_invalid_preset_values_are_rejected(self):
        for bad_preset in (
            {"assetPackaging": "zip"},
            {"assetPackaging": "PKG"},
            {"assetPackaging": 1},
            {"shaderCachePackaging": "split"},
            {"shaderCachePackaging": None},
            {"assetPackaging": "pkg", "assetPackagingVolumeBytes": -1},
            {"assetPackaging": "pkg", "assetPackagingVolumeBytes": True},
            {"assetPackaging": "pkg", "assetPackagingVolumeBytes": "500"},
            {"assetPackaging": "pkg", "assetPackagingVolumeBytes": None},
        ):
            with self.subTest(preset=bad_preset):
                self.assertFalse(pp.maybe_pack_runtime(bad_preset, self.root, "TestGame"))

    def test_volume_limit_exceeding_999_fails_without_leaving_manifest(self):
        # 1000 distinct files with a tiny volume cap forces > 999 volumes.
        _write_tree(self.root, {"products/common/{:04d}.bin".format(i): b"x" * 64 for i in range(1000)})
        self.assertFalse(pp.pack_runtime(self.root, "TestGame", 100))
        self.assertFalse((self.root / pp.PKG_META_NAME).exists())
        self.assertEqual(list(self.root.glob("resource*.pkg")), [])

    @unittest.skipIf(os.name == "nt", "requires unprivileged symlink creation")
    def test_symlink_in_staged_tree_is_rejected(self):
        external = self.root / "secret.txt"
        external.write_text("secret", encoding="utf-8")
        (self.root / "configs/link.txt").symlink_to(external)
        self.assertFalse(pp.pack_runtime(self.root, "TestGame", 0))
        self.assertFalse((self.root / pp.PKG_META_NAME).exists())

    def test_separate_shader_cache_group(self):
        _write_tree(self.root, {
            "products/shaders/distribution.json": b'{"formatVersion":2}\n',
            "products/shaders/spirv/index.bin": b'shader-index',
        })
        self.assertTrue(pp.pack_runtime(self.root, "TestGame", 0, "separate"))
        self.assertTrue((self.root / "resource.meta").is_file())
        self.assertTrue((self.root / "shader.meta").is_file())
        self.assertFalse((self.root / "configs").exists())
        self.assertFalse((self.root / "products").exists())

        def group_entries(meta_name):
            meta = json.loads((self.root / meta_name).read_text(encoding="utf-8"))
            entries = {}
            for volume in meta["volumes"]:
                entries.update(_parse_volume(self.root / volume["file"])["entries"])
            return entries

        resource = group_entries("resource.meta")
        shader = group_entries("shader.meta")
        self.assertFalse(any(path.startswith("products/shaders/") for path in resource))
        self.assertEqual(set(shader), {"products/shaders/distribution.json", "products/shaders/spirv/index.bin"})
        self.assertIn("configs/modules_game.json", resource)

    def test_apple_inventory_and_harmonyos_hap_support_pkg_mode(self):
        self.assertTrue(pp.pack_runtime(self.root, "TestGame", 0))
        inventory = pp.apple_resource_inventory(self.root)
        self.assertIsNotNone(inventory)
        self.assertIn("resource.meta", inventory)
        self.assertIn("resource001.pkg", inventory)

        elf = b"\x7fELF\x02\x01" + bytes(12) + (183).to_bytes(2, "little")
        hap = self.root / "app.hap"
        with zipfile.ZipFile(hap, "w") as archive:
            archive.writestr("libs/arm64-v8a/libDemo.so", elf)
            archive.writestr("libs/arm64-v8a/libc++_shared.so", elf)
            archive.writestr("resources/rawfile/resource.meta", (self.root / "resource.meta").read_bytes())
            archive.writestr("resources/rawfile/resource001.pkg", (self.root / "resource001.pkg").read_bytes())
        pp.validate_harmonyos_hap(hap, "Demo", ["arm64-v8a"], pkg_mode=True)

        bad_hap = self.root / "bad.hap"
        with zipfile.ZipFile(bad_hap, "w") as archive:
            archive.writestr("libs/arm64-v8a/libDemo.so", elf)
            archive.writestr("libs/arm64-v8a/libc++_shared.so", elf)
            archive.writestr("resources/rawfile/resource.meta", (self.root / "resource.meta").read_bytes())
        with self.assertRaisesRegex(SystemExit, "missing pkg volume"):
            pp.validate_harmonyos_hap(bad_hap, "Demo", ["arm64-v8a"], pkg_mode=True)

        empty_meta_hap = self.root / "empty_meta.hap"
        with zipfile.ZipFile(empty_meta_hap, "w") as archive:
            archive.writestr("libs/arm64-v8a/libDemo.so", elf)
            archive.writestr("libs/arm64-v8a/libc++_shared.so", elf)
            archive.writestr("resources/rawfile/resource.meta", b'{"formatVersion":1,"volumeCount":0,"volumes":[]}')
        with self.assertRaisesRegex(SystemExit, "invalid volumes"):
            pp.validate_harmonyos_hap(empty_meta_hap, "Demo", ["arm64-v8a"], pkg_mode=True)

        bad_shader_hap = self.root / "bad_shader.hap"
        with zipfile.ZipFile(bad_shader_hap, "w") as archive:
            archive.writestr("libs/arm64-v8a/libDemo.so", elf)
            archive.writestr("libs/arm64-v8a/libc++_shared.so", elf)
            archive.writestr("resources/rawfile/resource.meta", (self.root / "resource.meta").read_bytes())
            archive.writestr("resources/rawfile/resource001.pkg", (self.root / "resource001.pkg").read_bytes())
            archive.writestr("resources/rawfile/shader.meta",
                             b'{"formatVersion":1,"volumeCount":1,"volumes":[{"file":"shader001.pkg","size":64}]}')
        with self.assertRaisesRegex(SystemExit, "missing pkg volume"):
            pp.validate_harmonyos_hap(bad_shader_hap, "Demo", ["arm64-v8a"], pkg_mode=True)

    def test_desktop_prepare_rejects_invalid_variant(self):
        result = pp._prepare(
            REPO_ROOT, self.root, {"platform": "linux", "variant": "profile"}, {}, {}, build=False
        )
        self.assertEqual(result, 1)


if __name__ == "__main__":
    unittest.main()
