set(CURRENT_FOLDER Tools)

set(DS_STATIC_SOURCES
    include/dedicated_server/DedicatedServerHost.h
    include/dedicated_server/control/ControlPlaneService.h
    include/dedicated_server/cluster/ClusterProtocol.h
    include/dedicated_server/cluster/ClusterNode.h
    src/DedicatedServerHost.cpp
    src/control/ControlPlaneService.cpp
    src/cluster/ClusterNode.cpp
)
set(DS_PRIVATE_LIBS "")

if (SKY_BUILD_NETWORK_STREAM)
    if (NOT EXISTS "${3RD_PATH}/asio")
        message(FATAL_ERROR "[SkyEngine] SKY_BUILD_NETWORK_STREAM=ON requires asio in 3RD_PATH (${3RD_PATH})")
    endif ()
    sky_find_3rd(TARGET asio DIR asio)
    list(APPEND DS_STATIC_SOURCES
        include/dedicated_server/control/AsioControlServer.h
        src/control/AsioControlServer.cpp
    )
    list(APPEND DS_PRIVATE_LIBS 3rdParty::asio)
endif ()

sky_add_library(TARGET SkyDedicatedServer.Static STATIC
    SOURCES
        ${DS_STATIC_SOURCES}
    PUBLIC_INC
        include
    PRIVATE_INC
        src
    LINK_LIBS
        Core
        Framework
        Network
        Network.World.Static
    PRIVATE_LINK_LIBS
        ${DS_PRIVATE_LIBS}
)

if (SKY_BUILD_NETWORK_STREAM)
    target_compile_definitions(SkyDedicatedServer.Static PUBLIC SKY_DEDICATED_SERVER_HTTP_CONTROL)
endif ()

set(DS_APP_TRANSPORT_LIBS "")
set(DS_APP_DEFS "")
if (TARGET Network.Transport.Udp.Static)
    list(APPEND DS_APP_TRANSPORT_LIBS Network.Transport.Udp.Static)
    list(APPEND DS_APP_DEFS SKY_DEDICATED_SERVER_UDP)
endif ()
if (SKY_BUILD_NETWORK_STREAM AND TARGET Network.Transport.Stream.Static)
    list(APPEND DS_APP_TRANSPORT_LIBS Network.Transport.Stream.Static)
    list(APPEND DS_APP_DEFS SKY_DEDICATED_SERVER_STREAM)
endif ()

add_executable(SkyDedicatedServer src/main.cpp)
target_link_libraries(SkyDedicatedServer PRIVATE SkyDedicatedServer.Static ${DS_APP_TRANSPORT_LIBS})
target_compile_definitions(SkyDedicatedServer PRIVATE ${DS_APP_DEFS})
set_target_properties(SkyDedicatedServer PROPERTIES FOLDER "${CURRENT_FOLDER}")

if (SKY_BUILD_TEST)
    sky_add_test(TARGET DedicatedServerTest
        SOURCES
            test/main.cpp
            test/ControlPlaneTest.cpp
            test/ClusterNodeTest.cpp
            test/DedicatedServerTest.cpp
        INCS
            ${ENGINE_ROOT}/engine/network/core/test
        LIBS
            SkyDedicatedServer.Static
            ${DS_APP_TRANSPORT_LIBS}
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:DedicatedServerTest>
    )
    target_compile_definitions(DedicatedServerTest PRIVATE ${DS_APP_DEFS})
endif ()
