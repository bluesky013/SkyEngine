file(GLOB_RECURSE SRC_FILES src/*.cpp include/*.h public/*.h)
sky_add_library(TARGET Animation.Editor.Static STATIC
    SOURCES ${SRC_FILES}
    PRIVATE_INC include
    PUBLIC_INC public
    LINK_LIBS Animation.Assets.Static EditorCore EditorUi EditorWidgets Aurora.Renderer.Interface
)
set_target_properties(Animation.Editor.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(ANIM_EDITOR_MODULE_LIBS Animation.Editor.Static)
set(ANIM_EDITOR_MODULE_DEFS)

if (SKY_DEVELOP AND TARGET Mcp)
    file(GLOB_RECURSE MCP_SRC_FILES mcp/src/*.cpp mcp/include/*.h)
    sky_add_library(TARGET Animation.Editor.Mcp.Static STATIC
        SOURCES ${MCP_SRC_FILES}
        PUBLIC_INC mcp/include
        LINK_LIBS Animation Animation.Authoring.Static Animation.Assets.Static Mcp EditorCore Framework Core
    )
    set_target_properties(Animation.Editor.Mcp.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    list(APPEND ANIM_EDITOR_MODULE_LIBS Animation.Editor.Mcp.Static)
    list(APPEND ANIM_EDITOR_MODULE_DEFS SKY_ANIMATION_EDITOR_HAS_MCP=1)
endif ()

sky_add_module(TARGET Animation.Editor
    SOURCES module/AnimationEditorModule.cpp
    PRIVATE_INC include
    LINK_LIBS ${ANIM_EDITOR_MODULE_LIBS}
)
if (ANIM_EDITOR_MODULE_DEFS)
    target_compile_definitions(Animation.Editor PRIVATE ${ANIM_EDITOR_MODULE_DEFS})
endif ()
sky_add_dependency(TARGET Animation.Editor DEPENDENCIES SandboxEditor)

if (SKY_BUILD_TEST)
    if (TARGET Animation.ModuleTest)
        target_link_libraries(Animation.ModuleTest EditorUi EditorWidgets)
        target_compile_definitions(Animation.ModuleTest PRIVATE ANIMATION_TEST_EDITOR=1)
        add_dependencies(Animation.ModuleTest Animation.Editor Aurora.Render.Editor)
    endif ()
    sky_add_test(TARGET Animation.EditorTest
        SOURCES test/GraphDocumentTest.cpp test/GraphEditorTest.cpp test/main.cpp
        INCS include
        LIBS Animation.Editor.Static 3rdParty::googletest
    )
    if (TARGET Animation.Editor.Mcp.Static)
        sky_add_test(TARGET Animation.EditorMcpTest
            SOURCES mcp/test/AnimationMcpTest.cpp
            LIBS Animation.Editor.Mcp.Static Animation.World.Static Animation.Builder.Static 3rdParty::googletest
        )
    endif ()
endif ()
