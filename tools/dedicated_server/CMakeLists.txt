set(CURRENT_FOLDER Tools)

set(DEDICATED_SERVER_EXTRA_LIBS "")
if (SKY_BUILD_NETWORK_GNS AND TARGET GnsNetwork.Static)
    list(APPEND DEDICATED_SERVER_EXTRA_LIBS GnsNetwork.Static)
endif ()

sky_add_library(TARGET SkyDedicatedServer.Static STATIC
    SOURCES
        include/dedicated_server/DedicatedServerHost.h
        src/DedicatedServerHost.cpp
    PUBLIC_INC
        include
    PRIVATE_INC
        src
    LINK_LIBS
        Core
        Framework
        Network
        NetworkReplication
        NetworkWorld
        NetworkControl
        NetworkCluster
        EnetNetwork.Static
        AsioNetwork.Static
        ${DEDICATED_SERVER_EXTRA_LIBS}
)

if (SKY_BUILD_NETWORK_GNS AND TARGET GnsNetwork.Static)
    target_compile_definitions(SkyDedicatedServer.Static PUBLIC SKY_DEDICATED_SERVER_GNS)
endif ()

add_executable(SkyDedicatedServer src/main.cpp)
target_link_libraries(SkyDedicatedServer PRIVATE SkyDedicatedServer.Static)
set_target_properties(SkyDedicatedServer PROPERTIES FOLDER "${CURRENT_FOLDER}")

if (SKY_BUILD_TEST)
    sky_add_test(TARGET DedicatedServerTest
        SOURCES
            test/main.cpp
            test/DedicatedServerTest.cpp
        LIBS
            SkyDedicatedServer.Static
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:DedicatedServerTest>
        )
endif ()
