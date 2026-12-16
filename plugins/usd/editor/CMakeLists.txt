file(GLOB_RECURSE SRC_FILES src/*.cpp include/*.h)

sky_add_library(TARGET SkyUsd.Editor.Static STATIC
    SOURCES ${SRC_FILES}
    PUBLIC_INC include
    PUBLIC_LINK_LIBS EditorCore
    PRIVATE_LINK_LIBS SkyUsd.Core SkyUsd.Builder.Static Framework Core
)

sky_add_library(TARGET SkyUsd.Editor SHARED
    SOURCES module/UsdEditorModule.cpp
    PRIVATE_LINK_LIBS SkyUsd.Editor.Static Framework
)

if (SKY_BUILD_TEST)
    file(GLOB TEST_FILES test/*.cpp)
    sky_add_test(TARGET SkyUsd.EditorTest
        SOURCES ${TEST_FILES}
        LIBS SkyUsd.Editor.Static SkyUsd.Builder.Static SkyUsd.Core Aurora.Assets.Static 3rdParty::googletest
        WORKING_DIR $<TARGET_FILE_DIR:SkyUsd.EditorTest>
    )
    add_dependencies(SkyUsd.EditorTest SkyUsd.Editor SkyUsd.Builder SkyUsd.Metadata Content.Metadata Aurora.Metadata Aurora.Render)
    if (TARGET Particle.Assets AND TARGET Particle.World)
        target_compile_definitions(SkyUsd.EditorTest PRIVATE SKY_USD_TEST_PARTICLE=1)
        add_dependencies(SkyUsd.EditorTest Particle.Assets Particle.World)
    endif ()
    if (TARGET Weather.Metadata AND TARGET Weather.World AND TARGET Weather.Render)
        target_compile_definitions(SkyUsd.EditorTest PRIVATE SKY_USD_TEST_WEATHER=1)
        add_dependencies(SkyUsd.EditorTest Weather.Metadata Weather.World Weather.Render)
        if (TARGET Weather.Particle AND TARGET Particle.World)
            target_compile_definitions(SkyUsd.EditorTest PRIVATE SKY_USD_TEST_WEATHER_PARTICLE=1)
            add_dependencies(SkyUsd.EditorTest Weather.Particle)
        endif ()
    endif ()
    if (TARGET RecastNavigation)
        target_compile_definitions(SkyUsd.EditorTest PRIVATE SKY_USD_TEST_NAVIGATION=1)
        add_dependencies(SkyUsd.EditorTest RecastNavigation)
    endif ()
endif ()
