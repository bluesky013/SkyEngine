file(GLOB_RECURSE EDITOR_SRC_FILES src/*)
file(GLOB_RECURSE EDITOR_INC_FILES include/*)

include(${ENGINE_ROOT}/cmake/plugin_config.cmake)

sky_add_library(TARGET McpEditor.Static STATIC
    SOURCES
        ${EDITOR_SRC_FILES}
        ${EDITOR_INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Mcp
        Script
        EditorCore
        Framework
)
set_target_properties(McpEditor.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET McpEditorModule
    SOURCES
        McpEditorModule.cpp
    PRIVATE_INC
        src
    LINK_LIBS
        McpEditor.Static
)

sky_plugin_apply_target_dependencies(CONFIG "${CMAKE_CURRENT_LIST_DIR}/plugin.json")

if (SKY_BUILD_TEST)
    sky_add_test(TARGET McpEditorTest
        SOURCES
            ${CMAKE_CURRENT_LIST_DIR}/test/McpEditorTest.cpp
        WORKING_DIR
            $<TARGET_FILE_DIR:McpEditorTest>
        LIBS
            McpEditor.Static
            McpServer.Static
            Mcp
            Content.Editor.Documents
            Script.World.Static
            Script
            EditorCore
            Framework
            3rdParty::googletest
    )
endif ()
