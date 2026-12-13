"""Check Aurora boundaries using production includes and real CMake target definitions."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
AURORA = ROOT / 'engine/aurora'
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)


def production_files(layer):
    for directory in ('include', 'src'):
        for path in sorted((AURORA / layer / directory).rglob('*')):
            if path.is_file() and path.suffix in ('.h', '.hpp', '.inl', '.cpp'):
                yield path


class AuroraIncludeBoundaryTest(unittest.TestCase):
    def test_lower_layers_do_not_include_upper_layers_or_plugins(self):
        boundaries = {
            'core': ('framework/', 'aurora/pipeline/', 'aurora/adaptor/', 'aurora/runtime/',
                     'editor/', 'sandbox/', 'plugin/', 'plugins/'),
            'pipeline': ('framework/', 'aurora/adaptor/', 'aurora/runtime/',
                         'editor/', 'sandbox/', 'plugin/', 'plugins/'),
            'adaptor': ('aurora/runtime/', 'plugin/', 'plugins/'),
        }
        for layer, forbidden in boundaries.items():
            for path in production_files(layer):
                for include in INCLUDE.findall(path.read_text(encoding='utf-8')):
                    with self.subTest(source=path.relative_to(ROOT), include=include):
                        self.assertFalse(include.startswith(forbidden))
                        self.assertNotIn('/runtime/', include)

    def test_pipeline_shader_layouts_remain_private(self):
        private_headers = {path.name for path in (AURORA / 'pipeline/shaders').glob('*.h')}
        self.assertIn('MaterialBlock.h', private_headers)
        self.assertIn('SkinningBatch.h', private_headers)
        paths = list(production_files('adaptor'))
        paths.extend((AURORA / 'pipeline/include').rglob('*.h'))
        for path in paths:
            for include in INCLUDE.findall(path.read_text(encoding='utf-8')):
                with self.subTest(source=path.relative_to(ROOT), include=include):
                    self.assertNotIn(Path(include).name, private_headers)
                    self.assertNotIn('pipeline/shaders/', include)

    def test_renderer_host_does_not_expose_scene_or_shader_contracts(self):
        for source in ('adaptor/include/aurora/adaptor/renderer/RendererHost.h',
                       'adaptor/src/renderer/RendererHost.cpp'):
            text = (AURORA / source).read_text(encoding='utf-8')
            with self.subTest(source=source):
                for symbol in ('RegisterScenePass', 'SceneRenderFeature', 'SceneEnvironmentQuality',
                               'SceneViewSettings', 'ShaderFileSystem', 'ShaderResources'):
                    self.assertNotIn(symbol, text)
                self.assertFalse(any(include.startswith(('aurora/pipeline/', 'aurora/shader/'))
                                     for include in INCLUDE.findall(text)))


@unittest.skipUnless(shutil.which('cmake'), 'CMake is required')
class AuroraConfigurationTest(unittest.TestCase):
    def fixture(self, root):
        for directory in ('core', 'pipeline', 'adaptor', 'runtime', 'rhi/test'):
            shutil.copytree(AURORA / directory, root / 'engine/aurora' / directory)
        (root / 'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.20)
project(AuroraConfiguration LANGUAGES CXX)
set(ENGINE_ROOT "@ROOT@")
set(3RD_PATH "${CMAKE_CURRENT_SOURCE_DIR}/unused")
include("${ENGINE_ROOT}/cmake/options.cmake")
include("${ENGINE_ROOT}/cmake/functions.cmake")
enable_testing()
foreach(dependency Core Framework Animation Animation.Assets.Static Animation.GraphAssets
        Aurora.RHI.Interface Aurora.RHI.Static Aurora.ShaderCompiler.Static
        Physics.SoftBody.Interface Aurora.Cook)
    add_library(${dependency} INTERFACE)
endforeach()
add_library(3rdParty::rapidjson INTERFACE IMPORTED)
add_library(3rdParty::googletest INTERFACE IMPORTED)
add_subdirectory(engine/aurora/core)
add_subdirectory(engine/aurora/pipeline)
add_subdirectory(engine/aurora/adaptor)
add_subdirectory(engine/aurora/runtime)
file(WRITE "${CMAKE_BINARY_DIR}/aurora-targets.txt" "")
foreach(target Aurora.Renderer.Interface Aurora.Core.Static Aurora.Pipeline.Static
        Aurora.Assets.Static Aurora.Adaptor.Static Aurora.Metadata Aurora.Render
        Aurora.CoreTest Aurora.PipelineTest Aurora.AdaptorTest
        Aurora.Renderer.ModuleTest Aurora.Renderer.StaticModuleTest)
    if(TARGET ${target})
        get_target_property(kind ${target} TYPE)
        get_target_property(source ${target} SOURCE_DIR)
        get_target_property(links ${target} LINK_LIBRARIES)
        get_target_property(interface_links ${target} INTERFACE_LINK_LIBRARIES)
        get_target_property(includes ${target} INCLUDE_DIRECTORIES)
        get_target_property(public_includes ${target} INTERFACE_INCLUDE_DIRECTORIES)
        get_target_property(definitions ${target} COMPILE_DEFINITIONS)
        file(APPEND "${CMAKE_BINARY_DIR}/aurora-targets.txt"
            "${target}|${kind}|${source}|${links}|${interface_links}|${includes}|${public_includes}|${definitions}\\n")
    endif()
endforeach()
get_property(modules GLOBAL PROPERTY SKY_STATIC_MODULE_TARGETS)
file(WRITE "${CMAKE_BINARY_DIR}/static-modules.txt" "${modules}")
'''.replace('@ROOT@', ROOT.as_posix()), encoding='utf-8')

    def check_targets(self, root, targets, tests, static):
        layers = {
            'Aurora.Core.Static': ('core', {'Core', 'Aurora.RHI.Static', '3rdParty::rapidjson'}),
            'Aurora.Pipeline.Static': ('pipeline', {'Core', 'Aurora.RHI.Static', 'Aurora.Core.Static'}),
            'Aurora.Assets.Static': ('adaptor', {'Aurora.Core.Static', 'Animation.Assets.Static',
                                               'Framework', 'Core'}),
            'Aurora.Adaptor.Static': ('adaptor', {'Aurora.Assets.Static', 'Aurora.Core.Static',
                                                'Aurora.Pipeline.Static', 'Aurora.RHI.Static',
                                                'Animation', 'Framework', 'Core'}),
            'Aurora.Metadata': ('runtime', {'Aurora.Assets.Static', 'Framework'}),
            'Aurora.Render': ('runtime', {'Aurora.Adaptor.Static', 'Core'}),
        }
        for target, (directory, allowed) in layers.items():
            with self.subTest(target=target):
                self.assertIn(target, targets)
                self.assertTrue(targets[target]['source'].endswith('/engine/aurora/' + directory))
                self.assertEqual(set(targets[target]['links'].split(';')), allowed)
                for include in targets[target]['public_includes'].split(';'):
                    self.assertNotRegex(include, r'/aurora/[^/]+/(src|shaders)(/|$)')
        interface = targets['Aurora.Renderer.Interface']
        self.assertEqual(interface['kind'], 'INTERFACE_LIBRARY')
        self.assertEqual(set(interface['interface_links'].split(';')), {'Core', 'Aurora.RHI.Interface'})
        self.assertNotRegex(interface['public_includes'], r'/aurora/[^/]+/(src|shaders)(/|$)')
        self.assertNotIn('/pipeline/shaders', targets['Aurora.Adaptor.Static']['includes'])
        for target in ('Aurora.CoreTest', 'Aurora.PipelineTest', 'Aurora.AdaptorTest',
                       'Aurora.Renderer.ModuleTest', 'Aurora.Renderer.StaticModuleTest'):
            self.assertEqual(target in targets, tests, target)
        modules = {'Aurora.Metadata', 'Aurora.Render'}
        for target in modules:
            self.assertEqual(targets[target]['kind'], 'STATIC_LIBRARY' if static else 'SHARED_LIBRARY')
            if static:
                self.assertIn('SKY_MODULE_TAG=' + target.replace('.', '_'), targets[target]['definitions'])
        registered = set((root / 'build/static-modules.txt').read_text().split(';')) - {''}
        self.assertEqual(registered, modules if static else set())
        if tests:
            fixture = targets['Aurora.Renderer.StaticModuleTest']
            self.assertIn('SKY_MODULE_TAG=Aurora_Render_Contract', fixture['definitions'])
            if static:
                module_links = set(targets['Aurora.Renderer.ModuleTest']['links'].split(';'))
                self.assertTrue(modules | {'Animation.GraphAssets'} <= module_links)

    def check_source_owners(self, root, tests):
        records = [line.split(' | ', 1) for line in
                   (root / 'build/source-ownership.txt').read_text().splitlines()]
        owners = {path: set(owner.split(';')) for path, owner in records}
        asset_sources = {
            'MeshAsset.cpp', 'SkinAsset.cpp', 'MaterialReflection.cpp', 'MaterialDefinition.cpp',
            'assets/LodGroupAsset.cpp', 'assets/AuroraAssetReflection.cpp',
        }
        expected = {}
        for layer, owner in (('core', 'Aurora.Core.Static'), ('pipeline', 'Aurora.Pipeline.Static'),
                             ('adaptor', 'Aurora.Adaptor.Static')):
            source_root = root / 'engine/aurora' / layer / 'src'
            for path in source_root.rglob('*.cpp'):
                actual_owner = ('Aurora.Assets.Static'
                                if layer == 'adaptor' and path.relative_to(source_root).as_posix() in asset_sources
                                else owner)
                expected[path] = {actual_owner}
        expected[root / 'engine/aurora/runtime/src/AuroraMetadata.cpp'] = {'Aurora.Metadata'}
        registry_owners = {'Aurora.Render'}
        if tests:
            registry_owners.add('Aurora.Renderer.StaticModuleTest')
        expected[root / 'engine/aurora/runtime/src/AuroraRegistry.cpp'] = registry_owners
        self.assertIn(root / 'engine/aurora/pipeline/src/SceneMaterialContract.cpp', expected)
        self.assertIn(root / 'engine/aurora/core/src/renderer/RendererRuntime.cpp', expected)
        for source, wanted in expected.items():
            path = source.resolve().as_posix()
            with self.subTest(source=source.relative_to(root)):
                self.assertEqual(owners.get(path.lower() if os.name == 'nt' else path), wanted)

    def test_real_target_dependencies_and_source_ownership(self):
        cases = (('dynamic-shipping', False, False, False),
                 ('dynamic-tool-tests', True, True, False),
                 ('static-shipping', False, False, True),
                 ('static-tool-tests', True, True, True))
        for name, develop, tests, static in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory(prefix='sky-aurora-config-') as temporary:
                root = Path(temporary)
                self.fixture(root)
                options = [f'-DSKY_BUILD_TOOL={"ON" if develop else "OFF"}',
                           f'-DSKY_BUILD_TEST={"ON" if tests else "OFF"}',
                           f'-DSKY_MODULE_PACKAGING={"static" if static else "dynamic"}']
                result = subprocess.run(['cmake', '-S', str(root), '-B', str(root / 'build'), *options],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, encoding='utf-8', errors='replace', timeout=120)
                self.assertEqual(result.returncode, 0, result.stdout)
                fields = ('kind', 'source', 'links', 'interface_links', 'includes',
                          'public_includes', 'definitions')
                targets = {row[0]: dict(zip(fields, row[1:])) for row in (
                    line.split('|') for line in (root / 'build/aurora-targets.txt').read_text().splitlines())}
                self.check_targets(root, targets, tests, static)
                self.check_source_owners(root, tests)


if __name__ == '__main__':
    unittest.main()
