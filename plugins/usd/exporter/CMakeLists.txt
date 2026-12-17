file(GLOB_RECURSE EXPORTER_SRC_FILES src/*.cpp include/*.h)

sky_add_library(TARGET SkyUsd.Exporter.Static STATIC
    SOURCES ${EXPORTER_SRC_FILES}
    PUBLIC_INC include
    PUBLIC_LINK_LIBS Content.Assets.Static Aurora.Assets.Static Animation.Assets.Static Framework Core
    PRIVATE_LINK_LIBS SkyUsd.Core
)
set_target_properties(SkyUsd.Exporter.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_library(TARGET SkyUsd.Exporter SHARED
    SOURCES module/UsdExporterModule.cpp
    PRIVATE_LINK_LIBS SkyUsd.Exporter.Static SkyUsd.Core Framework
)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET SkyUsd.ExporterTest
        SOURCES ${TEST_FILES}
        LIBS SkyUsd.Exporter.Static SkyUsd.Core Content.Assets.Static Aurora.Assets.Static Animation.Assets.Static 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:SkyUsd.ExporterTest>
    )
    add_dependencies(SkyUsd.ExporterTest SkyUsd.Metadata SkyUsd.Exporter Content.Metadata Aurora.Metadata)
endif ()
