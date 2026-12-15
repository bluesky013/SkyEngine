set(CURRENT_FOLDER Tools/Mcp)

sky_add_library(TARGET SkyMcpBridge.Static STATIC
    SOURCES
        SkyMcpBridge.cpp
        SkyMcpBridge.h
    PUBLIC_INC
        .
    LINK_LIBS
        McpIpc.Static
        Mcp
)

sky_add_exe(TARGET SkyMcpBridge
    SOURCES
        main.cpp
    LIBS
        SkyMcpBridge.Static
)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET SkyMcpBridgeTest
        SOURCES
            test/SkyMcpBridgeTest.cpp
        WORKING_DIR
            $<TARGET_FILE_DIR:SkyMcpBridgeTest>
        LIBS
            SkyMcpBridge.Static
            McpServer.Static
            McpIpc.Static
            Mcp
            Framework
            3rdParty::googletest
    )
endif ()
