set(CURRENT_FOLDER Engine)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)
file(GLOB_RECURSE TEST_FILES test/*)

sky_add_library(TARGET NetworkPrediction STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        NetworkReplication
)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET NetworkPredictionTest
        SOURCES
            ${TEST_FILES}
            ${CMAKE_CURRENT_LIST_DIR}/../test/LoopbackBackend.cpp
        INCS
            src
            ${CMAKE_CURRENT_LIST_DIR}/../test
        LIBS
            NetworkPrediction
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NetworkPredictionTest>
        )
endif ()
