file(GLOB_RECURSE SRC_FILES src/*)

include(${ENGINE_ROOT}/cmake/plugin_config.cmake)

# miniaudio has no mobile build here yet (Apple CoreAudio path needs ObjC
# compilation); skip the audio plugin on iOS/Android for now.
if (SKY_MOBILE)
    return()
endif ()

sky_find_3rd(TARGET miniaudio DIR miniaudio)

sky_add_library(TARGET AudioBackend.Static STATIC
    SOURCES
        ${SRC_FILES}
    PRIVATE_INC
        src
    LINK_LIBS
        Audio
    PRIVATE_LINK_LIBS
        3rdParty::miniaudio
)

sky_add_module(TARGET AudioModule
    SOURCES
        AudioModule.cpp
    PRIVATE_INC
        src
    LINK_LIBS
        AudioBackend.Static
        Framework
    PRIVATE_LINK_LIBS
        3rdParty::miniaudio
)

if (SKY_DEVELOP)
    add_subdirectory(builder)
endif ()

sky_plugin_apply_target_dependencies(CONFIG "${CMAKE_CURRENT_LIST_DIR}/plugin.json")

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET AudioBackendTest
        SOURCES
            ${TEST_FILES}
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/src
        LIBS
            AudioBackend.Static
            Audio.World.Static
            Framework
            3rdParty::miniaudio
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:AudioModule>
        )
    add_dependencies(AudioBackendTest AudioModule Audio.Metadata Audio.World)
    set(_audio_test_modules AudioModule Audio.Metadata Audio.World)
    if (TARGET SkyAudio.Builder)
        list(APPEND _audio_test_modules SkyAudio.Builder)
    endif ()
    sky_audio_test_modules(AudioBackendTest ${_audio_test_modules})
endif ()
