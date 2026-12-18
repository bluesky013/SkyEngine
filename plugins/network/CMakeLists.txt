set(CURRENT_FOLDER Plugins/Network)

include(${ENGINE_ROOT}/cmake/plugin_config.cmake)

# Desktop/dedicated server transports; mobile platforms use built-in loopback/adaptor until native mobile sockets land.
if (SKY_MOBILE)
    return()
endif ()

add_subdirectory(udp)

if (SKY_BUILD_NETWORK_STREAM)
    add_subdirectory(stream)
endif ()

sky_plugin_apply_target_dependencies(CONFIG "${CMAKE_CURRENT_LIST_DIR}/plugin.json")
