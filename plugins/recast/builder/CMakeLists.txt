set(CURRENT_FOLDER Plugins)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

sky_add_library(TARGET NavigationBuilder.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        RecastNavigation.Shared.Static
        Navigation
        Content.Assets.Static
        Framework
)

if (SKY_DEVELOP)
    file(GLOB_RECURSE MODULE_SRC module/*)

    sky_add_module(TARGET SkyNavigation.Builder
        SOURCES
            ${MODULE_SRC}
        LINK_LIBS
            NavigationBuilder.Static
    )
    sky_add_dependency(TARGET SkyNavigation.Builder DEPENDENCIES SandboxEditor AssetTool)

    add_dependencies(SkyNavigation.Builder RecastNavigation)
endif ()

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE BUILDER_TEST_SOURCES test/*.cpp)
    sky_add_test(TARGET NavigationBuilderTest
        SOURCES
            ${BUILDER_TEST_SOURCES}
        LIBS
            NavigationBuilder.Static
            RecastNavigation.Static
            RecastNavigation.Runtime.Static
            Content.Assets.Static
            Physics
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NavigationBuilderTest>
    )
endif ()
