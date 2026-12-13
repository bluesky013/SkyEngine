file(GLOB_RECURSE CORE_FILES src/* include/*)
sky_add_library(TARGET Audio STATIC
    SOURCES ${CORE_FILES}
    PUBLIC_INC include
    LINK_LIBS Core
)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET AudioTest
        SOURCES ${TEST_FILES}
        LIBS Audio 3rdParty::googletest
    )
endif ()
