set(CURRENT_FOLDER Plugins/Network/Udp)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

sky_find_3rd(TARGET enet DIR enet)

sky_add_library(TARGET Network.Transport.Udp.Static STATIC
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
        3rdParty::enet
)
set_target_properties(Network.Transport.Udp.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET Network.Transport.Udp
    SOURCES
        UdpTransportModule.cpp
    LINK_LIBS
        Network.Transport.Udp.Static
        Framework
)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET NetworkUdpTransportTest
        SOURCES
            ${TEST_FILES}
        INCS
            ${ENGINE_ROOT}/engine/network/core/test
        LIBS
            Network.Transport.Udp.Static
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NetworkUdpTransportTest>
    )
endif ()
