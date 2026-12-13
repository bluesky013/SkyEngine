file(GLOB_RECURSE ASSET_FILES src/* include/*)
sky_add_library(TARGET Audio.Assets.Static STATIC
    SOURCES ${ASSET_FILES}
    PUBLIC_INC include
    LINK_LIBS Audio Framework
)
sky_add_module(TARGET Audio.Metadata
    SOURCES module/AudioMetadataModule.cpp
    LINK_LIBS Audio.Assets.Static
)
sky_add_dependency(TARGET Audio.Metadata DEPENDENCIES Launcher SandboxEditor AssetTool)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET Audio.AssetsTest
        SOURCES ${TEST_FILES}
        LIBS Audio.Assets.Static Content.Assets.Static 3rdParty::googletest
    )
endif ()
