"""Exercise Audio target ownership with real CMake files and lightweight dependencies."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class AudioManifestTest(unittest.TestCase):
    def modules(self, path):
        entries = json.loads((ROOT / path).read_text(encoding='utf-8'))['modules']
        return {entry['name']: entry for entry in entries}

    def test_runtime_manifests_order_world_after_metadata_and_optional_device(self):
        for path in ('configs/modules_game.json', 'configs/modules_editor.json',
                     'engine/templates/game/configs/modules_game.json'):
            with self.subTest(path=path):
                modules = self.modules(path)
                self.assertNotIn('buildOption', modules['Audio.Metadata'])
                self.assertNotIn('buildOption', modules['Audio.World'])
                self.assertIn('Audio.Metadata', modules['Audio.World']['dependencies'])
                self.assertIn('AudioModule', modules['Audio.World']['optionalDependencies'])
                self.assertNotIn('AudioModule', modules['Audio.World']['dependencies'])
                self.assertEqual(modules['AudioModule']['buildOption'], 'SKY_BUILD_AUDIO')

    def test_offline_manifest_requires_metadata_without_world_or_device(self):
        modules = self.modules('configs/modules_asset_tool.json')
        self.assertNotIn('buildOption', modules['Audio.Metadata'])
        self.assertEqual(modules['SkyAudio.Builder']['dependencies'], ['Audio.Metadata'])
        self.assertEqual(modules['SkyAudio.Builder']['buildOption'], 'SKY_BUILD_AUDIO')
        self.assertNotIn('Audio.World', modules)
        self.assertNotIn('AudioModule', modules)


@unittest.skipUnless(shutil.which('cmake'), 'CMake is required')
class AudioConfigurationTest(unittest.TestCase):
    def fixture(self, root):
        shutil.copytree(ROOT / 'engine/audio', root / 'engine/audio')
        shutil.copytree(ROOT / 'plugins/audio', root / 'plugins/audio')
        (root / 'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.20)
project(AudioConfiguration LANGUAGES CXX)
set(ENGINE_ROOT "@ROOT@")
set(3RD_PATH "${CMAKE_CURRENT_SOURCE_DIR}/unused")
include("${ENGINE_ROOT}/cmake/options.cmake")
include("${ENGINE_ROOT}/cmake/functions.cmake")
option(SKY_BUILD_AUDIO "Build concrete Audio backend and decoder" OFF)
add_library(Core INTERFACE)
add_library(Framework INTERFACE)
add_library(3rdParty::miniaudio INTERFACE IMPORTED)
add_library(3rdParty::googletest INTERFACE IMPORTED)
function(sky_find_3rd)
endfunction()
add_subdirectory(engine/audio)
if(SKY_BUILD_AUDIO)
    add_subdirectory(plugins/audio)
endif()
file(WRITE "${CMAKE_BINARY_DIR}/audio-targets.txt" "")
foreach(target Audio AudioTest Audio.Assets.Static Audio.AssetsTest Audio.Metadata
        Audio.World.Static Audio.World Audio.WorldTest Audio.ModuleTest
        AudioBackend.Static AudioModule AudioBackendTest
        AudioBuilder.Static SkyAudio.Builder AudioBuilderTest)
    if(TARGET ${target})
        get_target_property(kind ${target} TYPE)
        get_target_property(source ${target} SOURCE_DIR)
        get_target_property(links ${target} LINK_LIBRARIES)
        get_target_property(definitions ${target} COMPILE_DEFINITIONS)
        file(APPEND "${CMAKE_BINARY_DIR}/audio-targets.txt"
            "${target}|${kind}|${source}|${links}|${definitions}\\n")
    endif()
endforeach()
get_property(modules GLOBAL PROPERTY SKY_STATIC_MODULE_TARGETS)
file(WRITE "${CMAKE_BINARY_DIR}/static-modules.txt" "${modules}")
'''.replace('@ROOT@', ROOT.as_posix()), encoding='utf-8')

    def test_target_dependencies_and_single_source_owners(self):
        cases = (
            ('disabled-shipping', False, False, False, False),
            ('disabled-tool', False, True, True, False),
            ('enabled-shipping', True, False, False, False),
            ('enabled-tool', True, True, True, False),
            ('enabled-static-tool', True, True, True, True),
            ('disabled-static', False, False, True, True),
        )
        for name, backend, develop, tests, static in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory(prefix='sky-audio-config-') as temporary:
                root = Path(temporary)
                self.fixture(root)
                options = [f'-DSKY_BUILD_AUDIO={"ON" if backend else "OFF"}',
                           f'-DSKY_BUILD_TOOL={"ON" if develop else "OFF"}',
                           f'-DSKY_BUILD_TEST={"ON" if tests else "OFF"}',
                           f'-DSKY_MODULE_PACKAGING={"static" if static else "dynamic"}']
                result = subprocess.run(['cmake', '-S', str(root), '-B', str(root / 'build'), *options],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, timeout=120)
                self.assertEqual(result.returncode, 0, result.stdout)
                targets = dict((row[0], row[1:]) for row in (
                    line.split('|') for line in (root / 'build/audio-targets.txt').read_text().splitlines()))
                layers = {
                    'Audio': ('engine/audio/core', {'Core'}),
                    'Audio.Assets.Static': ('engine/audio/assets', {'Audio', 'Framework'}),
                    'Audio.World.Static': ('engine/audio/adaptor', {'Audio.Assets.Static', 'Framework'}),
                }
                if backend:
                    layers['AudioBackend.Static'] = ('plugins/audio', {'Audio', '3rdParty::miniaudio'})
                if backend and develop:
                    layers['AudioBuilder.Static'] = ('plugins/audio/builder',
                                                     {'Audio.Assets.Static', 'Framework', '3rdParty::miniaudio'})
                for target, (directory, allowed) in layers.items():
                    self.assertIn(target, targets)
                    self.assertTrue(targets[target][1].endswith('/' + directory))
                    actual = set(targets[target][2].split(';'))
                    self.assertEqual(actual, allowed, target)
                self.assertEqual('AudioBackend.Static' in targets, backend)
                self.assertEqual('AudioBuilder.Static' in targets, backend and develop)
                self.assertEqual('AudioTest' in targets, tests)
                self.assertEqual('Audio.AssetsTest' in targets, tests)
                self.assertEqual('Audio.WorldTest' in targets, tests)
                self.assertEqual('AudioBuilderTest' in targets, backend and develop and tests)
                if static and tests:
                    if backend:
                        self.assertIn('SKY_AUDIO_TEST_STATIC_MODULES=1', targets['AudioBackendTest'][3])
                        backend_links = targets['AudioBackendTest'][2].split(';')
                        self.assertIn('AudioModule', backend_links)
                        self.assertIn('Audio.Metadata', backend_links)
                        self.assertIn('Audio.World', backend_links)
                        if develop:
                            self.assertIn('SkyAudio.Builder', backend_links)
                    if backend and develop:
                        self.assertIn('SKY_AUDIO_TEST_STATIC_MODULES=1', targets['AudioBuilderTest'][3])
                        cook_links = targets['AudioBuilderTest'][2].split(';')
                        self.assertIn('Audio.Metadata', cook_links)
                        self.assertIn('SkyAudio.Builder', cook_links)
                        self.assertNotIn('AudioModule', cook_links)
                        self.assertNotIn('Audio.World', cook_links)
                expected_modules = {'Audio.Metadata', 'Audio.World'}
                if backend:
                    expected_modules.add('AudioModule')
                if backend and develop:
                    expected_modules.add('SkyAudio.Builder')
                for module in expected_modules:
                    self.assertEqual(targets[module][0], 'STATIC_LIBRARY' if static else 'SHARED_LIBRARY')
                    if static:
                        self.assertIn('SKY_MODULE_TAG=' + module.replace('.', '_'), targets[module][3])
                modules = set((root / 'build/static-modules.txt').read_text().split(';')) - {''}
                self.assertEqual(modules, expected_modules if static else set())
                records = [line.split(' | ', 1) for line in
                           (root / 'build/source-ownership.txt').read_text().splitlines()]
                owners = {path: owner.split(';') for path, owner in records}
                production = {
                    'engine/audio/core/src/AudioRegistry.cpp': 'Audio',
                    'engine/audio/core/src/AudioEngine.cpp': 'Audio',
                    'engine/audio/assets/src/AudioClipAsset.cpp': 'Audio.Assets.Static',
                    'engine/audio/adaptor/src/AudioSystem.cpp': 'Audio.World.Static',
                }
                if backend:
                    production['plugins/audio/src/MinAudioBackend.cpp'] = 'AudioBackend.Static'
                if backend and develop:
                    production['plugins/audio/builder/src/AudioBuilder.cpp'] = 'AudioBuilder.Static'
                for source, owner in production.items():
                    path = (root / source).resolve().as_posix()
                    self.assertEqual(owners.get(path.lower() if os.name == 'nt' else path), [owner], source)


if __name__ == '__main__':
    unittest.main()
