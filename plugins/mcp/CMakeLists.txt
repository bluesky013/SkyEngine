if (NOT SKY_DEVELOP)
    message(STATUS "[SkyEngine] Skipping mcp plugin: requires SKY_DEVELOP=ON")
    return()
endif ()

file(GLOB_RECURSE IPC_SRC_FILES ipc/*)
file(GLOB_RECURSE IPC_INC_FILES include/mcp_ipc/*)
file(GLOB_RECURSE SERVER_SRC_FILES src/*)
file(GLOB_RECURSE SERVER_INC_FILES include/mcp_server/*)

set(PLATFORM_LIBS "")
if (WIN32)
    file(GLOB_RECURSE PLATFORM_SRC platform/windows/*)
    list(APPEND PLATFORM_LIBS bcrypt)
else ()
    file(GLOB_RECURSE PLATFORM_SRC platform/posix/*)
endif ()

include(${ENGINE_ROOT}/cmake/plugin_config.cmake)

sky_add_library(TARGET McpIpc.Static STATIC
    SOURCES
        ${IPC_SRC_FILES}
        ${IPC_INC_FILES}
        ${PLATFORM_SRC}
    PUBLIC_INC
        include
    LINK_LIBS
        Mcp
        ${PLATFORM_LIBS}
)
set_target_properties(McpIpc.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_library(TARGET McpServer.Static STATIC
    SOURCES
        ${SERVER_SRC_FILES}
        ${SERVER_INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        McpIpc.Static
        Mcp
        Script
        Framework
)
set_target_properties(McpServer.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET McpModule
    SOURCES
        McpModule.cpp
    PRIVATE_INC
        src
    LINK_LIBS
        McpServer.Static
)

sky_plugin_apply_target_dependencies(CONFIG "${CMAKE_CURRENT_LIST_DIR}/plugin.json")

if (SKY_BUILD_TEST)
    sky_add_test(TARGET McpServerTest
        SOURCES
            ${CMAKE_CURRENT_LIST_DIR}/test/McpServerTest.cpp
        WORKING_DIR
            $<TARGET_FILE_DIR:McpServerTest>
        LIBS
            McpServer.Static
            McpIpc.Static
            Mcp
            Script
            Framework
            3rdParty::googletest
    )
endif ()

if (SKY_BUILD_SANDBOX OR SKY_BUILD_TEST)
    add_subdirectory(editor)
endif ()
