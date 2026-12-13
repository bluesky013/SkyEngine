"""Pinned SDK dependency closure and relocatable installation contracts."""

import importlib.util
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location('usd_third_party', ROOT / 'python/third_party.py')
BOOTSTRAP = importlib.util.module_from_spec(SPEC)
with mock.patch.object(sys, 'argv', [str(SPEC.origin)]):
    SPEC.loader.exec_module(BOOTSTRAP)


class UsdThirdPartyTest(unittest.TestCase):
    def test_single_usd_target_includes_dependency_once_before_sdk(self):
        packages = [{'name': 'usd', 'dependencies': ['onetbb']}, {'name': 'onetbb'}, {'name': 'unrelated'}]
        self.assertEqual([package['name'] for package in BOOTSTRAP.selected_packages(packages, 'usd')],
                         ['onetbb', 'usd'])
        self.assertEqual([package['name'] for package in BOOTSTRAP.selected_packages(packages, None)],
                         ['onetbb', 'usd', 'unrelated'])

    def test_dependency_pin_change_invalidates_sdk_cache(self):
        with tempfile.TemporaryDirectory() as temporary:
            engine = Path(temporary)
            (engine / 'cmake').mkdir()
            sdk = {'name': 'usd', 'commit': 'a' * 40, 'dependencies': ['onetbb']}
            dependency = {'name': 'onetbb', 'commit': 'b' * 40}
            manifest = engine / 'cmake/thirdparty.json'
            with mock.patch.object(BOOTSTRAP.args, 'engine', str(engine)):
                manifest.write_text(json.dumps({'packages': [sdk, dependency]}))
                before = BOOTSTRAP.compute_package_key(sdk, 'Win32')
                dependency['commit'] = 'c' * 40
                manifest.write_text(json.dumps({'packages': [sdk, dependency]}))
                self.assertNotEqual(before, BOOTSTRAP.compute_package_key(sdk, 'Win32'))

    def test_complete_prefix_preserves_resources_exports_and_runtime_symlink(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            install = root / 'install'
            for relative in ('lib/usd/plugInfo.json', 'cmake/pxrTargets.cmake', 'pxrConfig.cmake',
                             'lib/libusd_ms.dylib', 'share/licenses/usd/LICENSE.txt'):
                file = install / relative
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_text(relative)
            (install / 'lib/libusd.dylib').symlink_to('libusd_ms.dylib')
            with mock.patch.multiple(BOOTSTRAP.args, output=str(root / 'output'), platform='MacOS-x86'):
                BOOTSTRAP.copy_package('usd', str(install), 'Debug', 'config-prefix')
                published = root / 'output/MacOS-x86/usd/Debug'
                self.assertEqual((published / 'lib/usd/plugInfo.json').read_text(), 'lib/usd/plugInfo.json')
                self.assertTrue((published / 'cmake/pxrTargets.cmake').is_file())
                self.assertTrue((published / 'lib/libusd.dylib').is_symlink())
                self.assertEqual((published / 'lib/libusd.dylib').readlink(), Path('libusd_ms.dylib'))

    def test_pinned_sdk_rejects_environment_cmake_overrides_before_build(self):
        with mock.patch.dict('os.environ', {'SKY_3RD_CMAKE_ARGS': '-DPXR_BUILD_IMAGING=ON'}), \
                mock.patch.object(BOOTSTRAP, 'run_cmake') as run:
            self.assertFalse(BOOTSTRAP.build_package_type('usd', 'unused', 'Debug', {}, None, None,
                                                         install_layout='config-prefix'))
            run.assert_not_called()

    def test_required_exports_and_notices_are_checked_before_sdk_acceptance(self):
        for name in ('usd', 'onetbb'):
            with self.subTest(package=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                package = {'name': name, 'commit': 'a' * 40, 'install_layout': 'config-prefix'}
                for config in ('Debug', 'Release'):
                    prefix = root / 'MacOS-x86' / name / config
                    required = BOOTSTRAP.sdk_required_files(name, config)
                    for relative in required:
                        path = prefix / relative
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_text(relative)
                    manifest = {
                        'commit': package['commit'], 'platform': 'MacOS-x86',
                        'configuration': config, 'required_files': required}
                    if name == 'usd':
                        dependency = root / 'MacOS-x86/onetbb' / config / 'sky-sdk.json'
                        dependency.parent.mkdir(parents=True, exist_ok=True)
                        dependency.write_text(json.dumps({'commit': 'b' * 40, 'configuration': config}))
                        manifest['dependencies'] = {'onetbb': json.loads(dependency.read_text())}
                    (prefix / 'sky-sdk.json').write_text(json.dumps(manifest))
                with mock.patch.object(BOOTSTRAP.args, 'output', str(root)), \
                        mock.patch.object(BOOTSTRAP, 'apple_artifact_error', return_value=None):
                    self.assertIsNone(BOOTSTRAP.package_output_error(package, 'MacOS-x86'))
                    package['options'] = {'PINNED_OPTION': 'ON'}
                    self.assertIn('option mismatch', BOOTSTRAP.package_output_error(package, 'MacOS-x86'))
                    del package['options']
                    if name == 'usd':
                        dependency = root / 'MacOS-x86/onetbb/Debug/sky-sdk.json'
                        previous = dependency.read_bytes()
                        dependency.write_text(json.dumps({'commit': 'c' * 40, 'configuration': 'Debug'}))
                        self.assertIn('dependency identity mismatch', BOOTSTRAP.package_output_error(package, 'MacOS-x86'))
                        dependency.write_bytes(previous)
                    prefix = root / 'MacOS-x86' / name / 'Debug'
                    required = BOOTSTRAP.sdk_required_files(name, 'Debug')
                    for relative in (required[2], required[-1]):
                        path = prefix / relative
                        previous = path.read_bytes()
                        path.unlink()
                        self.assertIn(str(path), BOOTSTRAP.package_output_error(package, 'MacOS-x86'))
                        path.write_bytes(previous)
                    manifest_path = prefix / 'sky-sdk.json'
                    manifest = json.loads(manifest_path.read_text())
                    manifest['required_files'].pop()
                    manifest_path.write_text(json.dumps(manifest))
                    self.assertIn('manifest mismatch', BOOTSTRAP.package_output_error(package, 'MacOS-x86'))

    def test_sdk_license_staging_keeps_complete_tbb_notice_and_records_binary_processing(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            source.mkdir()
            for filename in ('LICENSE.txt', 'NOTICE.txt', 'third-party-programs.txt'):
                (source / filename).write_text('complete upstream ' + filename)
            manifest = {'commit': 'b' * 40, 'platform': 'MacOS-x86', 'configuration': 'Debug'}
            self.assertTrue(BOOTSTRAP.stage_sdk_licenses('onetbb', source, root / 'sdk', manifest))
            self.assertEqual((root / 'sdk/share/licenses/onetbb/third-party-programs.txt').read_bytes(),
                             (source / 'third-party-programs.txt').read_bytes())
            self.assertTrue(BOOTSTRAP.stage_sdk_licenses('usd', source, root / 'sdk', manifest))
            note = (root / 'sdk/share/licenses/usd/SKYENGINE-MODIFICATIONS.txt').read_text()
            self.assertIn(manifest['commit'], note)
            self.assertIn('@loader_path', note)
            self.assertIn('ad-hoc', note)
            (source / 'third-party-programs.txt').unlink()
            self.assertFalse(BOOTSTRAP.stage_sdk_licenses('onetbb', source, root / 'failed', manifest))
            self.assertFalse((root / 'failed').exists())

    def test_usd_runtime_normalization_removes_build_search_path_and_resigns(self):
        commands = '''cmd LC_RPATH
path /sdk/onetbb/Debug/lib (offset 12)
cmd LC_RPATH
path @loader_path/lib (offset 12)
'''
        result = SimpleNamespace(returncode=0, stdout=commands, stderr='')
        with mock.patch.object(BOOTSTRAP.subprocess, 'run', return_value=result) as run:
            self.assertTrue(BOOTSTRAP.normalize_usd_macos_runtime('/sdk/usd/Debug',
                            {'TBB_DIR': '/sdk/onetbb/Debug/lib/cmake/TBB'}))
            library = '/sdk/usd/Debug/lib/libusd_ms.dylib'
            run.assert_has_calls([
                mock.call(['otool', '-l', library], capture_output=True, text=True, check=False),
                mock.call(['install_name_tool', '-delete_rpath', '/sdk/onetbb/Debug/lib', library], capture_output=True, text=True, check=False),
                mock.call(['install_name_tool', '-delete_rpath', '@loader_path/lib', library], capture_output=True, text=True, check=False),
                mock.call(['install_name_tool', '-add_rpath', '@loader_path', library], capture_output=True, text=True, check=False),
                mock.call(['codesign', '--force', '--sign', '-', '--timestamp=none', library], capture_output=True, text=True, check=False),
            ])

    def test_unknown_runtime_search_path_fails_before_binary_mutation(self):
        result = SimpleNamespace(returncode=0, stdout='cmd LC_RPATH\npath /other/sdk (offset 12)\n', stderr='')
        with mock.patch.object(BOOTSTRAP.subprocess, 'run', return_value=result) as run:
            self.assertFalse(BOOTSTRAP.normalize_usd_macos_runtime('/sdk/usd/Debug',
                             {'TBB_DIR': '/sdk/onetbb/Debug/lib/cmake/TBB'}))
            self.assertEqual(run.call_count, 1)

    def test_each_runtime_tool_failure_stops_before_further_processing(self):
        success = SimpleNamespace(returncode=0, stdout='cmd LC_RPATH\npath /sdk/onetbb/Debug/lib (offset 12)\n'
                                  'cmd LC_RPATH\npath @loader_path/lib (offset 12)\n', stderr='')
        failure = SimpleNamespace(returncode=9, stdout='', stderr='fixture failure')
        for index in range(5):
            with self.subTest(step=index), mock.patch.object(BOOTSTRAP.subprocess, 'run',
                    side_effect=[success] * index + [failure]) as run:
                self.assertFalse(BOOTSTRAP.normalize_usd_macos_runtime('/sdk/usd/Debug',
                                 {'TBB_DIR': '/sdk/onetbb/Debug/lib/cmake/TBB'}))
                self.assertEqual(run.call_count, index + 1)


if __name__ == '__main__':
    unittest.main()
