"""Configure real module targets without engine third-party libraries."""

from pathlib import Path
import subprocess
import json
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class ModuleConfigurationTest(unittest.TestCase):
    def configure(self, body):
        temporary = tempfile.TemporaryDirectory(prefix="sky-module-config-")
        self.addCleanup(temporary.cleanup)
        source = Path(temporary.name)
        (source / "owner.cpp").write_text("int value() { return 0; }\n", encoding="utf-8")
        (source / "main.cpp").write_text("int main() { return 0; }\n", encoding="utf-8")
        (source / "CMakeLists.txt").write_text(
            f'''cmake_minimum_required(VERSION 3.19)
project(ModuleConfiguration LANGUAGES CXX)
enable_testing()
set(ENGINE_ROOT "{ROOT.as_posix()}")
include("{ROOT.as_posix()}/cmake/functions.cmake")
{body}
''', encoding="utf-8")
        build = source / "build"
        result = subprocess.run(["cmake", "-S", str(source), "-B", str(build)],
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        return result, build

    def test_particle_builder_follows_development_and_test_needs(self):
        for develop, tests in ((False, False), (False, True), (True, False)):
            with self.subTest(develop=develop, tests=tests):
                result, build = self.configure(f'''
set(SKY_BUILD_PARTICLE ON)
set(SKY_DEVELOP {"ON" if develop else "OFF"})
set(SKY_BUILD_TEST {"ON" if tests else "OFF"})
set(SKY_MODULE_PACKAGING static)
foreach(dependency Core Framework Aurora.Core.Static Aurora.Adaptor.Static)
    add_library(${{dependency}} INTERFACE)
endforeach()
add_library(3rdParty::googletest INTERFACE IMPORTED)
add_subdirectory("{ROOT.as_posix()}/engine/particle" particle)
if(TARGET Particle.Builder)
    file(WRITE "${{CMAKE_BINARY_DIR}}/builder-module" "present")
endif()
if(TARGET Particle.Builder.Static)
    file(WRITE "${{CMAKE_BINARY_DIR}}/builder-library" "present")
endif()
get_property(launcher_dependencies GLOBAL PROPERTY Launcher_DEP)
file(WRITE "${{CMAKE_BINARY_DIR}}/launcher-dependencies" "${{launcher_dependencies}}")
sky_generate_static_modules("${{CMAKE_BINARY_DIR}}/RegisterStaticModules.cpp")
''')
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual((build / "builder-module").exists(), develop)
                self.assertEqual((build / "builder-library").exists(), develop or tests)
                self.assertNotIn("Particle.Builder", (build / "launcher-dependencies").read_text())
                generated = (build / "RegisterStaticModules.cpp").read_text()
                self.assertEqual('"Particle.Builder"' in generated, develop)
                self.assertIn('[] { return std::unique_ptr<sky::IModule>', generated)
                self.assertIn('extern "C" bool SkyEngineRegisterStaticModules', generated)
                self.assertIn('if (!manager.AddStaticModule(', generated)
                self.assertIn('return false;', generated)
                self.assertIn('return true;', generated)

    def test_shared_runtime_and_configure_manifest_cases(self):
        cases = json.loads((ROOT / "engine/framework/test/ModuleManifestCases.json").read_text())
        for case in cases:
            with self.subTest(case=case["name"]):
                manifest = json.dumps(case["manifest"])
                result, build = self.configure(f'''
set_property(GLOBAL PROPERTY SKY_RUNTIME_BUILD_OPTIONS Enabled Disabled)
set(Enabled ON)
set(Disabled OFF)
foreach(module Consumer Provider Metadata OFF)
    add_library(${{module}} INTERFACE)
endforeach()
file(WRITE "${{CMAKE_CURRENT_SOURCE_DIR}}/manifest.json" [==[{manifest}]==])
sky_resolve_module_manifest(selected "${{CMAKE_CURRENT_SOURCE_DIR}}/manifest.json")
file(WRITE "${{CMAKE_BINARY_DIR}}/selected" "${{selected}}")
get_target_property(consumer_dependencies Consumer MANUALLY_ADDED_DEPENDENCIES)
file(WRITE "${{CMAKE_BINARY_DIR}}/consumer-order" "${{consumer_dependencies}}")
''')
                if "expected" in case:
                    self.assertEqual(result.returncode, 0, result.stdout)
                    self.assertEqual(set(filter(None, (build / "selected").read_text().split(";"))), set(case["expected"]))
                    if case["name"] == "implicit metadata":
                        self.assertIn("Metadata", (build / "consumer-order").read_text())
                    if case["name"] == "optional disabled":
                        self.assertNotIn("Provider", (build / "consumer-order").read_text())
                else:
                    self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_enabled_missing_target_is_an_error(self):
        result, _ = self.configure('''
file(WRITE "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json" [[{"modules":[{"name":"Missing"}]}]])
sky_resolve_module_manifest(selected "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json")
''')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Enabled module target is unavailable", result.stdout)

    def test_usd_rejects_unsupported_host_profiles_before_discovery(self):
        for develop, mobile, packaging in ((False, False, "dynamic"),
                                            (True, True, "dynamic"),
                                            (True, False, "static")):
            with self.subTest(develop=develop, mobile=mobile, packaging=packaging):
                result, _ = self.configure(f'''
set(SKY_DEVELOP {"ON" if develop else "OFF"})
set(SKY_MOBILE {"ON" if mobile else "OFF"})
set(SKY_MODULE_PACKAGING {packaging})
add_subdirectory("{ROOT.as_posix()}/plugins/usd" usd)
''')
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("SKY_BUILD_USD requires a Windows/macOS", result.stdout)

    def test_usd_tool_manifest_selection_and_consumers(self):
        manifest_path = ROOT / "configs/modules_asset_tool.json"
        entries = json.loads(manifest_path.read_text())["modules"]
        options = sorted({entry["buildOption"] for entry in entries if "buildOption" in entry})
        modules = sorted({entry["name"] for entry in entries} |
                         {dependency for entry in entries for dependency in entry.get("dependencies", [])})
        for enabled in (False, True):
            with self.subTest(enabled=enabled):
                result, build = self.configure(f'''
set_property(GLOBAL PROPERTY SKY_RUNTIME_BUILD_OPTIONS {" ".join(options)})
foreach(option {" ".join(options)})
    set(${{option}} OFF)
endforeach()
set(SKY_BUILD_USD {"ON" if enabled else "OFF"})
foreach(module {" ".join(modules)})
    add_library(${{module}} INTERFACE)
endforeach()
sky_resolve_module_manifest(selected "{manifest_path.as_posix()}")
file(WRITE "${{CMAKE_BINARY_DIR}}/selected" "${{selected}}")
include("{ROOT.as_posix()}/cmake/plugin_config.cmake")
sky_plugin_apply_target_dependencies(CONFIG "{ROOT.as_posix()}/plugins/usd/plugin.json")
foreach(consumer Launcher AssetTool SandboxEditor)
    get_property(dependencies GLOBAL PROPERTY ${{consumer}}_DEP)
    file(WRITE "${{CMAKE_BINARY_DIR}}/${{consumer}}-dependencies" "${{dependencies}}")
endforeach()
''')
                self.assertEqual(result.returncode, 0, result.stdout)
                selected = set((build / "selected").read_text().split(";"))
                self.assertEqual("SkyUsd.Builder" in selected, enabled)
                self.assertEqual("SkyUsd.Metadata" in selected, enabled)
                self.assertNotIn("SkyUsd.Editor", selected)
                self.assertNotIn("SkyUsd", (build / "Launcher-dependencies").read_text())
                asset_tool_deps = (build / "AssetTool-dependencies").read_text().split(";")
                for module in ("SkyUsd.Builder", "SkyUsd.Metadata"):
                    self.assertIn(module, asset_tool_deps)
                self.assertNotIn("SkyUsd.Editor", asset_tool_deps)
                dependencies = (build / "SandboxEditor-dependencies").read_text().split(";")
                for module in ("SkyUsd.Builder", "SkyUsd.Metadata", "SkyUsd.Editor"):
                    self.assertIn(module, dependencies)

    def test_usd_editor_is_gated_and_initialized_before_sandbox(self):
        manifest_path = ROOT / "configs/modules_editor.json"
        entries = json.loads(manifest_path.read_text())["modules"]
        options = sorted({entry["buildOption"] for entry in entries if "buildOption" in entry})
        modules = sorted({entry["name"] for entry in entries} |
                         {dependency for entry in entries for field in ("dependencies", "optionalDependencies")
                          for dependency in entry.get(field, [])})
        usd_modules = {"SkyUsd.Editor", "SkyUsd.Metadata", "SkyUsd.Builder"}
        for enabled in (False, True):
            with self.subTest(enabled=enabled):
                available = modules if enabled else [module for module in modules if module not in usd_modules]
                result, build = self.configure(f'''
set_property(GLOBAL PROPERTY SKY_RUNTIME_BUILD_OPTIONS {" ".join(options)})
foreach(option {" ".join(options)})
    set(${{option}} ON)
endforeach()
set(SKY_BUILD_USD {"ON" if enabled else "OFF"})
foreach(module {" ".join(available)})
    add_library(${{module}} INTERFACE)
endforeach()
sky_resolve_module_manifest(selected "{manifest_path.as_posix()}")
file(WRITE "${{CMAKE_BINARY_DIR}}/selected" "${{selected}}")
get_target_property(dependencies SandboxModule MANUALLY_ADDED_DEPENDENCIES)
file(WRITE "${{CMAKE_BINARY_DIR}}/sandbox-dependencies" "${{dependencies}}")
if(TARGET SkyUsd.Editor)
    get_target_property(dependencies SkyUsd.Editor MANUALLY_ADDED_DEPENDENCIES)
    file(WRITE "${{CMAKE_BINARY_DIR}}/editor-dependencies" "${{dependencies}}")
    get_target_property(dependencies SkyUsd.Builder MANUALLY_ADDED_DEPENDENCIES)
    file(WRITE "${{CMAKE_BINARY_DIR}}/builder-dependencies" "${{dependencies}}")
endif()
''')
                self.assertEqual(result.returncode, 0, result.stdout)
                selected = (build / "selected").read_text().split(";")
                self.assertEqual(usd_modules.intersection(selected), usd_modules if enabled else set())
                sandbox = (build / "sandbox-dependencies").read_text().split(";")
                self.assertEqual("SkyUsd.Editor" in sandbox, enabled)
                if enabled:
                    dependencies = set((build / "editor-dependencies").read_text().split(";"))
                    self.assertEqual(dependencies, {"SkyUsd.Metadata", "SkyUsd.Builder"})
                    builder = set((build / "builder-dependencies").read_text().split(";"))
                    self.assertEqual(builder, {"SkyUsd.Metadata", "Content.Metadata", "Aurora.Metadata"})
                else:
                    self.assertFalse((build / "editor-dependencies").exists())

    def test_usd_is_never_loaded_by_game_or_audit_runtime(self):
        for filename in ("modules_game.json", "modules_asset_audit.json"):
            with self.subTest(filename=filename):
                entries = json.loads((ROOT / "configs" / filename).read_text())["modules"]
                referenced = {entry["name"] for entry in entries} | {
                    dependency for entry in entries for field in ("dependencies", "optionalDependencies")
                    for dependency in entry.get(field, [])}
                self.assertFalse(any(name.startswith("SkyUsd.") for name in referenced))
        targets = json.loads((ROOT / "plugins/usd/plugin.json").read_text())["targets"]
        consumers = {entry["name"]: set(entry.get("dependencies", [])) for entry in targets}
        self.assertEqual(consumers["SkyUsd.Editor"], {"SandboxEditor"})
        for name in ("SkyUsd.Metadata", "SkyUsd.Builder"):
            self.assertEqual(consumers[name], {"SandboxEditor", "AssetTool"})

    def test_usd_plugin_requires_editor_targets(self):
        plugins = json.loads((ROOT / "plugins/plugins.json").read_text())["plugins"]
        usd = next(plugin for plugin in plugins if plugin["name"] == "usd")
        self.assertTrue(usd["requires_editor"])

    def test_asset_tool_static_inventory_excludes_legacy_dynamic_modules(self):
        for softbody, weather, particle in ((False, False, False), (True, False, False),
                                          (False, True, False), (False, True, True)):
            with self.subTest(softbody=softbody, weather=weather, particle=particle):
                result, build = self.configure(f'''
set(SKY_DEVELOP ON)
set(SKY_MODULE_PACKAGING static)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/bin")
set_property(GLOBAL PROPERTY SKY_RUNTIME_BUILD_OPTIONS SKY_BUILD_AUDIO SKY_BUILD_JOLT SKY_BUILD_RECAST SKY_BUILD_TERRAIN SKY_BUILD_ANIMATION SKY_BUILD_PARTICLE SKY_BUILD_SOFTBODY SKY_BUILD_WEATHER SKY_BUILD_WEATHER_PARTICLE SKY_BUILD_USD)
foreach(option SKY_BUILD_AUDIO SKY_BUILD_JOLT SKY_BUILD_RECAST SKY_BUILD_TERRAIN SKY_BUILD_ANIMATION SKY_BUILD_PARTICLE SKY_BUILD_SOFTBODY SKY_BUILD_WEATHER SKY_BUILD_WEATHER_PARTICLE SKY_BUILD_USD)
    set(${{option}} OFF)
endforeach()
set(SKY_BUILD_SOFTBODY {"ON" if softbody else "OFF"})
set(SKY_BUILD_WEATHER {"ON" if weather else "OFF"})
set(SKY_BUILD_PARTICLE {"ON" if particle else "OFF"})
set(SKY_BUILD_WEATHER_PARTICLE {"ON" if weather and particle else "OFF"})
foreach(module Framework Aurora.Cook Aurora.Metadata Content.Builder.Module Animation.GraphAssets Animation.Builder Audio.Metadata Script.Metadata Content.Metadata Content.World Content.Editor SoftBody.Builder SoftBody.Assets Weather.Metadata Weather.World Weather.Render Weather.Particle Weather.Builder Particle.World Particle.Assets Particle.Builder)
    add_library(${{module}} INTERFACE)
endforeach()
set_property(GLOBAL PROPERTY SKY_STATIC_MODULE_TARGETS Content.Builder.Module Content.Metadata Content.World Content.Editor SoftBody.Builder SoftBody.Assets Weather.Metadata Weather.World Weather.Render Weather.Particle Weather.Builder)
function(sky_add_exe)
    file(WRITE "${{CMAKE_CURRENT_BINARY_DIR}}/main.cpp" "int main() {{ return 0; }}\n")
    set_source_files_properties("${{CMAKE_CURRENT_BINARY_DIR}}/main.cpp" PROPERTIES GENERATED TRUE)
    add_executable(AssetTool "${{CMAKE_CURRENT_BINARY_DIR}}/main.cpp")
endfunction()
add_subdirectory("{ROOT.as_posix()}/tools/asset_tool" tool)
get_target_property(dependencies AssetTool MANUALLY_ADDED_DEPENDENCIES)
file(WRITE "${{CMAKE_BINARY_DIR}}/asset-tool-dependencies" "${{dependencies}}")
get_target_property(dependencies SoftBody.Builder MANUALLY_ADDED_DEPENDENCIES)
file(WRITE "${{CMAKE_BINARY_DIR}}/softbody-builder-dependencies" "${{dependencies}}")
sky_runtime_resource_directory(runtime_directory)
file(GENERATE OUTPUT "${{CMAKE_BINARY_DIR}}/runtime-directory-$<CONFIG>.txt" CONTENT "${{runtime_directory}}")
''')
                self.assertEqual(result.returncode, 0, result.stdout)
                factories = (build / "tool/RegisterStaticModules.cpp").read_text()
                self.assertIn("sky_module_create_Content_Builder_Module", factories)
                self.assertNotIn("sky_module_create_Aurora_Cook", factories)
                dependencies = (build / "asset-tool-dependencies").read_text().split(";")
                for module in ("SoftBody.Builder", "SoftBody.Assets"):
                    self.assertEqual("sky_module_create_" + module.replace(".", "_") in factories, softbody)
                    self.assertEqual(module in dependencies, softbody)
                self.assertNotIn("sky_module_create_SoftBody_World", factories)
                for module in ("Weather.Metadata", "Weather.World", "Weather.Particle", "Weather.Builder"):
                    selected = weather and (module != "Weather.Particle" or particle)
                    self.assertEqual("sky_module_create_" + module.replace(".", "_") in factories, selected)
                    self.assertEqual(module in dependencies, selected)
                self.assertNotIn("sky_module_create_Weather_Render", factories)
                self.assertNotIn("Weather.Render", dependencies)
                if softbody:
                    self.assertEqual(set((build / "softbody-builder-dependencies").read_text().split(";")),
                                     {"SoftBody.Assets", "Aurora.Cook"})
                runtime_directories = sorted(build.glob("runtime-directory-*.txt"))
                self.assertTrue(runtime_directories)
                for directory in runtime_directories:
                    for name in ("modules_asset_tool.json", "modules_asset_audit.json"):
                        self.assertEqual((Path(directory.read_text()) / "configs" / name).read_bytes(),
                                         (ROOT / "configs" / name).read_bytes())

    def test_private_link_requirements_do_not_leak_to_consumers(self):
        result, build = self.configure('''
add_library(PublicDep INTERFACE)
target_compile_definitions(PublicDep INTERFACE PUBLIC_REQUIREMENT)
add_library(PrivateDep INTERFACE)
target_compile_definitions(PrivateDep INTERFACE PRIVATE_REQUIREMENT)
sky_add_library(TARGET Subject STATIC SOURCES owner.cpp
    PUBLIC_LINK_LIBS PublicDep PRIVATE_LINK_LIBS PrivateDep)
add_executable(Consumer main.cpp)
target_link_libraries(Consumer PRIVATE Subject)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/subject-definitions"
    CONTENT "$<TARGET_PROPERTY:Subject,COMPILE_DEFINITIONS>")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/consumer-definitions"
    CONTENT "$<TARGET_PROPERTY:Consumer,COMPILE_DEFINITIONS>")
''')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("PRIVATE_REQUIREMENT", (build / "subject-definitions").read_text())
        consumer = (build / "consumer-definitions").read_text()
        self.assertIn("PUBLIC_REQUIREMENT", consumer)
        self.assertNotIn("PRIVATE_REQUIREMENT", consumer)

    def test_recast_builder_and_tool_manifest_boundaries(self):
        for develop, tests in ((False, False), (False, True), (True, False)):
            with self.subTest(develop=develop, tests=tests):
                result, build = self.configure(f'''
set(SKY_DEVELOP {"ON" if develop else "OFF"})
set(SKY_BUILD_TEST {"ON" if tests else "OFF"})
set(SKY_MOBILE OFF)
set(SKY_MODULE_PACKAGING static)
foreach(dependency Core Framework Navigation Physics Content.Assets.Static RecastNavigation.Shared.Static RecastNavigation.Static RecastNavigation.Runtime.Static RecastNavigation)
    add_library(${{dependency}} INTERFACE)
endforeach()
add_library(3rdParty::googletest INTERFACE IMPORTED)
if ((SKY_DEVELOP OR SKY_BUILD_TEST) AND NOT SKY_MOBILE)
    add_subdirectory("{ROOT.as_posix()}/plugins/recast/builder" recast_builder)
endif()
if(TARGET SkyNavigation.Builder)
    file(WRITE "${{CMAKE_BINARY_DIR}}/builder-module" "present")
endif()
if(TARGET NavigationBuilder.Static)
    file(WRITE "${{CMAKE_BINARY_DIR}}/builder-library" "present")
endif()
foreach(consumer Launcher SandboxEditor AssetTool)
    get_property(dependencies GLOBAL PROPERTY ${{consumer}}_DEP)
    file(WRITE "${{CMAKE_BINARY_DIR}}/${{consumer}}-dependencies" "${{dependencies}}")
endforeach()
''')
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual((build / "builder-module").exists(), develop)
                self.assertEqual((build / "builder-library").exists(), develop or tests)
                self.assertNotIn("SkyNavigation.Builder", (build / "Launcher-dependencies").read_text())
                for consumer in ("SandboxEditor", "AssetTool"):
                    self.assertEqual("SkyNavigation.Builder" in (build / f"{consumer}-dependencies").read_text(), develop)

        manifest_path = ROOT / "configs/modules_asset_tool.json"
        entries = json.loads(manifest_path.read_text())["modules"]
        options = sorted({entry["buildOption"] for entry in entries if "buildOption" in entry})
        modules = sorted({entry["name"] for entry in entries} |
                         {dependency for entry in entries for field in ("dependencies", "optionalDependencies")
                          for dependency in entry.get(field, [])})
        for recast, jolt in ((False, False), (True, False), (True, True)):
            with self.subTest(recast=recast, jolt=jolt):
                result, build = self.configure(f'''
set_property(GLOBAL PROPERTY SKY_RUNTIME_BUILD_OPTIONS {" ".join(options)})
foreach(option {" ".join(options)})
    set(${{option}} OFF)
endforeach()
set(SKY_BUILD_RECAST {"ON" if recast else "OFF"})
set(SKY_BUILD_JOLT {"ON" if jolt else "OFF"})
foreach(module {" ".join(modules)})
    add_library(${{module}} INTERFACE)
endforeach()
sky_resolve_module_manifest(selected "{manifest_path.as_posix()}")
file(WRITE "${{CMAKE_BINARY_DIR}}/selected" "${{selected}}")
get_target_property(nav_deps SkyNavigation.Builder MANUALLY_ADDED_DEPENDENCIES)
file(WRITE "${{CMAKE_BINARY_DIR}}/nav-deps" "${{nav_deps}}")
''')
                self.assertEqual(result.returncode, 0, result.stdout)
                selected = set((build / "selected").read_text().split(";"))
                self.assertEqual("SkyNavigation.Builder" in selected, recast)
                self.assertEqual("RecastNavigation" in selected, recast)
                self.assertEqual("JoltPhysicsModule" in selected, jolt)
                nav_deps = (build / "nav-deps").read_text().split(";")
                if recast:
                    self.assertIn("RecastNavigation", nav_deps)
                    self.assertIn("Content.Metadata", nav_deps)
                    self.assertEqual("JoltPhysicsModule" in nav_deps, jolt)


if __name__ == "__main__":
    unittest.main()
