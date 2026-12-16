# Persistent metadata and runtime components have separate definition owners.
sky_add_module(TARGET Aurora.Metadata
    SOURCES src/AuroraMetadata.cpp
    LINK_LIBS Aurora.Assets.Static Framework
)
sky_add_dependency(TARGET Aurora.Metadata DEPENDENCIES Launcher SandboxEditor AssetTool)
add_dependencies(Aurora.Metadata Animation.GraphAssets)

sky_add_module(TARGET Aurora.Render
    SOURCES
        src/AuroraRegistry.cpp
    LINK_LIBS
        Aurora.Adaptor.Static
        Core
)

# backends are dlopen'd by Instance at runtime; only need them built + deployed
if (TARGET Aurora.Vulkan)
    add_dependencies(Aurora.Render Aurora.Vulkan)
endif()
if (TARGET Aurora.DX12)
    add_dependencies(Aurora.Render Aurora.DX12)
endif()
if (TARGET Aurora.Metal)
    add_dependencies(Aurora.Render Aurora.Metal)
endif()

# build Aurora.Render before the launcher so its dll lands next to the exe
sky_add_dependency(TARGET Aurora.Render DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET Aurora.Renderer.ModuleTest
        INCS ${CMAKE_CURRENT_SOURCE_DIR}/../core/test
        SOURCES ../core/test/renderer/RendererModuleTest.cpp ../core/test/renderer/RendererModuleTestMain.cpp
        LIBS Aurora.Adaptor.Static Framework 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:Aurora.Renderer.ModuleTest>
        LABELS gpu)
    if (SKY_MODULE_PACKAGING STREQUAL "static")
        target_compile_definitions(Aurora.Renderer.ModuleTest PRIVATE AURORA_RENDERER_PACKAGED_STATIC)
        target_link_libraries(Aurora.Renderer.ModuleTest Aurora.Render Aurora.Metadata Animation.GraphAssets)
    else()
        add_dependencies(Aurora.Renderer.ModuleTest Aurora.Render Aurora.Metadata)
    endif()

    # Module/session contracts that do not create a renderer stay runnable on headless CI.
    sky_add_test(TARGET Aurora.Renderer.ModuleCpuTest
        INCS ${CMAKE_CURRENT_SOURCE_DIR}/../core/test
        SOURCES ../core/test/renderer/RendererModuleCpuTest.cpp ../core/test/renderer/RendererModuleTestMain.cpp
        LIBS Aurora.Adaptor.Static Framework 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:Aurora.Renderer.ModuleCpuTest>)
    if (SKY_MODULE_PACKAGING STREQUAL "static")
        target_compile_definitions(Aurora.Renderer.ModuleCpuTest PRIVATE AURORA_RENDERER_PACKAGED_STATIC)
        target_link_libraries(Aurora.Renderer.ModuleCpuTest Aurora.Render Aurora.Metadata Animation.GraphAssets)
    else()
        add_dependencies(Aurora.Renderer.ModuleCpuTest Aurora.Render Aurora.Metadata)
        if (TARGET Aurora.ShaderCompiler)
            add_dependencies(Aurora.Renderer.ModuleCpuTest Aurora.ShaderCompiler)
        endif()
        if (SKY_DEVELOP AND (CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR CMAKE_SYSTEM_NAME STREQUAL "Windows" OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
            target_compile_definitions(Aurora.Renderer.ModuleCpuTest PRIVATE AURORA_COOK_MODULE_FIXTURE)
            target_link_libraries(Aurora.Renderer.ModuleCpuTest Physics.SoftBody.Interface)
            add_dependencies(Aurora.Renderer.ModuleCpuTest Aurora.Cook)
        endif()
    endif()

    # Verify tagged static registration on headless CI even when production modules are dynamic.
    sky_add_test(TARGET Aurora.Renderer.StaticModuleCpuTest
        INCS ${CMAKE_CURRENT_SOURCE_DIR}/../core/test
        SOURCES ../core/test/renderer/RendererModuleCpuTest.cpp ../core/test/renderer/RendererModuleTestMain.cpp src/AuroraRegistry.cpp
        LIBS Aurora.Adaptor.Static Framework 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:Aurora.Renderer.StaticModuleCpuTest>)
    target_compile_definitions(Aurora.Renderer.StaticModuleCpuTest PRIVATE
        AURORA_RENDERER_STATIC_FIXTURE SKY_MODULE_STATIC SKY_MODULE_TAG=Aurora_Render_Contract)
    sky_source_compile_variant(TARGET Aurora.Renderer.StaticModuleCpuTest OWNER Aurora.Render
        SOURCE src/AuroraRegistry.cpp
        DEFINITIONS SKY_MODULE_TAG=Aurora_Render_Contract
        REASON "Exercise the tagged static factory on headless CI independently of the production module packaging")

    # Verify tagged static registration with real GPU sessions even when production modules are dynamic.
    sky_add_test(TARGET Aurora.Renderer.StaticModuleTest
        INCS ${CMAKE_CURRENT_SOURCE_DIR}/../core/test
        SOURCES ../core/test/renderer/RendererModuleTest.cpp ../core/test/renderer/RendererModuleTestMain.cpp src/AuroraRegistry.cpp
        LIBS Aurora.Adaptor.Static Framework 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:Aurora.Renderer.StaticModuleTest>
        LABELS gpu)
    target_compile_definitions(Aurora.Renderer.StaticModuleTest PRIVATE
        AURORA_RENDERER_STATIC_FIXTURE SKY_MODULE_STATIC SKY_MODULE_TAG=Aurora_Render_Contract)
    sky_source_compile_variant(TARGET Aurora.Renderer.StaticModuleTest OWNER Aurora.Render
        SOURCE src/AuroraRegistry.cpp
        DEFINITIONS SKY_MODULE_TAG=Aurora_Render_Contract
        REASON "Exercise the tagged static factory independently of the production module packaging")
endif()
