add_library(Aurora.Render.Editor.Interface INTERFACE)
target_compile_features(Aurora.Render.Editor.Interface INTERFACE cxx_std_20)
target_include_directories(Aurora.Render.Editor.Interface INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(Aurora.Render.Editor.Interface INTERFACE EditorCore Physics.SoftBody.Interface)
install(TARGETS Aurora.Render.Editor.Interface EXPORT SkyEngineExport)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

set(AURORA_EDITOR_EXTRA_LIBS)
set(AURORA_EDITOR_EXTRA_DEFS)
if (SKY_DEVELOP AND TARGET AuroraProcedural.Static)
    file(GLOB_RECURSE MCP_SRC_FILES mcp/src/*)
    file(GLOB_RECURSE MCP_INC_FILES mcp/include/*)

    sky_add_library(TARGET Aurora.Editor.Mcp.Static STATIC
        SOURCES
            ${MCP_SRC_FILES}
            ${MCP_INC_FILES}
        PUBLIC_INC
            mcp/include
        LINK_LIBS
            Aurora.Assets.Static
            AuroraProcedural.Static
            Mcp
            EditorCore
            Framework
            Core
    )
    set_target_properties(Aurora.Editor.Mcp.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    list(APPEND AURORA_EDITOR_EXTRA_LIBS Aurora.Editor.Mcp.Static)
    list(APPEND AURORA_EDITOR_EXTRA_DEFS SKY_AURORA_EDITOR_HAS_MCP=1)
endif ()

# Aurora editor extension module (loaded by the editor through module config).
# Replaces the former SkyRender.Editor. Links the bridge for AuroraModule.
sky_add_library(TARGET Aurora.Render.Editor SHARED
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_DEFS
        AURORA_EDITOR_IMPLEMENTATION
        ${AURORA_EDITOR_EXTRA_DEFS}
    LINK_LIBS
        Aurora.Render.Editor.Interface
        Aurora.Adaptor.Static
        EditorUi
        EditorWidgets
        UI
        Framework
        Core
        ${AURORA_EDITOR_EXTRA_LIBS}
)

sky_add_dependency(TARGET Aurora.Render.Editor DEPENDENCIES Launcher Editor SandboxEditor)

if (SKY_BUILD_TEST AND TARGET Aurora.Editor.Mcp.Static)
    sky_add_test(TARGET Aurora.EditorMcpTest
        SOURCES
            ${CMAKE_CURRENT_SOURCE_DIR}/mcp/test/AuroraMcpTest.cpp
        LIBS
            Aurora.Editor.Mcp.Static
            AuroraCook.Static
            Content.Assets.Static
            Aurora.RHI.Static
            Core
            3rdParty::googletest
    )
endif ()
