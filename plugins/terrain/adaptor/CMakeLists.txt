set(CURRENT_FOLDER Plugins)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)
file(GLOB_RECURSE TEST_FILES test/*)

# Aurora render adaptor for Terrain: converts resident TerrainField tiles into
# skirted LOD meshes and synchronizes Aurora RenderCommands incrementally.
sky_add_library(TARGET Terrain.Adaptor STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Terrain
        Framework
        Aurora.Core.Static
)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET TerrainAdaptorTest
        SOURCES
            ${TEST_FILES}
        LIBS
            Terrain.Adaptor
            Terrain.Static
            Terrain
            Aurora.Core.Static
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:TerrainAdaptorTest>
    )
endif ()
