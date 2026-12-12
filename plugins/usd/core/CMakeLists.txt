file(GLOB_RECURSE SRC_FILES src/*.cpp)
file(GLOB_RECURSE INC_FILES include/*.h)

sky_add_library(TARGET SkyUsd.Core SHARED
    SOURCES ${SRC_FILES} ${INC_FILES}
    PUBLIC_INC include
    PRIVATE_INC src
    PUBLIC_LINK_LIBS Core
    PRIVATE_LINK_LIBS 3rdParty::usd
    PRIVATE_DEFS SKY_USD_CORE_BUILD SKY_USD_SDK_ID="${USD_SDK_ID}"
)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*.cpp test/*.h)
    sky_add_test(TARGET SkyUsd.CoreTest
        SOURCES ${TEST_FILES}
        INCS test
        LIBS SkyUsd.Core 3rdParty::googletest
    )
endif ()
