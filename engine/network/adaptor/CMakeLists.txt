set(CURRENT_FOLDER Engine/Network)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)
file(GLOB_RECURSE TEST_FILES test/*)

sky_add_library(TARGET Network.World.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PUBLIC_INC
        include
    LINK_LIBS
        Network
        Framework
)
set_target_properties(Network.World.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET Network.World
    SOURCES
        module/NetworkWorldModule.cpp
    LINK_LIBS
        Network.World.Static
)
sky_add_dependency(TARGET Network.World DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET NetworkWorldTest
        SOURCES
            ${TEST_FILES}
        LIBS
            Network.World.Static
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NetworkWorldTest>
    )
endif ()
