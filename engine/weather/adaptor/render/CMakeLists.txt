file(GLOB_RECURSE SRC_FILES src/* include/*)
sky_add_library(TARGET Weather.RenderAdaptor.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    LINK_LIBS Weather.Render.Static Framework Aurora.Adaptor.Static)
sky_add_module(TARGET Weather.Render
    SOURCES module/WeatherRenderModule.cpp
    LINK_LIBS Weather.RenderAdaptor.Static)
sky_add_dependency(TARGET Weather.Render DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET Weather.RenderAdaptorTest
        SOURCES ${TEST_FILES}
        INCS ${CMAKE_CURRENT_SOURCE_DIR}/../../../aurora/adaptor/test
        LIBS Weather.RenderAdaptor.Static Weather.Adaptor.Static Weather.Assets.Static Content.Assets.Static 3rdParty::googletest)
endif ()
