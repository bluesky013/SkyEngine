set(CURRENT_FOLDER Plugins)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)
file(GLOB_RECURSE TEST_FILES test/*)

# Aurora GPU-instanced render adaptor for Vegetation.
sky_add_library(TARGET Vegetation.Adaptor STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Vegetation.Static
        Vegetation
        Framework
        Aurora.Core.Static
)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET VegetationAdaptorTest
        SOURCES
            ${TEST_FILES}
        LIBS
            Vegetation.Adaptor
            Vegetation.Static
            Vegetation
            Aurora.Core.Static
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:VegetationAdaptorTest>
    )
endif ()
