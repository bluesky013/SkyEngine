set(CURRENT_FOLDER Engine/Content)

sky_add_library(TARGET Content.Editor.Documents STATIC
    SOURCES document/LayeredSceneDocument.cpp document/WorldDocument.cpp document/WorldEditorState.cpp
    PUBLIC_INC include
    LINK_LIBS Content.Assets.Static EditorCore
)
set_target_properties(Content.Editor.Documents PROPERTIES POSITION_INDEPENDENT_CODE ON)

if (SKY_BUILD_SANDBOX)
    file(GLOB_RECURSE SRC_FILES src/* include/*)
    sky_add_library(TARGET Content.Editor.Static STATIC
        SOURCES ${SRC_FILES}
        PUBLIC_INC include
        PUBLIC_LINK_LIBS Content.Editor.Documents Content.Assets.Static EditorCore EditorUi EditorWidgets
    )
    set_target_properties(Content.Editor.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    sky_add_module(TARGET Content.Editor
        SOURCES module/ContentEditorModule.cpp
        LINK_LIBS Content.Editor.Static
    )
    sky_add_dependency(TARGET Content.Editor DEPENDENCIES SandboxEditor)
    if (SKY_BUILD_TEST)
        file(GLOB_RECURSE TEST_FILES test/*)
        sky_add_test(TARGET Content.EditorTest
            SOURCES ${TEST_FILES}
            INCS ${CMAKE_SOURCE_DIR}/engine/sandbox/test
            LIBS Content.Editor.Static 3rdParty::googletest
        )
    endif ()
endif ()
