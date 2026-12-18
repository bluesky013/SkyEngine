set(CURRENT_FOLDER Plugins/Network/Stream)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

if (NOT EXISTS "${3RD_PATH}/asio" OR NOT EXISTS "${3RD_PATH}/openssl")
    message(FATAL_ERROR
        "[SkyEngine] SKY_BUILD_NETWORK_STREAM=ON requires asio and openssl in 3RD_PATH (${3RD_PATH}). "
        "Provision third-party dependencies or set -DSKY_BUILD_NETWORK_STREAM=OFF.")
endif ()

sky_find_3rd(TARGET asio DIR asio)
sky_find_3rd(TARGET openssl DIR openssl)

sky_add_library(TARGET Network.Transport.Stream.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Network
    PRIVATE_LINK_LIBS
        3rdParty::asio
        3rdParty::openssl
)
set_target_properties(Network.Transport.Stream.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET Network.Transport.Stream
    SOURCES
        StreamTransportModule.cpp
    LINK_LIBS
        Network.Transport.Stream.Static
        Framework
)
# Registered directly here rather than plugins/network/plugin.json because stream targets are optional.
sky_add_dependency(TARGET Network.Transport.Stream DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET NetworkStreamTransportTest
        SOURCES
            ${TEST_FILES}
        INCS
            src
            ${ENGINE_ROOT}/engine/network/core/test
        LIBS
            Network.Transport.Stream.Static
            3rdParty::asio
            3rdParty::openssl
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NetworkStreamTransportTest>
    )
endif ()
