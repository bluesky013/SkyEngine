set(CURRENT_FOLDER Engine/Content)

file(GLOB_RECURSE ASSET_FILES src/* include/*)
sky_add_library(TARGET Content.Assets.Static STATIC
    SOURCES ${ASSET_FILES}
    PUBLIC_INC include
    LINK_LIBS Framework Core
)
sky_add_module(TARGET Content.Metadata
    SOURCES module/ContentMetadata.cpp
    LINK_LIBS Content.Assets.Static
)
sky_add_dependency(TARGET Content.Metadata DEPENDENCIES Launcher SandboxEditor AssetTool)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*.cpp)
    sky_add_test(TARGET Content.AssetsTest
        SOURCES ${TEST_FILES}
        INCS ${PROJECT_SOURCE_DIR}/engine/framework/test
        LIBS Content.Assets.Static 3rdParty::googletest
    )
endif ()
