file(GLOB_RECURSE INTERCHANGE_SRC_FILES src/*.cpp include/*.h)

sky_add_library(TARGET SkyUsd.Interchange.Static STATIC
    SOURCES ${INTERCHANGE_SRC_FILES}
    PUBLIC_INC include
    PUBLIC_LINK_LIBS Content.Assets.Static Aurora.Assets.Static Animation.Assets.Static Framework Core
    PRIVATE_LINK_LIBS SkyUsd.Core
)
set_target_properties(SkyUsd.Interchange.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_library(TARGET SkyUsd.Interchange SHARED
    SOURCES module/UsdInterchangeModule.cpp
    PRIVATE_LINK_LIBS SkyUsd.Interchange.Static SkyUsd.Core Framework
)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET SkyUsd.InterchangeTest
        SOURCES ${TEST_FILES}
        LIBS SkyUsd.Interchange.Static SkyUsd.Core Content.Assets.Static Aurora.Assets.Static Animation.Assets.Static 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:SkyUsd.InterchangeTest>
    )
    add_dependencies(SkyUsd.InterchangeTest SkyUsd.Metadata SkyUsd.Interchange Content.Metadata Aurora.Metadata)
endif ()
