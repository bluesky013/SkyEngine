set(CURRENT_FOLDER Plugins)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

sky_find_3rd(TARGET miniaudio DIR miniaudio)

sky_add_library(TARGET AudioBuilder.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Audio.Assets.Static
        Framework
    PRIVATE_LINK_LIBS
        3rdParty::miniaudio
)

file(GLOB_RECURSE MODULE_SRC module/*)

sky_add_module(TARGET SkyAudio.Builder
    SOURCES
        ${MODULE_SRC}
    LINK_LIBS
        AudioBuilder.Static
)
add_dependencies(SkyAudio.Builder Audio.Metadata)
sky_add_dependency(TARGET SkyAudio.Builder DEPENDENCIES SandboxEditor AssetTool)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET AudioBuilderTest
        SOURCES ${TEST_FILES}
        LIBS AudioBuilder.Static 3rdParty::googletest
    )
    add_dependencies(AudioBuilderTest Audio.Metadata SkyAudio.Builder)
    sky_audio_test_modules(AudioBuilderTest Audio.Metadata SkyAudio.Builder)
endif ()
