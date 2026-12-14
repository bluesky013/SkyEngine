file(GLOB TEST_SOURCES *.cpp)
set(JOLT_TEST_LIBS JoltPhysics.Adaptor.Static JoltPhysics.Render.Static JoltPhysics.Builder.Static Content.Assets.Static 3rdParty::jolt 3rdParty::googletest)
if (TARGET AuroraCook.Static)
    list(APPEND JOLT_TEST_LIBS AuroraCook.Static)
else ()
    list(REMOVE_ITEM TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/JoltMeshConversionTest.cpp")
endif ()
sky_add_test(TARGET JoltPhysicsTest
    SOURCES ${TEST_SOURCES}
    INCS ../shared ../adaptor/src/assets ../adaptor/src/backend ../render
    LIBS ${JOLT_TEST_LIBS}
    WORKING_DIR $<TARGET_FILE_DIR:JoltPhysicsTest>
)
add_dependencies(JoltPhysicsTest JoltPhysicsModule JoltPhysicsRenderModule JoltPhysics.Builder)
if (NOT SKY_MODULE_PACKAGING STREQUAL "static")
    add_test(NAME JoltPhysicsModuleLifecycle COMMAND JoltPhysicsTest --module-lifecycle
        WORKING_DIRECTORY $<TARGET_FILE_DIR:JoltPhysicsTest>)
endif ()
