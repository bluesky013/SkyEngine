file(GLOB_RECURSE SRC_FILES src/* include/*)
file(GLOB_RECURSE TEST_FILES test/*)

sky_add_library(TARGET Weather.Editor.Static STATIC
    SOURCES
        ${SRC_FILES}
    PUBLIC_INC
        include
    LINK_LIBS
        Weather.Interface
        Weather.Assets.Static
        Framework
        EditorCore
        EditorUi
        EditorWidgets
)
set_target_properties(Weather.Editor.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET Weather.Editor
    SOURCES
        module/WeatherEditorModule.cpp
    LINK_LIBS
        Weather.Editor.Static
)
sky_add_dependency(TARGET Weather.Editor DEPENDENCIES SandboxEditor)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET Weather.EditorTest
        SOURCES
            ${TEST_FILES}
        LIBS
            Weather.Editor.Static
            Weather.Adaptor.Static
            Weather.Builder.Static
            Content.Assets.Static
            3rdParty::googletest
    )
endif ()
