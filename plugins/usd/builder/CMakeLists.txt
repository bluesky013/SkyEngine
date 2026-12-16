file(GLOB_RECURSE SRC_FILES src/*.cpp include/*.h)

sky_add_library(TARGET SkyUsd.Builder.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    PUBLIC_LINK_LIBS Framework Content.Assets.Static SkyUsd.Core
)

sky_add_library(TARGET SkyUsd.Builder SHARED
    SOURCES module/UsdBuilderModule.cpp
    PRIVATE_LINK_LIBS SkyUsd.Builder.Static Framework
)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET SkyUsd.BuilderTest
        SOURCES ${TEST_FILES}
        INCS test
        LIBS SkyUsd.Builder.Static SkyUsd.Core Aurora.Assets.Static 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:SkyUsd.BuilderTest>
    )
    add_dependencies(SkyUsd.BuilderTest SkyUsd.Metadata SkyUsd.Builder Content.Metadata Aurora.Metadata)
    if (TARGET Particle.Assets)
        target_compile_definitions(SkyUsd.BuilderTest PRIVATE SKY_USD_TEST_PARTICLE=1)
        add_dependencies(SkyUsd.BuilderTest Particle.Assets)
        if (TARGET Particle.World)
            add_dependencies(SkyUsd.BuilderTest Particle.World)
        endif ()
    endif ()
    if (TARGET Weather.Metadata AND TARGET Weather.World AND TARGET Weather.Render)
        target_compile_definitions(SkyUsd.BuilderTest PRIVATE SKY_USD_TEST_WEATHER=1)
        add_dependencies(SkyUsd.BuilderTest Weather.Metadata Weather.World Weather.Render)
        if (TARGET Weather.Particle AND TARGET Particle.World)
            target_compile_definitions(SkyUsd.BuilderTest PRIVATE SKY_USD_TEST_WEATHER_PARTICLE=1)
            add_dependencies(SkyUsd.BuilderTest Weather.Particle)
        endif ()
    endif ()
    if (TARGET RecastNavigation)
        target_compile_definitions(SkyUsd.BuilderTest PRIVATE SKY_USD_TEST_NAVIGATION=1)
        add_dependencies(SkyUsd.BuilderTest RecastNavigation)
    endif ()
endif ()
