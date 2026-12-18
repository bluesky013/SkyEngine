file(GLOB_RECURSE ASSET_FILES src/* include/*)
sky_add_library(TARGET Animation.Assets.Static STATIC
    SOURCES ${ASSET_FILES}
    PUBLIC_INC include
    LINK_LIBS Animation Framework
)
set_target_properties(Animation.Assets.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)
sky_add_module(TARGET Animation.GraphAssets
    SOURCES module/GraphAssetsModule.cpp
    LINK_LIBS Animation.Assets.Static
)
sky_add_dependency(TARGET Animation.GraphAssets DEPENDENCIES Launcher SandboxEditor AssetTool)
if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET Animation.AssetsTest
        SOURCES ${TEST_FILES}
        LIBS Animation.Assets.Static 3rdParty::googletest
    )
endif ()
