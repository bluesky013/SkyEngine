set(CURRENT_FOLDER Engine)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)
file(GLOB_RECURSE TEST_FILES test/*)

sky_add_library(TARGET NetworkWorld STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        NetworkReplication
        Framework
)
set_target_properties(NetworkWorld PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET Network.World
    SOURCES
        module/NetworkWorldModule.cpp
    LINK_LIBS
        NetworkWorld
)
sky_add_dependency(TARGET Network.World DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET NetworkWorldTest
        SOURCES
            ${TEST_FILES}
            ${ENGINE_ROOT}/engine/network/test/LoopbackBackend.cpp
        INCS
            ${ENGINE_ROOT}/engine/network/test
        LIBS
            NetworkWorld
            NetworkReplication
            Network
            Framework
            Core
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NetworkWorldTest>
        )
endif ()
