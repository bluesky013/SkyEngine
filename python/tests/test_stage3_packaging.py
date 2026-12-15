"""Stage 3 packaging tests: closure pruning, binary SPDI v1 product.idx pruning, Android multi-ABI & env secrets, Windows export preset."""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TESTS_DIR))
sys.path.insert(0, str(TESTS_DIR.parent))

import package_project as PACKAGE
from asset_product_test_helpers import parse_product_index, product_bytes, product_index_bytes


class Stage3PackagingTest(unittest.TestCase):
    def test_stage_bundles_prunes_unreferenced_products_and_binary_index(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = root / 'project'
            (project / 'assets').mkdir(parents=True)
            (project / 'assets/main.world').write_text(json.dumps({'actors': [], 'assetRoots': []}), encoding='utf-8')

            kept_world = '11111111-2222-4333-8444-555555555555'
            kept_mesh = '22222222-3333-4444-8555-666666666666'
            unused_mesh = '33333333-4444-4555-8666-777777777777'

            common_dir = project / 'products/common'
            for uid, payload in ((kept_world, b'world-bin'), (kept_mesh, b'mesh-bin'), (unused_mesh, b'unused-bin')):
                p = common_dir / uid[:2] / f'{uid}.bin'
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(product_bytes(uid, payload))

            (common_dir / 'product.idx').write_bytes(product_index_bytes([
                ('main.world', kept_world),
                ('meshes/hero.glb', kept_mesh),
                ('meshes/unused.glb', unused_mesh),
            ]))

            dest = root / 'staged/products'

            def fake_audit(cmd, cwd=None):
                closure = {
                    'products': [
                        {'uuid': kept_world, 'type': 'World', 'bundle': 'common', 'formatVersion': 2, 'checksum': 1, 'bulkSize': 0},
                        {'uuid': kept_mesh, 'type': 'AuroraMesh', 'bundle': 'common', 'formatVersion': 2, 'checksum': 2, 'bulkSize': 0},
                    ]
                }
                (dest / 'asset-closure.json').write_text(json.dumps(closure), encoding='utf-8')
                return SimpleNamespace(returncode=0)

            with mock.patch.object(PACKAGE, 'find_asset_tool', return_value=Path('/engine/AssetTool')), \
                    mock.patch.object(PACKAGE.subprocess, 'run', side_effect=fake_audit):
                bundles = PACKAGE.stage_bundles(project, {'bundles': ['common']}, dest)

            self.assertEqual(bundles, ['common'])
            # Audited products stay; unreferenced product & empty bucket directory are removed.
            self.assertTrue((dest / 'common' / kept_world[:2] / f'{kept_world}.bin').is_file())
            self.assertTrue((dest / 'common' / kept_mesh[:2] / f'{kept_mesh}.bin').is_file())
            self.assertFalse((dest / 'common' / unused_mesh[:2] / f'{unused_mesh}.bin').exists())
            self.assertFalse((dest / 'common' / unused_mesh[:2]).exists())
            # Audit report is removed from shipped products directory.
            self.assertFalse((dest / 'asset-closure.json').exists())

            # Binary SPDI v1 product.idx is pruned to only kept entries.
            entries = parse_product_index((dest / 'common/product.idx').read_bytes())
            self.assertEqual({e['path']: e['id'] for e in entries}, {
                'main.world': kept_world,
                'meshes/hero.glb': kept_mesh,
            })

    def test_run_cook_forwards_explicit_bundles_and_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp) / 'project'
            project.mkdir()
            preset = {'name': 'android-hd', 'platform': 'android', 'bundles': ['common', 'tex_mobile']}
            with mock.patch.object(PACKAGE, 'find_asset_tool', return_value=Path('/engine/AssetTool')), \
                    mock.patch.object(PACKAGE, 'prepare_shader_products', return_value=True), \
                    mock.patch.object(PACKAGE.subprocess, 'run', return_value=SimpleNamespace(returncode=0)) as run_mock:
                self.assertTrue(PACKAGE.run_cook(PACKAGE.REPO_ROOT, project, 'android', preset=preset))
            cmd = run_mock.call_args.args[0]
            self.assertIn('--cook-all', cmd)
            self.assertIn('--bundles', cmd)
            self.assertEqual(cmd[cmd.index('--bundles') + 1], 'common,tex_mobile')
            self.assertEqual(cmd[-2:], ['--platform', 'android'])

    def test_android_multi_abi_and_env_signing_credentials(self):
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / 'android'
            descriptor = {'name': 'DemoGame'}
            preset = {
                'name': 'DemoGame-android',
                'platform': 'android',
                'bundleId': 'com.sky.demo',
                'abis': ['arm64-v8a', 'armeabi-v7a'],
                'keystore': 'release',
            }
            credentials = {
                'android': {
                    'release': {
                        'keystorePath': '/tmp/release.jks',
                        'keyAlias': 'releaseKey',
                        'storePassword': 'super-secret-store-pw',
                        'keyPassword': 'super-secret-key-pw',
                    }
                }
            }
            tokens = PACKAGE.build_tokens(descriptor, preset, credentials)
            tokens['{{ANDROID_CMAKE_ARGUMENTS}}'] = "'-DSKY_MODULE_PACKAGING=dynamic'"
            self.assertEqual(tokens['{{ANDROID_ABI}}'], 'arm64-v8a')
            self.assertEqual(tokens['{{ANDROID_ABIS_GROOVY}}'], "'arm64-v8a', 'armeabi-v7a'")

            PACKAGE.instantiate_template(PACKAGE.REPO_ROOT / 'engine/templates/ide/android', out_dir, tokens)
            gradle = (out_dir / 'app/build.gradle').read_text(encoding='utf-8')
            self.assertIn("abiFilters 'arm64-v8a', 'armeabi-v7a'", gradle)
            self.assertIn("System.getenv('SKY_ANDROID_STORE_PASSWORD')", gradle)
            self.assertIn("System.getenv('SKY_ANDROID_KEY_PASSWORD')", gradle)
            self.assertNotIn('super-secret-store-pw', gradle)
            self.assertNotIn('super-secret-key-pw', gradle)

            wrapper = out_dir / PACKAGE.gradle_wrapper_name()
            wrapper.write_text('#!/bin/sh\n', encoding='utf-8')
            apk_dir = out_dir / 'app/build/outputs/apk/release'
            apk_dir.mkdir(parents=True, exist_ok=True)
            (apk_dir / 'app-release.apk').write_bytes(b'apk')

            with mock.patch.object(PACKAGE.subprocess, 'run', return_value=SimpleNamespace(returncode=0)) as run_mock:
                PACKAGE.package_android(out_dir, Path(tmp), tokens, 'release')
            env = run_mock.call_args.kwargs['env']
            self.assertEqual(env['SKY_ANDROID_STORE_PASSWORD'], 'super-secret-store-pw')
            self.assertEqual(env['SKY_ANDROID_KEY_PASSWORD'], 'super-secret-key-pw')

    def test_game_template_includes_windows_export_preset(self):
        presets = json.loads((PACKAGE.REPO_ROOT / 'engine/templates/game/export_presets.json').read_text(encoding='utf-8'))
        platforms = {p['platform'] for p in presets}
        self.assertIn('windows', platforms)
        self.assertTrue({'android', 'harmonyos', 'ios', 'macos', 'windows', 'linux'}.issubset(platforms))


if __name__ == '__main__':
    unittest.main()
