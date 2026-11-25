file(GLOB_RECURSE CONTRACT_HEADERS include/*)
sky_add_library(TARGET Weather.Interface STATIC
    SOURCES src/WeatherTypes.cpp src/EnvironmentSettings.cpp src/EnvironmentFrame.cpp src/Precipitation.cpp src/Celestial.cpp src/PhysicalEnvironment.cpp ${CONTRACT_HEADERS}
    LINK_LIBS Core)
target_compile_features(Weather.Interface PUBLIC cxx_std_20)
target_include_directories(Weather.Interface PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

sky_add_library(TARGET Weather STATIC
    SOURCES src/WeatherSession.cpp host/include/weather/WeatherSession.h
    LINK_LIBS Weather.Interface)
target_include_directories(Weather PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/host/include>
    $<INSTALL_INTERFACE:include/weather-host>)

install(TARGETS Weather.Interface Weather EXPORT SkyEngineExport ARCHIVE DESTINATION lib INCLUDES DESTINATION include)
install(DIRECTORY include/ DESTINATION include FILES_MATCHING PATTERN "*.h")
install(DIRECTORY host/include/ DESTINATION include/weather-host FILES_MATCHING PATTERN "*.h")

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET WeatherTest
        SOURCES ${TEST_FILES}
        LIBS Weather 3rdParty::googletest)
    sky_add_test(TARGET Weather.InterfaceTest
        SOURCES contract_test/WeatherInterfaceTest.cpp contract_test/WeatherValueTest.cpp contract_test/EnvironmentFrameTest.cpp contract_test/PrecipitationTest.cpp
        LIBS Weather.Interface 3rdParty::googletest)
endif ()
