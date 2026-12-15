if (NOT SKY_DEVELOP)
    message(STATUS "[SkyEngine] Skipping mcp plugin: requires SKY_DEVELOP=ON")
    return()
endif ()

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

set(PLATFORM_LIBS "")
if (WIN32)
    file(GLOB_RECURSE PLATFORM_SRC platform/windows/*)
    list(APPEND PLATFORM_LIBS bcrypt)
else ()
    file(GLOB_RECURSE PLATFORM_SRC platform/posix/*)
endif ()

include(${ENGINE_ROOT}/cmake/plugin_config.cmake)

sky_add_library(TARGET McpServer.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
        ${PLATFORM_SRC}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Mcp
        Script
        Framework
        ${PLATFORM_LIBS}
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
            Mcp
            Script
            Framework
            3rdParty::googletest
    )

    find_package(Python3 COMPONENTS Interpreter)
    if (Python3_Interpreter_FOUND AND EXISTS "${ENGINE_ROOT}/tools/sky_mcp/test_sky_mcp_bridge.py")
        add_test(NAME SkyMcpBridgeTest
            COMMAND ${Python3_EXECUTABLE} "${ENGINE_ROOT}/tools/sky_mcp/test_sky_mcp_bridge.py" -v)
        set_tests_properties(SkyMcpBridgeTest PROPERTIES TIMEOUT 60)
    endif ()
endif ()

if (SKY_BUILD_SANDBOX OR SKY_BUILD_TEST)
    add_subdirectory(editor)
endif ()
