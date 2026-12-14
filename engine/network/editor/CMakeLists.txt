set(CURRENT_FOLDER Engine/Network)

file(GLOB_RECURSE SRC_FILES src/* include/*)

sky_add_library(TARGET Network.Editor.Static STATIC
    SOURCES
        ${SRC_FILES}
    PUBLIC_INC
        include
    PRIVATE_INC
        src
    LINK_LIBS
        Network
        NetworkReplication
        NetworkPrediction
        NetworkWorld
        Framework
        EditorCore
)
set_target_properties(Network.Editor.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET Network.Editor
    SOURCES
        module/NetworkEditorModule.cpp
    LINK_LIBS
        Network.Editor.Static
)
if (SKY_BUILD_SANDBOX)
    sky_add_dependency(TARGET Network.Editor DEPENDENCIES SandboxEditor)
endif ()

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET NetworkEditorTest
        SOURCES
            ${TEST_FILES}
            ${CMAKE_CURRENT_LIST_DIR}/../test/LoopbackBackend.cpp
        INCS
            src
            ${CMAKE_CURRENT_LIST_DIR}/../test
        LIBS
            Network.Editor.Static
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NetworkEditorTest>
        )
endif ()
