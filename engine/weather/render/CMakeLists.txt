file(GLOB_RECURSE SRC_FILES src/* include/* decl/*)
sky_add_library(TARGET Weather.Render.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    PRIVATE_INC decl
    LINK_LIBS Weather.Interface Aurora.Core.Static)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET Weather.RenderTest
        SOURCES ${TEST_FILES}
        INCS src
        LIBS Weather.Render.Static 3rdParty::googletest)
endif ()

if (SKY_BUILD_TEST AND WIN32)
    sky_add_test(TARGET Weather.NativeTest
        SOURCES native_test/EnvironmentNativeTest.cpp
        INCS ${PROJECT_SOURCE_DIR}/engine/aurora/core/test
             ${PROJECT_SOURCE_DIR}/engine/aurora/core/test/renderer
             ${PROJECT_SOURCE_DIR}/engine/aurora/pipeline/shaders
        LIBS Weather.Render.Static Aurora.Adaptor.Static Aurora.ShaderCompiler.Static 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:Weather.NativeTest>
        LABELS gpu)
    target_compile_definitions(Weather.NativeTest PRIVATE
        SHADER_TEST_SOURCE_ROOT="$<TARGET_FILE_DIR:Weather.NativeTest>/assets/shaders"
        WEATHER_TEST_BUNDLE="$<TARGET_FILE_DIR:Weather.NativeTest>")
    add_dependencies(Weather.NativeTest Aurora.Vulkan Aurora.DX12)
    if (TARGET Particle.Render.Static)
        target_link_libraries(Weather.NativeTest Particle.Render.Static)
        target_compile_definitions(Weather.NativeTest PRIVATE WEATHER_TEST_PARTICLE=1)
    endif ()
    sky_set_dependency(TARGET Weather.NativeTest)
endif ()
