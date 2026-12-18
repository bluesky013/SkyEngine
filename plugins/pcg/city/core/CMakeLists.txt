file(GLOB_RECURSE CITY_CORE_FILES src/*.cpp src/*.h include/*.h)
sky_add_library(TARGET PCG.City STATIC
    SOURCES ${CITY_CORE_FILES}
    PUBLIC_INC include
    PRIVATE_INC src
    LINK_LIBS Core
)
if (MSVC)
    target_compile_options(PCG.City PRIVATE /fp:strict)
else ()
    target_compile_options(PCG.City PRIVATE -fno-fast-math -ffp-contract=off)
endif ()
if (SKY_BUILD_TEST)
    file(GLOB_RECURSE CITY_CORE_TESTS test/*.cpp)
    sky_add_test(TARGET PCG.CityTest SOURCES ${CITY_CORE_TESTS} INCS src LIBS PCG.City 3rdParty::googletest)
endif ()
