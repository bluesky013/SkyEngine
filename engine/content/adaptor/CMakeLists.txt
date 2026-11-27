file(GLOB_RECURSE SRC_FILES src/* include/*)
sky_add_library(TARGET Content.World.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    LINK_LIBS Content.Assets.Static Framework
)
sky_add_module(TARGET Content.World
    SOURCES module/ContentWorldModule.cpp
    LINK_LIBS Content.World.Static
)
sky_add_dependency(TARGET Content.World DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET Content.WorldTest
        SOURCES ${TEST_FILES}
        LIBS Content.World.Static 3rdParty::googletest
    )
    add_dependencies(Content.WorldTest Content.World Content.Metadata)
    if (SKY_MODULE_PACKAGING STREQUAL "static")
        target_link_libraries(Content.WorldTest Content.World Content.Metadata)
    endif ()
endif ()
