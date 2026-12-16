file(GLOB_RECURSE SRC_FILES src/* include/*)
sky_add_library(TARGET Weather.Particle.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    LINK_LIBS Weather.Interface Particle Framework)
sky_add_module(TARGET Weather.Particle
    SOURCES module/WeatherParticleModule.cpp
    LINK_LIBS Weather.Particle.Static)
sky_add_dependency(TARGET Weather.Particle DEPENDENCIES Launcher SandboxEditor AssetTool)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET Weather.ParticleContractTest
        SOURCES contract_test/WeatherParticleContractTest.cpp
        LIBS Weather.Particle.Static 3rdParty::googletest)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET Weather.ParticleTest
        SOURCES ${TEST_FILES}
        LIBS Weather.Particle.Static Weather.Assets.Static Weather.Adaptor.Static Particle.Adaptor.Static Content.Assets.Static 3rdParty::googletest)
endif ()
