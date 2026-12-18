file(GLOB_RECURSE CITY_ASSET_FILES src/*.cpp src/*.h include/*.h)
sky_add_library(TARGET PCG.City.Assets.Static STATIC
    SOURCES ${CITY_ASSET_FILES}
    PUBLIC_INC include
    LINK_LIBS PCG.City Framework
)
sky_add_module(TARGET PCG.City.Metadata SOURCES module/CityMetadata.cpp LINK_LIBS PCG.City.Assets.Static)
if (SKY_BUILD_TEST)
    file(GLOB_RECURSE CITY_ASSET_TESTS test/*.cpp)
    sky_add_test(TARGET PCG.City.AssetsTest SOURCES ${CITY_ASSET_TESTS} LIBS PCG.City.Assets.Static 3rdParty::googletest)
endif ()
