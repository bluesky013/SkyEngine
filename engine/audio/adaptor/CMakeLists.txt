file(GLOB_RECURSE WORLD_FILES src/* include/*)
sky_add_library(TARGET Audio.World.Static STATIC
    SOURCES ${WORLD_FILES}
    PUBLIC_INC include
    LINK_LIBS Audio.Assets.Static Framework
)
sky_add_module(TARGET Audio.World
    SOURCES module/AudioWorldModule.cpp
    LINK_LIBS Audio.World.Static
)
sky_add_dependency(TARGET Audio.World DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET Audio.WorldTest
        SOURCES ${TEST_FILES}
        LIBS Audio.World.Static 3rdParty::googletest
    )
    add_dependencies(Audio.WorldTest Audio.Metadata Audio.World)
endif ()
