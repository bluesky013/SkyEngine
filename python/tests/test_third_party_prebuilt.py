"""Unit tests for prebuilt third-party SDK packaging, verification, and fetching."""

import importlib.util
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
import unittest
from unittest import mock
import zipfile


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'python'))

import third_party_fetch as FETCH  # noqa: E402
import third_party_prebuilt as PREBUILT  # noqa: E402
import third_party_upload as UPLOAD  # noqa: E402


def _load_third_party_module():
    spec = importlib.util.spec_from_file_location('third_party_ref', ROOT / 'python/third_party.py')
    module = importlib.util.module_from_spec(spec)
    with mock.patch.object(sys, 'argv', [str(spec.origin)]):
        spec.loader.exec_module(module)
    return module


class ThirdPartyPrebuiltTest(unittest.TestCase):
    def test_package_key_matches_third_party_bootstrap(self):
        bootstrap = _load_third_party_module()
        packages = PREBUILT.load_thirdparty_packages(ROOT)
        definitions = {item['name']: item for item in packages}
        for platform in ('Win32', 'Linux', 'MacOS-x86', 'MacOS-arm', 'Android', 'IOS'):
            for pkg in PREBUILT.select_prebuilt_packages(packages, platform):
                expected = bootstrap.compute_package_key(pkg, platform)
                actual = PREBUILT.compute_package_key(pkg, platform, definitions=definitions, engine_root=ROOT)
                self.assertEqual(actual, expected, f'key mismatch for {pkg["name"]} on {platform}')

    def test_package_key_ignores_unrelated_platform_fields(self):
        bootstrap = _load_third_party_module()
        base = {
            'name': 'assimp',
            'tag': 'v6.0.2',
            'header_only': False,
            'platforms': ['Win32', 'MacOS-x86', 'MacOS-arm'],
            'options': {'BUILD_SHARED_LIBS': 'ON'},
        }
        with_linux = dict(base)
        with_linux['platforms'] = ['Win32', 'MacOS-x86', 'MacOS-arm', 'Linux']
        with_linux['options_Linux'] = {'CMAKE_POSITION_INDEPENDENT_CODE': 'ON'}

        for platform in ('Win32', 'MacOS-x86', 'MacOS-arm'):
            self.assertEqual(
                PREBUILT.compute_package_key(base, platform),
                PREBUILT.compute_package_key(with_linux, platform),
            )
            self.assertEqual(
                bootstrap.compute_package_key(base, platform),
                bootstrap.compute_package_key(with_linux, platform),
            )

        self.assertNotEqual(
            PREBUILT.compute_package_key(base, 'Linux'),
            PREBUILT.compute_package_key(with_linux, 'Linux'),
        )

        with_win32 = dict(base)
        with_win32['options_Win32'] = {'FOO': 'ON'}
        self.assertNotEqual(
            PREBUILT.compute_package_key(base, 'Win32'),
            PREBUILT.compute_package_key(with_win32, 'Win32'),
        )
        self.assertEqual(
            PREBUILT.compute_package_key(base, 'MacOS-x86'),
            PREBUILT.compute_package_key(with_win32, 'MacOS-x86'),
        )

        with_android = dict(base)
        with_android['options_Android'] = {'CPP_RTTI_ENABLED': 'ON'}
        self.assertNotEqual(
            PREBUILT.compute_package_key(base, 'Android'),
            PREBUILT.compute_package_key(with_android, 'Android'),
        )
        self.assertEqual(
            PREBUILT.compute_package_key(base, 'Win32'),
            PREBUILT.compute_package_key(with_android, 'Win32'),
        )

    def test_default_exclude_filters_optional_and_unused_packages(self):
        cfg = PREBUILT.load_prebuilt_config(ROOT)
        packages = PREBUILT.load_thirdparty_packages(ROOT)
        excluded = PREBUILT.resolve_exclude_set(cfg)
        selected_names = {pkg['name'] for pkg in PREBUILT.select_prebuilt_packages(packages, 'Win32', excluded=excluded)}

        for omitted in ('usd', 'onetbb', 'cpython', 'openssl', 'GKlib', 'metis', 'ios-cmake'):
            self.assertNotIn(omitted, selected_names)
        for required in ('sfmt', 'slang', 'dxcompiler', 'jolt', 'recast', 'miniaudio', 'enet', 'tracy', 'assimp'):
            self.assertIn(required, selected_names)

    def test_debug_filtering_skips_release_pdb_and_dxcompiler_libs(self):
        self.assertTrue(PREBUILT.should_include_package_file('jolt', 'lib/Debug/Jolt.lib', 'Win32', 'Debug'))
        self.assertFalse(PREBUILT.should_include_package_file('jolt', 'lib/Release/Jolt.lib', 'Win32', 'Debug'))
        self.assertFalse(PREBUILT.should_include_package_file('jolt', 'lib/Debug/Jolt.pdb', 'Win32', 'Debug'))
        self.assertTrue(PREBUILT.should_include_package_file('jolt', 'lib/Debug/Jolt.pdb', 'Win32', 'Debug', include_pdb=True))
        self.assertTrue(PREBUILT.should_include_package_file('dxcompiler', 'bin/dxcompiler.dll', 'Win32', 'Debug'))
        self.assertTrue(PREBUILT.should_include_package_file('dxcompiler', 'include/dxc/dxcapi.h', 'Win32', 'Debug'))
        self.assertFalse(PREBUILT.should_include_package_file('dxcompiler', 'lib/Debug/dxcompiler.lib', 'Win32', 'Debug'))

    def _create_fake_engine_and_3rd(self, root):
        engine = root / 'engine'
        (engine / 'cmake').mkdir(parents=True)
        packages = [
            {'name': 'sfmt', 'tag': '1.5.4', 'header_only': False},
            {'name': 'rapidjson', 'tag': 'v1.1.0', 'header_only': True},
            {'name': 'dxcompiler', 'tag': 'v1.9.2602', 'header_only': False, 'platforms': ['Win32']},
            {'name': 'usd', 'tag': 'v26.11.1', 'header_only': False, 'platforms': ['Win32']},
        ]
        (engine / 'cmake/thirdparty.json').write_text(json.dumps({'packages': packages}), encoding='utf-8')
        (engine / 'cmake/thirdparty_prebuilt.json').write_text(
            json.dumps({
                'repo': 'Zhuyin-Graphics/SkyEngine-3RD',
                'version': 'v1.0.0',
                'default_config': 'Debug',
                'archive_pattern': 'sky_3rd_{version}_{platform}_{config}.zip',
                'default_exclude': ['usd'],
            }),
            encoding='utf-8',
        )

        src_3rd = root / 'src_3rd'
        win_dir = src_3rd / 'Win32'
        definitions = {item['name']: item for item in packages}
        metadata = {}
        for pkg in packages[:3]:
            metadata[pkg['name']] = {
                'key': PREBUILT.compute_package_key(pkg, 'Win32', definitions=definitions, engine_root=engine),
                'platform': 'Win32',
            }
        win_dir.mkdir(parents=True)
        (win_dir / 'build_metadata.json').write_text(json.dumps(metadata), encoding='utf-8')

        for rel, content in [
            ('sfmt/include/SFMT.h', 'header'),
            ('sfmt/lib/Debug/sfmt.lib', 'debug-lib'),
            ('sfmt/lib/Debug/sfmt.pdb', 'debug-pdb'),
            ('sfmt/lib/Release/sfmt.lib', 'release-lib'),
            ('rapidjson/include/rapidjson.h', 'rj'),
            ('dxcompiler/include/dxc/dxcapi.h', 'dxc-h'),
            ('dxcompiler/bin/dxcompiler.dll', 'dxc-dll'),
            ('dxcompiler/bin/dxil.dll', 'dxil-dll'),
            ('dxcompiler/lib/Debug/dxcompiler.lib', 'unused-llvm-lib'),
        ]:
            path = win_dir / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding='utf-8')

        return engine, src_3rd

    def test_pack_fetch_verify_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            engine, src_3rd = self._create_fake_engine_and_3rd(root)
            archive = root / 'stage/sky_3rd_v1.0.0_Win32_Debug.zip'

            result = PREBUILT.pack_platform_archive(
                output_root=src_3rd,
                platform='Win32',
                archive_path=archive,
                version='v1.0.0',
                build_config='Debug',
                engine_root=engine,
                excluded={'usd'},
            )
            self.assertTrue(result['archive_path'].is_file())
            self.assertTrue(result['sha256_path'].is_file())

            with zipfile.ZipFile(archive, 'r') as zf:
                names = set(zf.namelist())
                self.assertIn('sfmt/lib/Debug/sfmt.lib', names)
                self.assertNotIn('sfmt/lib/Release/sfmt.lib', names)
                self.assertNotIn('sfmt/lib/Debug/sfmt.pdb', names)
                self.assertIn('dxcompiler/bin/dxcompiler.dll', names)
                self.assertNotIn('dxcompiler/lib/Debug/dxcompiler.lib', names)
                self.assertIn('build_metadata.json', names)
                self.assertIn('prebuilt_manifest.json', names)

            dst_3rd = root / 'dst_3rd'
            rc = FETCH.main([
                '-p', 'Win32',
                '-o', str(dst_3rd),
                '-e', str(engine),
                '--config', 'Debug',
                '--local-archive', str(archive),
            ])
            self.assertEqual(rc, 0)
            self.assertTrue((dst_3rd / 'Win32/sfmt/lib/Debug/sfmt.lib').is_file())
            self.assertTrue((dst_3rd / 'Win32/dxcompiler/bin/dxcompiler.dll').is_file())
            self.assertTrue((dst_3rd / 'thirdparty_cache_Win32.cmake').is_file())

            # Second run should short-circuit as up-to-date even without --local-archive.
            rc_cached = FETCH.main(['-p', 'Win32', '-o', str(dst_3rd), '-e', str(engine), '--config', 'Debug'])
            self.assertEqual(rc_cached, 0)

    def test_fetch_rejects_corrupted_sha256(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            engine, src_3rd = self._create_fake_engine_and_3rd(root)
            archive = root / 'stage/sky_3rd_v1.0.0_Win32_Debug.zip'
            result = PREBUILT.pack_platform_archive(
                output_root=src_3rd,
                platform='Win32',
                archive_path=archive,
                version='v1.0.0',
                build_config='Debug',
                engine_root=engine,
                excluded={'usd'},
            )
            result['sha256_path'].write_text('0' * 64 + '  sky_3rd_v1.0.0_Win32_Debug.zip\n', encoding='utf-8')
            with self.assertRaisesRegex(RuntimeError, 'SHA-256 mismatch'):
                FETCH.main([
                    '-p', 'Win32',
                    '-o', str(root / 'dst_3rd'),
                    '-e', str(engine),
                    '--local-archive', str(archive),
                ])

    def test_pack_rejects_stale_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            engine, src_3rd = self._create_fake_engine_and_3rd(root)
            meta_path = src_3rd / 'Win32/build_metadata.json'
            meta = json.loads(meta_path.read_text(encoding='utf-8'))
            meta['sfmt']['key'] = 'deadbeef00000000'
            meta_path.write_text(json.dumps(meta), encoding='utf-8')
            with self.assertRaisesRegex(RuntimeError, 'stale build metadata'):
                PREBUILT.pack_platform_archive(
                    output_root=src_3rd,
                    platform='Win32',
                    archive_path=root / 'stage/test.zip',
                    version='v1.0.0',
                    build_config='Debug',
                    engine_root=engine,
                    excluded={'usd'},
                )

    def test_extract_preserves_posix_permissions(self):
        if os.name == 'nt':
            self.skipTest('POSIX permission bits are not preserved on Windows')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            engine, _ = self._create_fake_engine_and_3rd(root)
            packages = json.loads((engine / 'cmake/thirdparty.json').read_text(encoding='utf-8'))['packages']
            definitions = {item['name']: item for item in packages}
            src_3rd = root / 'src_mac_3rd'
            mac_dir = src_3rd / 'MacOS-x86'
            metadata = {
                pkg['name']: {
                    'key': PREBUILT.compute_package_key(pkg, 'MacOS-x86', definitions=definitions, engine_root=engine),
                    'platform': 'MacOS-x86',
                }
                for pkg in packages[:2]
            }
            mac_dir.mkdir(parents=True)
            (mac_dir / 'build_metadata.json').write_text(json.dumps(metadata), encoding='utf-8')
            dylib = mac_dir / 'sfmt/lib/Debug/libSFMT.dylib'
            dylib.parent.mkdir(parents=True, exist_ok=True)
            dylib.write_bytes(b'fake-dylib')
            os.chmod(dylib, 0o755)
            rj = mac_dir / 'rapidjson/include/rapidjson.h'
            rj.parent.mkdir(parents=True, exist_ok=True)
            rj.write_text('rj', encoding='utf-8')

            archive = root / 'stage/sky_3rd_v1.0.0_MacOS-x86_Debug.zip'
            PREBUILT.pack_platform_archive(
                output_root=src_3rd,
                platform='MacOS-x86',
                archive_path=archive,
                version='v1.0.0',
                build_config='Debug',
                engine_root=engine,
                excluded={'usd'},
            )

            dst_3rd = root / 'dst_mac_3rd'
            rc = FETCH.main([
                '-p', 'MacOS-x86',
                '-o', str(dst_3rd),
                '-e', str(engine),
                '--config', 'Debug',
                '--local-archive', str(archive),
            ])
            self.assertEqual(rc, 0)
            extracted = dst_3rd / 'MacOS-x86/sfmt/lib/Debug/libSFMT.dylib'
            self.assertTrue(extracted.is_file())
            self.assertEqual(stat.S_IMODE(extracted.stat().st_mode) & 0o111, 0o111)


    def test_upload_build_mode_android_single_and_multi_config(self):
        cfg = PREBUILT.load_prebuilt_config(ROOT)
        packages = PREBUILT.load_thirdparty_packages(ROOT)
        excluded = PREBUILT.resolve_exclude_set(cfg)
        selected = [pkg['name'] for pkg in PREBUILT.select_prebuilt_packages(packages, 'Android', excluded=excluded)]
        self.assertEqual(
            selected,
            [
                'sfmt',
                'rapidjson',
                'googletest',
                'vulkan_headers',
                'vma',
                'recast',
                'jolt',
                'lz4',
                'zlib',
                'tracy',
                'freetype',
                'slang',
                'acl',
            ],
        )
        args = UPLOAD.parse_args(['-p', 'Android', '-o', '/tmp/sky_3rd', '--build', '--config', 'Debug', '--clobber', '-j', '8'])
        self.assertEqual(args.config_list, ['Debug'])
        build_cmd = UPLOAD.build_third_party_command(args, ROOT, excluded)
        self.assertIn('--configs', build_cmd)
        self.assertEqual(build_cmd[build_cmd.index('--configs') + 1], 'Debug')
        self.assertIn('--exclude', build_cmd)
        self.assertIn('openssl', build_cmd)
        self.assertIn('cpython', build_cmd)

        multi = UPLOAD.parse_args(['-p', 'Android', '-o', '/tmp/sky_3rd', '--build', '--config', 'Debug,Release'])
        self.assertEqual(multi.config_list, ['Debug', 'Release'])
        multi_cmd = UPLOAD.build_third_party_command(multi, ROOT, excluded)
        self.assertEqual(multi_cmd[multi_cmd.index('--configs') + 1], 'Debug,Release')
        self.assertEqual(UPLOAD.main(['-p', 'Android', '-o', '/tmp/sky_3rd', '--build', '--config', 'Debug,Release', '--dry-run']), 0)

    def test_third_party_configs_flag_builds_only_requested_config(self):
        bootstrap = _load_third_party_module()
        self.assertEqual(bootstrap.parse_build_configs('Debug'), ['Debug'])
        self.assertEqual(bootstrap.parse_build_configs('Debug,Release'), ['Debug', 'Release'])
        with mock.patch.multiple(bootstrap.args, platform='Android', configs='Debug'), \
                mock.patch.object(bootstrap, 'build_package_type', return_value=True) as build_type:
            self.assertTrue(bootstrap.build_package('sfmt', '/src/sfmt', {}, None, None, header_only=False))
            self.assertEqual([call.args[2] for call in build_type.call_args_list], ['Debug'])

    def test_classify_strippable_binary_checks_magic_headers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ar_lib = root / 'libfoo.a'
            ar_lib.write_bytes(b'!<arch>\nrest')
            macho = root / 'libfoo.dylib'
            macho.write_bytes(b'\xcf\xfa\xed\xfe' + b'\x00' * 16)
            elf = root / 'libfoo.so.1'
            elf.write_bytes(b'\x7fELF' + b'\x00' * 16)
            fake = root / 'libfake.dylib'
            fake.write_bytes(b'not-a-binary')
            header = root / 'foo.h'
            header.write_bytes(b'!<arch>\n')

            self.assertEqual(PREBUILT.classify_strippable_binary(ar_lib, 'apple'), 'archive')
            self.assertEqual(PREBUILT.classify_strippable_binary(macho, 'apple'), 'shared')
            self.assertIsNone(PREBUILT.classify_strippable_binary(elf, 'apple'))
            self.assertIsNone(PREBUILT.classify_strippable_binary(fake, 'apple'))
            self.assertIsNone(PREBUILT.classify_strippable_binary(header, 'apple'))

            self.assertEqual(PREBUILT.classify_strippable_binary(ar_lib, 'elf'), 'archive')
            self.assertEqual(PREBUILT.classify_strippable_binary(elf, 'elf'), 'shared')
            self.assertIsNone(PREBUILT.classify_strippable_binary(macho, 'elf'))
            if os.name != 'nt':
                elf_link = root / 'libfoo.so'
                os.symlink('libfoo.so.1', elf_link)
                self.assertIsNone(PREBUILT.classify_strippable_binary(elf_link, 'elf'))

    def test_pack_strips_debug_copy_without_mutating_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            engine, _ = self._create_fake_engine_and_3rd(root)
            packages = json.loads((engine / 'cmake/thirdparty.json').read_text(encoding='utf-8'))['packages']
            definitions = {item['name']: item for item in packages}
            src_3rd = root / 'src_mac_3rd'
            mac_dir = src_3rd / 'MacOS-x86'
            metadata = {
                pkg['name']: {
                    'key': PREBUILT.compute_package_key(pkg, 'MacOS-x86', definitions=definitions, engine_root=engine),
                    'platform': 'MacOS-x86',
                }
                for pkg in packages[:2]
            }
            mac_dir.mkdir(parents=True)
            (mac_dir / 'build_metadata.json').write_text(json.dumps(metadata), encoding='utf-8')
            orig_bytes = b'!<arch>\n' + b'D' * 4096
            archive_lib = mac_dir / 'sfmt/lib/Debug/libSFMT.a'
            archive_lib.parent.mkdir(parents=True, exist_ok=True)
            archive_lib.write_bytes(orig_bytes)
            rj = mac_dir / 'rapidjson/include/rapidjson.h'
            rj.parent.mkdir(parents=True, exist_ok=True)
            rj.write_text('rj', encoding='utf-8')

            def fake_strip(src_path, dst_path, strip_mode, binary_kind, strip_exe, codesign_exe=None):
                dst_path.parent.mkdir(parents=True, exist_ok=True)
                dst_path.write_bytes(b'!<arch>\nSTRIPPED')
                return dst_path

            with mock.patch.object(PREBUILT, 'resolve_strip_tool', return_value=('apple', '/usr/bin/strip', None)), \
                    mock.patch.object(PREBUILT, 'strip_debug_copy', side_effect=fake_strip) as strip_mock:
                result = PREBUILT.pack_platform_archive(
                    output_root=src_3rd,
                    platform='MacOS-x86',
                    archive_path=root / 'stage/stripped.zip',
                    version='v1.0.0',
                    build_config='Debug',
                    engine_root=engine,
                    excluded={'usd'},
                )
                self.assertEqual(strip_mock.call_count, 1)
                self.assertTrue(result['manifest']['strip_debug'])
                self.assertEqual(result['stripped_files'], 1)
                self.assertEqual(result['saved_raw_bytes'], len(orig_bytes) - len(b'!<arch>\nSTRIPPED'))
                # Original source library must never be modified in place.
                self.assertEqual(archive_lib.read_bytes(), orig_bytes)
                with zipfile.ZipFile(result['archive_path'], 'r') as zf:
                    self.assertEqual(zf.read('sfmt/lib/Debug/libSFMT.a'), b'!<arch>\nSTRIPPED')

                # Disabling strip_debug keeps original payload intact.
                strip_mock.reset_mock()
                unstripped = PREBUILT.pack_platform_archive(
                    output_root=src_3rd,
                    platform='MacOS-x86',
                    archive_path=root / 'stage/unstripped.zip',
                    version='v1.0.0',
                    build_config='Debug',
                    engine_root=engine,
                    excluded={'usd'},
                    strip_debug=False,
                )
                self.assertEqual(strip_mock.call_count, 0)
                self.assertFalse(unstripped['manifest']['strip_debug'])
                with zipfile.ZipFile(unstripped['archive_path'], 'r') as zf:
                    self.assertEqual(zf.read('sfmt/lib/Debug/libSFMT.a'), orig_bytes)

    def test_linux_package_selection_and_upload_build_mode(self):
        cfg = PREBUILT.load_prebuilt_config(ROOT)
        packages = PREBUILT.load_thirdparty_packages(ROOT)
        excluded = PREBUILT.resolve_exclude_set(cfg)
        selected = {pkg['name'] for pkg in PREBUILT.select_prebuilt_packages(packages, 'Linux', excluded=excluded)}
        for required in ('sfmt', 'slang', 'jolt', 'recast', 'miniaudio', 'enet', 'tracy', 'freetype', 'assimp', 'meshoptimizer', 'stb', 'nanosvg', 'astc'):
            self.assertIn(required, selected)
        for omitted in ('usd', 'onetbb', 'cpython', 'openssl', 'GKlib', 'metis', 'dxcompiler', 'd3d12ma', 'ispc_texcomp', 'ios-cmake'):
            self.assertNotIn(omitted, selected)
        self.assertEqual(UPLOAD.main(['-p', 'Linux', '-o', '/tmp/sky_3rd', '--build', '--config', 'Debug', '--dry-run']), 0)

    def test_macos_arm_package_selection_and_upload_build_mode(self):
        cfg = PREBUILT.load_prebuilt_config(ROOT)
        packages = PREBUILT.load_thirdparty_packages(ROOT)
        definitions = {pkg['name']: pkg for pkg in packages}
        excluded = PREBUILT.resolve_exclude_set(cfg)
        selected = {pkg['name'] for pkg in PREBUILT.select_prebuilt_packages(packages, 'MacOS-arm', excluded=excluded)}
        for required in ('sfmt', 'rapidjson', 'miniaudio', 'googletest', 'vulkan_headers', 'vma', 'recast', 'enet', 'jolt', 'lz4', 'zlib', 'tracy', 'freetype', 'assimp', 'meshoptimizer', 'stb', 'nanosvg', 'astc', 'slang', 'acl'):
            self.assertIn(required, selected)
        for omitted in ('usd', 'onetbb', 'cpython', 'openssl', 'GKlib', 'metis', 'dxcompiler', 'd3d12ma', 'ispc_texcomp', 'ios-cmake'):
            self.assertNotIn(omitted, selected)
        self.assertEqual(UPLOAD.main(['-p', 'MacOS-arm', '-o', '/tmp/sky_3rd', '--build', '--config', 'Debug', '--dry-run']), 0)

        freetype = definitions['freetype']
        arm_key = PREBUILT.compute_package_key(freetype, 'MacOS-arm', definitions=definitions, engine_root=ROOT)
        x86_key = PREBUILT.compute_package_key(freetype, 'MacOS-x86', definitions=definitions, engine_root=ROOT)
        win_key = PREBUILT.compute_package_key(freetype, 'Win32', definitions=definitions, engine_root=ROOT)
        linux_key = PREBUILT.compute_package_key(freetype, 'Linux', definitions=definitions, engine_root=ROOT)
        no_arm_freetype = {k: v for k, v in freetype.items() if k != 'options_MacOS-arm'}
        self.assertNotEqual(arm_key, PREBUILT.compute_package_key(no_arm_freetype, 'MacOS-arm', definitions=definitions, engine_root=ROOT))
        self.assertEqual(x86_key, PREBUILT.compute_package_key(no_arm_freetype, 'MacOS-x86', definitions=definitions, engine_root=ROOT))
        self.assertEqual(win_key, PREBUILT.compute_package_key(no_arm_freetype, 'Win32', definitions=definitions, engine_root=ROOT))
        self.assertEqual(linux_key, PREBUILT.compute_package_key(no_arm_freetype, 'Linux', definitions=definitions, engine_root=ROOT))

    def test_linux_config_sets_pic_and_resolves_generator(self):
        bootstrap = _load_third_party_module()
        with mock.patch.object(bootstrap.shutil, 'which', return_value=None), \
                mock.patch.object(bootstrap, 'resolve_linux_ninja', return_value='/venv/bin/ninja'):
            opts = {}
            bootstrap.fill_linux_config(opts)
            self.assertEqual(opts['CMAKE_POSITION_INDEPENDENT_CODE'], 'ON')
            self.assertEqual(opts['CMAKE_MAKE_PROGRAM'], '/venv/bin/ninja')
            self.assertEqual(bootstrap.resolve_cmake_generator('Linux'), 'Ninja')

        with mock.patch.object(bootstrap, 'resolve_linux_ninja', return_value=None):
            self.assertEqual(bootstrap.resolve_cmake_generator('Linux'), 'Unix Makefiles')

    def test_extract_preserves_posix_symlinks_and_rejects_escape(self):
        if os.name == 'nt':
            self.skipTest('POSIX symlinks require a POSIX platform')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            engine, _ = self._create_fake_engine_and_3rd(root)
            packages = json.loads((engine / 'cmake/thirdparty.json').read_text(encoding='utf-8'))['packages']
            definitions = {item['name']: item for item in packages}
            src_3rd = root / 'src_linux_3rd'
            linux_dir = src_3rd / 'Linux'
            metadata = {
                pkg['name']: {
                    'key': PREBUILT.compute_package_key(pkg, 'Linux', definitions=definitions, engine_root=engine),
                    'platform': 'Linux',
                }
                for pkg in packages[:2]
            }
            linux_dir.mkdir(parents=True)
            (linux_dir / 'build_metadata.json').write_text(json.dumps(metadata), encoding='utf-8')
            lib_dir = linux_dir / 'sfmt/lib/Debug'
            lib_dir.mkdir(parents=True, exist_ok=True)
            payload = b'\x7fELF' + b'D' * 1024
            stripped_payload = b'\x7fELFSTRIPPED'
            (lib_dir / 'libassimp.so.6.0.2').write_bytes(payload)
            os.symlink('libassimp.so.6.0.2', lib_dir / 'libassimp.so.6')
            os.symlink('libassimp.so.6', lib_dir / 'libassimp.so')
            rj = linux_dir / 'rapidjson/include/rapidjson.h'
            rj.parent.mkdir(parents=True, exist_ok=True)
            rj.write_text('rj', encoding='utf-8')

            def fake_strip(src_path, dst_path, strip_mode, binary_kind, strip_exe, codesign_exe=None):
                dst_path.parent.mkdir(parents=True, exist_ok=True)
                dst_path.write_bytes(stripped_payload)
                return dst_path

            archive = root / 'stage/sky_3rd_v1.0.0_Linux_Debug.zip'
            with mock.patch.object(PREBUILT, 'resolve_strip_tool', return_value=('elf', '/usr/bin/strip', None)), \
                    mock.patch.object(PREBUILT, 'strip_debug_copy', side_effect=fake_strip) as strip_mock:
                result = PREBUILT.pack_platform_archive(
                    output_root=src_3rd,
                    platform='Linux',
                    archive_path=archive,
                    version='v1.0.0',
                    build_config='Debug',
                    engine_root=engine,
                    excluded={'usd'},
                )
                # Only the real shared object is stripped; symlinks are stored verbatim.
                self.assertEqual(strip_mock.call_count, 1)
                self.assertEqual(result['stripped_files'], 1)
            with zipfile.ZipFile(archive, 'r') as zf:
                link_info = zf.getinfo('sfmt/lib/Debug/libassimp.so')
                self.assertTrue(stat.S_ISLNK(link_info.external_attr >> 16))
                self.assertEqual(zf.read(link_info), b'libassimp.so.6')

            dst_3rd = root / 'dst_linux_3rd'
            rc = FETCH.main([
                '-p', 'Linux',
                '-o', str(dst_3rd),
                '-e', str(engine),
                '--config', 'Debug',
                '--local-archive', str(archive),
            ])
            self.assertEqual(rc, 0)
            extracted_link = dst_3rd / 'Linux/sfmt/lib/Debug/libassimp.so'
            self.assertTrue(extracted_link.is_symlink())
            self.assertEqual(os.readlink(extracted_link), 'libassimp.so.6')
            self.assertEqual(extracted_link.read_bytes(), stripped_payload)

            bad_archive = root / 'stage/bad_symlink.zip'
            with zipfile.ZipFile(bad_archive, 'w') as zf:
                bad_info = zipfile.ZipInfo('sfmt/lib/Debug/escape.so')
                bad_info.create_system = 3
                bad_info.external_attr = (stat.S_IFLNK | 0o777) << 16
                zf.writestr(bad_info, b'../../../../etc/passwd')
            with self.assertRaisesRegex(RuntimeError, 'unsafe symlink target escapes root'):
                PREBUILT.extract_archive_safely(bad_archive, root / 'dst_escape/Linux')


if __name__ == '__main__':
    unittest.main()
