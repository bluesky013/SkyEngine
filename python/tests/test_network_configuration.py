"""Exercise Network subsystem and transport plugin target ownership with real CMake files."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class NetworkManifestTest(unittest.TestCase):
    def modules(self, path):
        entries = json.loads((ROOT / path).read_text(encoding='utf-8'))['modules']
        return {entry['name']: entry for entry in entries}

    def test_plugins_manifest_consolidates_network_into_single_domain(self):
        plugins = json.loads((ROOT / 'plugins/plugins.json').read_text(encoding='utf-8'))['plugins']
        by_name = {entry['name']: entry for entry in plugins}
        self.assertIn('network', by_name)
        self.assertEqual(by_name['network']['dir'], 'network')
        self.assertEqual(by_name['network']['cmake_var'], 'SKY_BUILD_NETWORK_PLUGIN')
        for legacy in ('network-enet', 'network-asio', 'network-gns'):
            self.assertNotIn(legacy, by_name)

    def test_runtime_manifests_order_world_with_optional_transports(self):
        for path in ('configs/modules_game.json', 'configs/modules_editor.json',
                     'engine/templates/game/configs/modules_game.json'):
            with self.subTest(path=path):
                modules = self.modules(path)
                self.assertEqual(modules['Network.Transport.Udp']['buildOption'], 'SKY_BUILD_NETWORK_PLUGIN')
                self.assertEqual(modules['Network.Transport.Stream']['buildOption'], 'SKY_BUILD_NETWORK_STREAM_PLUGIN')
                self.assertEqual(modules['Network.World']['buildOption'], 'SKY_BUILD_NETWORK')
                self.assertIn('Network.Transport.Udp', modules['Network.World']['optionalDependencies'])
                self.assertIn('Network.Transport.Stream', modules['Network.World']['optionalDependencies'])
                self.assertNotIn('Network.Transport.Udp', modules['Network.World']['dependencies'])
                self.assertNotIn('Network.Transport.Stream', modules['Network.World']['dependencies'])
        asset_tool = self.modules('configs/modules_asset_tool.json')
        self.assertEqual(asset_tool['Network.World']['buildOption'], 'SKY_BUILD_NETWORK')


@unittest.skipUnless(shutil.which('cmake'), 'CMake is required')
class NetworkConfigurationTest(unittest.TestCase):
    def fixture(self, root, with_stream_3rd=False):
        shutil.copytree(ROOT / 'engine/network', root / 'engine/network')
        shutil.copytree(ROOT / 'plugins/network', root / 'plugins/network')
        shutil.copytree(ROOT / 'tools/dedicated_server', root / 'tools/dedicated_server')
        third_party = root / 'third_party'
        (third_party / 'enet').mkdir(parents=True)
        (third_party / 'lz4').mkdir(parents=True)
        if with_stream_3rd:
            (third_party / 'asio').mkdir(parents=True)
            (third_party / 'openssl').mkdir(parents=True)
        (root / 'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.20)
project(NetworkConfiguration LANGUAGES CXX)
set(ENGINE_ROOT "@ROOT@")
set(3RD_PATH "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
include("${ENGINE_ROOT}/cmake/options.cmake")
include("${ENGINE_ROOT}/cmake/functions.cmake")
option(SKY_BUILD_NETWORK_PLUGIN "Build Network transport plugin" ON)
add_library(Core INTERFACE)
add_library(Framework INTERFACE)
add_library(3rdParty::lz4 INTERFACE IMPORTED)
add_library(3rdParty::enet INTERFACE IMPORTED)
add_library(3rdParty::asio INTERFACE IMPORTED)
add_library(3rdParty::openssl INTERFACE IMPORTED)
add_library(3rdParty::googletest INTERFACE IMPORTED)
function(sky_find_3rd)
endfunction()
add_subdirectory(engine/network)
if(SKY_BUILD_NETWORK_PLUGIN)
    add_subdirectory(plugins/network)
endif()
if(SKY_BUILD_NETWORK AND NOT SKY_MOBILE)
    add_subdirectory(tools/dedicated_server)
endif()
file(WRITE "${CMAKE_BINARY_DIR}/network-targets.txt" "")
foreach(target Network NetworkTest NetworkBenchmark
        Network.World.Static Network.World NetworkWorldTest
        Network.Transport.Udp.Static Network.Transport.Udp NetworkUdpTransportTest
        Network.Transport.Stream.Static Network.Transport.Stream NetworkStreamTransportTest
        SkyDedicatedServer.Static SkyDedicatedServer DedicatedServerTest)
    if(TARGET ${target})
        get_target_property(kind ${target} TYPE)
        get_target_property(source ${target} SOURCE_DIR)
        get_target_property(links ${target} LINK_LIBRARIES)
        get_target_property(definitions ${target} COMPILE_DEFINITIONS)
        file(APPEND "${CMAKE_BINARY_DIR}/network-targets.txt"
            "${target}|${kind}|${source}|${links}|${definitions}\\n")
    endif()
endforeach()
get_property(modules GLOBAL PROPERTY SKY_STATIC_MODULE_TARGETS)
file(WRITE "${CMAKE_BINARY_DIR}/static-modules.txt" "${modules}")
'''.replace('@ROOT@', ROOT.as_posix()), encoding='utf-8')

    def test_target_dependencies_and_single_source_owners(self):
        cases = (
            ('core-only', False, False, False, False, False, False),
            ('world-no-plugin', True, False, False, True, False, False),
            ('world-and-udp-dynamic', True, True, False, True, False, False),
            ('world-and-udp-static', True, True, False, True, True, False),
            ('full-stream-dynamic', True, True, True, True, False, False),
            ('mobile-skips-plugins-and-ds', True, True, False, False, False, True),
        )
        for name, world, plugin, stream, tests, static, mobile in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory(prefix='sky-net-config-') as temporary:
                root = Path(temporary)
                self.fixture(root, with_stream_3rd=stream)
                options = [
                    f'-D3RD_PATH={(root / "third_party").as_posix()}',
                    f'-DSKY_BUILD_NETWORK={"ON" if world else "OFF"}',
                    f'-DSKY_BUILD_NETWORK_PLUGIN={"ON" if plugin else "OFF"}',
                    f'-DSKY_BUILD_NETWORK_STREAM={"ON" if stream else "OFF"}',
                    f'-DSKY_BUILD_TEST={"ON" if tests else "OFF"}',
                    f'-DSKY_MODULE_PACKAGING={"static" if static else "dynamic"}',
                    f'-DSKY_MOBILE={"ON" if mobile else "OFF"}',
                ]
                result = subprocess.run(['cmake', '-S', str(root), '-B', str(root / 'build'), *options],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, timeout=120)
                self.assertEqual(result.returncode, 0, result.stdout)
                targets = dict((row[0], row[1:]) for row in (
                    line.split('|') for line in (root / 'build/network-targets.txt').read_text().splitlines()))

                effective_plugin = plugin and not mobile
                effective_ds = world and not mobile

                self.assertIn('Network', targets)
                net_links = set(targets['Network'][2].split(';'))
                self.assertIn('Core', net_links)
                self.assertNotIn('Framework', net_links)
                self.assertNotIn('Network.Transport.Udp.Static', net_links)

                self.assertEqual('Network.World.Static' in targets, world)
                self.assertEqual('Network.World' in targets, world)
                self.assertEqual('SkyDedicatedServer.Static' in targets, effective_ds)
                self.assertEqual('Network.Transport.Udp.Static' in targets, effective_plugin)
                self.assertEqual('Network.Transport.Udp' in targets, effective_plugin)
                self.assertEqual('Network.Transport.Stream.Static' in targets, effective_plugin and stream)
                self.assertEqual('Network.Transport.Stream' in targets, effective_plugin and stream)
                self.assertEqual('NetworkTest' in targets, tests)
                self.assertEqual('NetworkWorldTest' in targets, world and tests)
                self.assertEqual('NetworkUdpTransportTest' in targets, effective_plugin and tests)
                self.assertEqual('NetworkStreamTransportTest' in targets, effective_plugin and stream and tests)
                self.assertEqual('DedicatedServerTest' in targets, effective_ds and tests)

                if world:
                    world_links = set(targets['Network.World.Static'][2].split(';'))
                    self.assertEqual(world_links, {'Network', 'Framework'})
                if effective_ds:
                    ds_links = set(targets['SkyDedicatedServer.Static'][2].split(';'))
                    self.assertNotIn('Network.Transport.Udp.Static', ds_links)
                    self.assertNotIn('Network.Transport.Stream.Static', ds_links)

                expected_modules = set()
                if world:
                    expected_modules.add('Network.World')
                if effective_plugin:
                    expected_modules.add('Network.Transport.Udp')
                if effective_plugin and stream:
                    expected_modules.add('Network.Transport.Stream')
                for module in expected_modules:
                    self.assertEqual(targets[module][0], 'STATIC_LIBRARY' if static else 'SHARED_LIBRARY')
                modules = set((root / 'build/static-modules.txt').read_text().split(';')) - {''}
                self.assertEqual(modules, expected_modules if static else set())

                records = [line.split(' | ', 1) for line in
                           (root / 'build/source-ownership.txt').read_text().splitlines()]
                owners = {path: owner.split(';') for path, owner in records}
                production = {
                    'engine/network/core/src/NetworkHost.cpp': 'Network',
                    'engine/network/core/src/LoopbackTransport.cpp': 'Network',
                }
                if world:
                    production['engine/network/adaptor/src/NetworkWorldSession.cpp'] = 'Network.World.Static'
                if effective_ds:
                    production['tools/dedicated_server/src/DedicatedServerHost.cpp'] = 'SkyDedicatedServer.Static'
                if effective_plugin:
                    production['plugins/network/udp/src/UdpTransport.cpp'] = 'Network.Transport.Udp.Static'
                if effective_plugin and stream:
                    production['plugins/network/stream/src/TcpTlsTransport.cpp'] = 'Network.Transport.Stream.Static'
                for source, owner in production.items():
                    path = (root / source).resolve().as_posix()
                    self.assertEqual(owners.get(path.lower() if os.name == 'nt' else path), [owner], source)

    def test_stream_option_fails_loudly_when_deps_missing(self):
        with tempfile.TemporaryDirectory(prefix='sky-net-stream-err-') as temporary:
            root = Path(temporary)
            self.fixture(root, with_stream_3rd=False)
            result = subprocess.run(
                ['cmake', '-S', str(root), '-B', str(root / 'build'),
                 f'-D3RD_PATH={(root / "third_party").as_posix()}',
                 '-DSKY_BUILD_NETWORK_PLUGIN=ON', '-DSKY_BUILD_NETWORK_STREAM=ON'],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
            self.assertNotEqual(result.returncode, 0, result.stdout)
            self.assertIn('SKY_BUILD_NETWORK_STREAM=ON requires asio and openssl', result.stdout)


if __name__ == '__main__':
    unittest.main()
