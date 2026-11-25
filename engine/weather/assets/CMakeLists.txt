file(GLOB_RECURSE SRC_FILES src/* include/*)
sky_add_library(TARGET Weather.Assets.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    LINK_LIBS Weather.Interface Framework)
sky_add_module(TARGET Weather.Metadata
    SOURCES module/WeatherMetadataModule.cpp
    LINK_LIBS Weather.Assets.Static)
sky_add_dependency(TARGET Weather.Metadata DEPENDENCIES Launcher SandboxEditor AssetTool)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET Weather.AssetsTest
        SOURCES ${TEST_FILES}
        LIBS Weather.Assets.Static 3rdParty::googletest)
endif ()
