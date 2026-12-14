file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

include(${ENGINE_ROOT}/cmake/plugin_config.cmake)

# Standalone Asio + OpenSSL cluster/control plugin targets desktop and dedicated servers.
if (SKY_MOBILE)
    return()
endif ()

if (NOT EXISTS "${3RD_PATH}/asio" OR NOT EXISTS "${3RD_PATH}/openssl")
    message(STATUS "[SkyEngine] Skipping network-asio: asio or openssl not found in 3RD_PATH (${3RD_PATH})")
    return()
endif ()

sky_find_3rd(TARGET asio DIR asio)
sky_find_3rd(TARGET openssl DIR openssl)

sky_add_library(TARGET AsioNetwork.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Network
        NetworkControl
        3rdParty::asio
        3rdParty::openssl
)
set_target_properties(AsioNetwork.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)
sky_add_module(TARGET AsioNetwork
    SOURCES AsioModule.cpp
    LINK_LIBS AsioNetwork.Static Framework
)

sky_plugin_apply_target_dependencies(CONFIG "${CMAKE_CURRENT_LIST_DIR}/plugin.json")

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET AsioNetworkTest
        SOURCES
            ${TEST_FILES}
        INCS
            src
            ${ENGINE_ROOT}/engine/network/test
        LIBS
            AsioNetwork.Static
            NetworkCluster
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:AsioNetworkTest>
        )
endif ()
