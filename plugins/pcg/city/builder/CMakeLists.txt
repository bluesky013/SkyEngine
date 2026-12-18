sky_find_3rd(TARGET meshoptimizer DIR meshoptimizer)

file(GLOB_RECURSE CITY_BUILDER_FILES src/*.cpp src/*.h include/*.h)
sky_add_library(TARGET PCG.City.Builder.Static STATIC
    SOURCES ${CITY_BUILDER_FILES}
    PUBLIC_INC include
    PRIVATE_INC src
    LINK_LIBS PCG.City.Assets.Static PCG.City Framework Content.Assets.Static 3rdParty::meshoptimizer
)
if (MSVC)
    target_compile_options(PCG.City.Builder.Static PRIVATE /fp:strict)
else ()
    target_compile_options(PCG.City.Builder.Static PRIVATE -fno-fast-math -ffp-contract=off)
endif ()
if (SKY_BUILD_TOOL)
    sky_add_exe(TARGET PCG.City.Build SOURCES tool/main.cpp LIBS PCG.City.Builder.Static Framework)
    add_dependencies(PCG.City.Build PCG.City.Metadata Content.Metadata)
    if (SKY_MODULE_PACKAGING STREQUAL "static")
        target_link_libraries(PCG.City.Build PCG.City.Metadata Content.Metadata)
        target_compile_definitions(PCG.City.Build PRIVATE SKY_PCG_STATIC_METADATA)
    endif ()
endif ()
if (SKY_BUILD_TEST)
    file(GLOB_RECURSE CITY_BUILDER_TESTS test/*.cpp)
    sky_add_test(TARGET PCG.City.BuilderTest SOURCES ${CITY_BUILDER_TESTS} INCS src LIBS PCG.City.Builder.Static 3rdParty::googletest)
    add_dependencies(PCG.City.BuilderTest PCG.City.Metadata Content.Metadata)
    if (SKY_MODULE_PACKAGING STREQUAL "static")
        target_link_libraries(PCG.City.BuilderTest PCG.City.Metadata Content.Metadata)
        target_compile_definitions(PCG.City.BuilderTest PRIVATE SKY_PCG_STATIC_METADATA)
    endif ()
endif ()
