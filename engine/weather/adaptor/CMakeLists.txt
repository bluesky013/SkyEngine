file(GLOB_RECURSE SRC_FILES src/* include/*)
sky_add_library(TARGET Weather.Adaptor.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include)
target_link_libraries(Weather.Adaptor.Static
    PUBLIC Weather.Interface Framework
    PRIVATE Weather Weather.Assets.Static)
sky_add_module(TARGET Weather.World
    SOURCES module/WeatherWorldModule.cpp
    LINK_LIBS Weather.Adaptor.Static)
sky_add_dependency(TARGET Weather.World DEPENDENCIES Launcher SandboxEditor AssetTool)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET Weather.WorldTest
        SOURCES ${TEST_FILES}
        LIBS Weather.Adaptor.Static Weather.Assets.Static Content.Assets.Static 3rdParty::googletest)
    sky_add_test(TARGET Weather.ModuleTest
        SOURCES module_test/WeatherModuleTest.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../aurora/rhi/test/main.cpp
        LIBS Weather.Interface Framework Aurora.Adaptor.Static 3rdParty::googletest)
    add_dependencies(Weather.ModuleTest Weather.Metadata Weather.World Weather.Render Aurora.Render Aurora.Metadata)
    if (SKY_BUILD_PARTICLE)
        target_link_libraries(Weather.ModuleTest Particle)
        target_compile_definitions(Weather.ModuleTest PRIVATE WEATHER_TEST_PARTICLE=1)
        add_dependencies(Weather.ModuleTest Weather.Particle Particle.Assets Particle.World)
    endif ()
endif ()
