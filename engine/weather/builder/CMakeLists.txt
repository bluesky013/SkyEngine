file(GLOB_RECURSE SRC_FILES src/* include/*)
file(GLOB_RECURSE TEST_FILES test/*)

sky_add_library(TARGET Weather.Builder.Static STATIC
    SOURCES
        ${SRC_FILES}
    PUBLIC_INC
        include
    PRIVATE_LINK_LIBS
        Weather.Interface
        Weather.Assets.Static
        Framework
)

if (SKY_DEVELOP)
    sky_add_module(TARGET Weather.Builder
        SOURCES
            module/WeatherBuilderModule.cpp
        PRIVATE_LINK_LIBS
            Weather.Builder.Static
            Framework
    )
    sky_add_dependency(TARGET Weather.Builder DEPENDENCIES SandboxEditor AssetTool)
endif ()

if (SKY_BUILD_TEST)
    sky_add_test(TARGET Weather.BuilderTest
        SOURCES
            ${TEST_FILES}
        LIBS
            Weather.Builder.Static
            Weather.Assets.Static
            3rdParty::googletest
    )
endif ()
