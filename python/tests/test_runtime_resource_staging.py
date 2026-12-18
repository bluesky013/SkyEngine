"""Verify resource ownership across CLI packaging and standalone native builds."""

import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

SPEC = importlib.util.spec_from_file_location('resource_package', Path(__file__).parents[1] / 'package_project.py')
PACKAGE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PACKAGE)


class RuntimeResourceStagingTest(unittest.TestCase):
    def test_explicit_descriptor_controls_startup_and_world_selection(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            project, engine, destination = root / 'project', root / 'engine', root / 'stage'
            (project / 'assets').mkdir(parents=True)
            (engine / 'configs').mkdir(parents=True)
            (engine / 'configs/modules_game.json').write_text('{"modules": []}')
            for name in ('first', 'selected'):
                (project / 'assets' / (name + '.world')).write_text('{"assetRoots": []}')
                (project / (name + '.skyproj')).write_text(json.dumps({'defaultScene': name + '.world'}))
            selected = {'defaultScene': 'selected.world'}
            preset = {'platform': 'windows', 'worlds': ['selected.world'], 'bundles': ['common']}
            with mock.patch.object(PACKAGE, 'project_modules', return_value=({}, None)), \
                    mock.patch.object(PACKAGE, 'stage_module_sources', return_value=None), \
                    mock.patch.object(PACKAGE, 'find_asset_tool', return_value=engine / 'AssetTool.exe'), \
                    mock.patch.object(PACKAGE.subprocess, 'run', return_value=SimpleNamespace(returncode=0)):
                self.assertTrue(PACKAGE.stage_runtime_resources(engine, project, preset, destination, True, descriptor=selected))
            startup = json.loads((destination / 'configs/modules_game.json').read_text())
            self.assertEqual(startup['game']['defaultScene'], 'selected.world')
            roots = json.loads((destination / 'products/asset-roots.json').read_text())
            self.assertEqual([v['path'] for v in roots['roots']], ['selected.world'])

    def test_created_project_stages_weather_modules_for_development_and_shipping(self):
        with tempfile.TemporaryDirectory() as temp:
            created = subprocess.run([sys.executable, str(PACKAGE.REPO_ROOT / 'python/package_project.py'),
                                      'create', '--dir', temp, '--name', 'WeatherSmoke'],
                                     capture_output=True, text=True)
            self.assertEqual(created.returncode, 0, created.stdout + created.stderr)
            project = Path(temp) / 'WeatherSmoke'
            expected = {
                'Weather.Metadata': ('SKY_BUILD_WEATHER', set()),
                'Weather.World': ('SKY_BUILD_WEATHER', {'Weather.Metadata'}),
                'Weather.Render': ('SKY_BUILD_WEATHER', {'Weather.Metadata', 'Aurora.Render'}),
            }
            for development in (True, False):
                with self.subTest(development=development):
                    destination = Path(temp) / ('stage-' + str(development))
                    self.assertTrue(PACKAGE.stage_configs(PACKAGE.REPO_ROOT, project, destination, development))
                    startup = json.loads((destination / 'modules_game.json').read_text(encoding='utf-8'))
                    modules = {module['name']: module for module in startup['modules']}
                    for name, (option, dependencies) in expected.items():
                        self.assertIn(name, modules)
                        self.assertEqual(modules[name]['buildOption'], option)
                        self.assertEqual(set(modules[name]['dependencies']), dependencies)

    def test_default_world_matches_packaged_asset_paths(self):
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp) / 'project'
            world = project / 'assets/worlds/default.world'
            world.parent.mkdir(parents=True)
            world.write_text('{"assetRoots":[]}', encoding='utf-8')
            descriptor = {'name': 'World staging test', 'defaultScene': 'worlds/default.world'}
            (project / 'Stage.skyproj').write_text(json.dumps(descriptor), encoding='utf-8')
            worlds, _, error = PACKAGE.collect_world_documents(project, {'platform': 'windows'})
            self.assertIsNone(error)
            asset_paths = {world.relative_to(project / 'assets').as_posix() for world in worlds}
            self.assertIn(descriptor['defaultScene'], asset_paths)
            for development in (True, False):
                with self.subTest(development=development):
                    destination = Path(temp) / ('stage-' + str(development))
                    self.assertTrue(PACKAGE.stage_configs(PACKAGE.REPO_ROOT, project, destination, development))
                    startup = json.loads((destination / 'modules_game.json').read_text(encoding='utf-8'))
                    self.assertEqual(startup['game']['defaultScene'], descriptor['defaultScene'])

    def test_weather_cook_products_survive_development_and_shipping_staging(self):
        with tempfile.TemporaryDirectory() as temp, mock.patch('builtins.print'):
            project = Path(temp) / 'project'
            project.mkdir()
            (project / 'Smoke.skyproj').write_text('{"name":"Smoke"}', encoding='utf-8')
            tool = project / 'ShaderCookTool.exe'
            tool.touch()
            preset = {'name': 'shipping', 'platform': 'windows', 'shaderTargets': ['vulkan']}
            index = b'compiler product index'

            def compile_requests(command, **kwargs):
                usage, sources, products = map(Path, command[1:])
                requests = json.loads(usage.read_text(encoding='utf-8'))['entries']
                self.assertEqual({entry['entry'] for entry in requests if entry['path'] == 'weather/Environment.slang'},
                                 {'VSMain', 'FSMain', 'FSIntegrate', 'FSResolve'})
                manifest = json.loads((sources / 'shader-sources.json').read_text(encoding='utf-8'))
                weather = next(module for module in manifest['modules'] if module['owner'] == 'weather')
                self.assertEqual(weather['dependencies'], ['aurora'])
                self.assertIn('weather/Environment.slang', weather['files'])
                self.assertTrue((sources / 'weather/Environment.slang').is_file())
                (products / 'vulkan').mkdir(parents=True)
                (products / 'vulkan/index.bin').write_bytes(index)
                return SimpleNamespace(returncode=0, stdout='', stderr='')

            with mock.patch.object(PACKAGE, 'shader_cook_tool', return_value=tool), \
                    mock.patch('shader_project.subprocess.run', side_effect=compile_requests) as compiler:
                self.assertTrue(PACKAGE.prepare_shader_products(PACKAGE.REPO_ROOT, project, preset))
                compiler.assert_called_once()

            destination = Path(temp) / 'stage'
            for development in (True, False):
                with self.subTest(development=development):
                    self.assertTrue(PACKAGE.stage_runtime_resources(PACKAGE.REPO_ROOT, project, preset, destination, development))
                    shader_sources = destination / 'assets/shaders'
                    self.assertEqual(shader_sources.exists(), development)
                    if development:
                        self.assertTrue((shader_sources / 'weather/Environment.slang').is_file())
                    products = destination / 'products/shaders'
                    self.assertEqual((products / 'vulkan/index.bin').read_bytes(), index)
                    usage = json.loads((products / 'requirements.json').read_text(encoding='utf-8'))
                    self.assertEqual({entry['entry'] for entry in usage['entries'] if entry['path'] == 'weather/Environment.slang'},
                                     {'VSMain', 'FSMain', 'FSIntegrate', 'FSResolve'})
                    startup = json.loads((destination / 'configs/modules_game.json').read_text(encoding='utf-8'))
                    modules = {module['name'] for module in startup['modules']}
                    self.assertIn('Weather.Render', modules)
                    self.assertEqual('Aurora.ShaderCompiler' in modules, development)

    def test_native_build_has_one_resource_owner(self):
        template = (PACKAGE.REPO_ROOT / 'engine/templates/game/native/CMakeLists.txt').read_text()
        defaults = template[template.index('set(_sky_deploy_resources_default ON)'):
                            template.index('set(_sky_project_native_directory')]
        deployment = template[template.index('# Mobile assets are prepared'):
                              template.index('function(_sky_collect_imported_runtimes')]
        deployment = (defaults + deployment).replace('{{PROJECT_NAME}}', 'Smoke')
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            script = root / 'python/package_project.py'
            script.parent.mkdir()
            script.write_text('from pathlib import Path\nimport sys\n'
                              'Path(sys.argv[sys.argv.index("--destination") + 1], "calls.txt").open("a").write("stage\\n")\n')
            for platform, managed, expected in [('Android', None, 0), ('OHOS', None, 0),
                                                 ('Darwin', None, 1), ('iOS', 'OFF', 0),
                                                 ('Darwin', 'OFF', 0), ('Windows', None, 1)]:
                with self.subTest(platform=platform, managed=managed):
                    source = root / (platform + str(managed))
                    output = source / 'bin'
                    output.mkdir(parents=True)
                    (output / 'keep.bin').write_bytes(b'unchanged')
                    (source / 'CMakeLists.txt').write_text(
                        'cmake_minimum_required(VERSION 3.20)\nproject(Smoke NONE)\n'
                        'set(CMAKE_SYSTEM_NAME "' + platform + '")\n'
                        + ('set(ANDROID TRUE)\n' if platform == 'Android' else '')
                        + 'set(ENGINE_ROOT "' + root.as_posix() + '")\n'
                        'add_executable(Launcher IMPORTED GLOBAL)\n'
                        'set_target_properties(Launcher PROPERTIES IMPORTED_LOCATION "' + (output / 'Launcher').as_posix() + '")\n'
                        + deployment, encoding='utf-8')
                    command = ['cmake', '-S', str(source), '-B', str(source / 'build'),
                               '-DPython3_EXECUTABLE=' + sys.executable]
                    if managed:
                        command += ['-DSKY_DEPLOY_RUNTIME_RESOURCES=' + managed]
                    for command in (command, ['cmake', '--build', str(source / 'build'), '--target', 'SmokeDeploy', '--config', 'Debug']):
                        result = subprocess.run(command, capture_output=True)
                        self.assertEqual(result.returncode, 0, (result.stdout + result.stderr).decode('utf-8', errors='replace'))
                    calls = output / 'calls.txt'
                    self.assertEqual(calls.read_text().count('stage') if calls.exists() else 0, expected)
                    self.assertEqual((output / 'keep.bin').read_bytes(), b'unchanged')

    def test_mobile_generation_stages_identical_runtime_content_before_native_build(self):
        with tempfile.TemporaryDirectory() as temp, mock.patch('builtins.print'):
            PACKAGE.cmd_create(SimpleNamespace(engine=None, dir=temp, name='Smoke', force=False))
            project = Path(temp) / 'Smoke'
            (project / 'Smoke.skyproj').write_text('{"name":"Smoke"}', encoding='utf-8')
            (project / 'export_presets.json').write_text(json.dumps([
                {'name': platform, 'platform': platform, 'bundleId': 'com.example.smoke', 'cacheVariables': {'SKY_DEVELOP': True}}
                for platform in ('android', 'harmonyos')]), encoding='utf-8')
            marker = project / 'products/common/probe.bin'
            marker.parent.mkdir(parents=True, exist_ok=True)
            marker.write_bytes(b'cooked')
            for platform, relative, builder in [('android', 'app/src/main/assets', 'package_android'),
                                                 ('harmonyos', 'entry/src/main/resources/rawfile', 'package_harmonyos')]:
                resources = project / 'build' / platform / relative

                def build(*args, **kwargs):
                    self.assertEqual((resources / 'products/common/probe.bin').read_bytes(), b'cooked')
                    self.assertTrue((resources / 'configs/modules_game.json').is_file())
                    self.assertTrue((resources / 'assets/shaders/shader-sources.json').is_file())
                    self.assertTrue(list((resources / 'assets/shaders').rglob('*.slang')))

                with self.subTest(platform=platform), mock.patch.object(PACKAGE, 'run_cook', return_value=True), \
                        mock.patch.object(PACKAGE, 'prepare_shader_products', return_value=True), \
                        mock.patch.object(PACKAGE, builder, side_effect=build) as native, \
                        mock.patch.object(PACKAGE, 'stage_runtime_resources', wraps=PACKAGE.stage_runtime_resources) as stage:
                    result = PACKAGE.cmd_package(SimpleNamespace(engine=None, project=str(project), preset=platform))
                    self.assertEqual(result, 0)
                    self.assertEqual(stage.call_count, 1)
                    native.assert_called_once()

    def test_apple_package_disables_native_staging_and_generate_restores_it(self):
        with tempfile.TemporaryDirectory() as temp:
            project = Path(temp)
            for platform in ('ios', 'macos'):
                for build in (False, True):
                    with self.subTest(platform=platform, build=build), \
                            mock.patch.object(PACKAGE, 'prepare_ios_orientation', return_value='-DSKY_IOS_INFO_PLIST=unused'), \
                            mock.patch.object(PACKAGE, 'find_apple_app', return_value=None), \
                            mock.patch.object(PACKAGE, 'run_cook', return_value=True), \
                            mock.patch.object(PACKAGE, 'prepare_shader_products', return_value=True), \
                            mock.patch.object(PACKAGE, 'run_cmake_preset') as native, \
                            mock.patch.object(PACKAGE, 'collect_apple_package', return_value=project / 'app.zip') as collect:
                        PACKAGE._prepare(PACKAGE.REPO_ROOT, project, {'platform': platform, 'signing': 'off'},
                                         {'{{PROJECT_NAME}}': 'Smoke', '{{APPLICATION_ID}}': 'com.example.smoke'}, {}, build)
                        self.assertEqual(native.call_args.kwargs['extra'][-1],
                                         '-DSKY_DEPLOY_RUNTIME_RESOURCES=' + ('OFF' if build else 'ON'))
                        self.assertEqual(collect.call_count, int(build))

    def test_failed_cook_retires_deliverables_on_every_packaged_platform(self):
        with tempfile.TemporaryDirectory() as temp, mock.patch('builtins.print'):
            PACKAGE.cmd_create(SimpleNamespace(engine=None, dir=temp, name='Smoke', force=False))
            project = Path(temp) / 'Smoke'
            layouts = {
                'android': ['Smoke-debug.apk', 'app/build/outputs/apk/debug/app-debug.apk'],
                'harmonyos': ['Smoke-debug-signed.hap', 'entry/build/default/outputs/default/entry-default-signed.hap'],
                'ios': ['Smoke-unsigned.ipa'],
                'macos': ['Smoke-macos.zip'],
            }
            for platform, names in layouts.items():
                with self.subTest(platform=platform):
                    output = project / 'build' / platform
                    old = [output / name for name in names]
                    for path in old:
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_bytes(b'old package')
                    marker = output / 'keep-cache.bin'
                    marker.write_bytes(b'keep')
                    with mock.patch.object(PACKAGE, 'run_cook', return_value=False), \
                            mock.patch.object(PACKAGE, 'stage_runtime_resources') as stage, \
                            mock.patch.object(PACKAGE, 'run_cmake_preset') as native, \
                            mock.patch.object(PACKAGE, 'package_android') as android, \
                            mock.patch.object(PACKAGE, 'package_harmonyos') as harmony:
                        result = PACKAGE.cmd_package(SimpleNamespace(engine=None, project=str(project), preset='Smoke-' + platform))
                        self.assertEqual(result, 1)
                        for action in (stage, native, android, harmony):
                            action.assert_not_called()
                    self.assertTrue(all(not path.exists() for path in old))
                    self.assertEqual(marker.read_bytes(), b'keep')


if __name__ == '__main__':
    unittest.main()
