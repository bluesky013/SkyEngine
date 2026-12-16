file(GLOB_RECURSE SRC_FILES src/*.cpp include/*.h)

sky_add_library(TARGET SkyUsd.Editor.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    PUBLIC_LINK_LIBS EditorCore Content.Assets.Static
    PRIVATE_LINK_LIBS SkyUsd.Core SkyUsd.Interchange.Static Framework Core
)
set_target_properties(SkyUsd.Editor.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_library(TARGET SkyUsd.Editor SHARED
    SOURCES module/UsdEditorModule.cpp
    PRIVATE_LINK_LIBS SkyUsd.Editor.Static Framework
)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET SkyUsd.EditorTest
        SOURCES ${TEST_FILES}
        LIBS SkyUsd.Editor.Static SkyUsd.Interchange.Static SkyUsd.Core Content.Editor.Documents Content.Assets.Static 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:SkyUsd.EditorTest>
    )
    add_dependencies(SkyUsd.EditorTest SkyUsd.Editor SkyUsd.Interchange SkyUsd.Metadata Content.Metadata)
endif ()
