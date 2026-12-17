set(_SKY_PLUGINS_SWITCHES_CONFIG "${ENGINE_ROOT}/plugins/plugins.json")

if (NOT EXISTS "${_SKY_PLUGINS_SWITCHES_CONFIG}")
    message(FATAL_ERROR "plugins/plugins.json not found: ${_SKY_PLUGINS_SWITCHES_CONFIG}")
endif()

file(READ "${_SKY_PLUGINS_SWITCHES_CONFIG}" _SKY_PLUGINS_SWITCHES_JSON)
string(MD5 _SKY_PLUGINS_SWITCHES_HASH "${_SKY_PLUGINS_SWITCHES_JSON}")

set(_SKY_PLUGINS_SWITCHES_HASH_PREV "" CACHE INTERNAL
    "MD5 of plugins/plugins.json on last configure")

if (NOT "${_SKY_PLUGINS_SWITCHES_HASH}" STREQUAL "${_SKY_PLUGINS_SWITCHES_HASH_PREV}")
    message(STATUS "[SkyEngine] plugins/plugins.json changed - refreshing plugin switches")
    # The first configure may already contain explicit -D/preset overrides.
    # Only refresh an existing cache after a previously loaded manifest changes.
    if (_SKY_PLUGINS_SWITCHES_HASH_PREV STREQUAL "")
        set(_SKY_PLUGIN_SWITCHES_CHANGED FALSE)
    else()
        set(_SKY_PLUGIN_SWITCHES_CHANGED TRUE)
    endif()
    set(_SKY_PLUGINS_SWITCHES_HASH_PREV "${_SKY_PLUGINS_SWITCHES_HASH}"
        CACHE INTERNAL "MD5 of plugins/plugins.json on last configure" FORCE)
else()
    set(_SKY_PLUGIN_SWITCHES_CHANGED FALSE)
endif()

string(JSON _sky_plugin_count LENGTH "${_SKY_PLUGINS_SWITCHES_JSON}" "plugins")
if (SKY_BUILD_ANIMATION)
    set(_runtime_enabled true)
else()
    set(_runtime_enabled false)
endif()
set(_sky_build_option_names SKY_BUILD_ANIMATION SKY_BUILD_PARTICLE SKY_BUILD_WEATHER)
set(_sky_build_options "    {\"SKY_BUILD_ANIMATION\", ${_runtime_enabled}},\n")
if (SKY_BUILD_PARTICLE)
    set(_runtime_enabled true)
else()
    set(_runtime_enabled false)
endif()
string(APPEND _sky_build_options "    {\"SKY_BUILD_PARTICLE\", ${_runtime_enabled}},\n")
if (SKY_BUILD_WEATHER)
    set(_runtime_enabled true)
else()
    set(_runtime_enabled false)
endif()
string(APPEND _sky_build_options "    {\"SKY_BUILD_WEATHER\", ${_runtime_enabled}},\n")
math(EXPR _sky_build_option_count "${_sky_plugin_count} + 3")
if (_sky_plugin_count GREATER 0)
    math(EXPR _sky_plugin_last "${_sky_plugin_count} - 1")
    foreach(_i RANGE ${_sky_plugin_last})
        string(JSON _plugin_name GET "${_SKY_PLUGINS_SWITCHES_JSON}" "plugins" "${_i}" "name")
        string(JSON _cmake_var   GET "${_SKY_PLUGINS_SWITCHES_JSON}" "plugins" "${_i}" "cmake_var")
        list(APPEND _sky_build_option_names "${_cmake_var}")
        string(JSON _enabled     GET "${_SKY_PLUGINS_SWITCHES_JSON}" "plugins" "${_i}" "enabled")
        if (_enabled)
            set(_default ON)
        else()
            set(_default OFF)
        endif()
        if (_SKY_PLUGIN_SWITCHES_CHANGED)
            set(${_cmake_var} ${_default} CACHE BOOL "Plugin switch: ${_plugin_name}" FORCE)
        else()
            set(${_cmake_var} ${_default} CACHE BOOL "Plugin switch: ${_plugin_name}")
        endif()
        if (${_cmake_var})
            set(_runtime_enabled true)
        else()
            set(_runtime_enabled false)
        endif()
        string(APPEND _sky_build_options "    {\"${_cmake_var}\", ${_runtime_enabled}},\n")
    endforeach()
endif()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/framework/BuildOptions.h" CONTENT
"#pragma once
#include <array>
#include <string_view>
#include <utility>
namespace sky::build {
inline constexpr std::array<std::pair<std::string_view, bool>, ${_sky_build_option_count}> BUILD_OPTIONS = {{
${_sky_build_options}}};
}
")
set_property(GLOBAL PROPERTY SKY_RUNTIME_BUILD_OPTIONS "${_sky_build_option_names}")
unset(_sky_build_option_names)
unset(_sky_build_options)
unset(_sky_build_option_count)
unset(_runtime_enabled)

# cpython is derived from python plugin switch.
if (SKY_BUILD_PYTHON)
    set(SKY_BUILD_CPYTHON ON CACHE BOOL "CPython embed (required by python plugin)" FORCE)
else()
    set(SKY_BUILD_CPYTHON OFF CACHE BOOL "CPython embed (required by python plugin)" FORCE)
endif()

# OpenSSL is derived from the python ssl switch (and requires the python plugin).
if (SKY_BUILD_PYTHON AND SKY_PYTHON_SSL)
    set(SKY_BUILD_OPENSSL ON CACHE BOOL "OpenSSL for python ssl (required by SKY_PYTHON_SSL)" FORCE)
else()
    set(SKY_BUILD_OPENSSL OFF CACHE BOOL "OpenSSL for python ssl (required by SKY_PYTHON_SSL)" FORCE)
    if (SKY_PYTHON_SSL AND NOT SKY_BUILD_PYTHON)
        message(WARNING "SKY_PYTHON_SSL is ON but the python plugin is disabled; OpenSSL will not be used")
    endif()
endif()

unset(_sky_plugin_count)
unset(_sky_plugin_last)
unset(_i)
unset(_plugin_name)
unset(_cmake_var)
unset(_enabled)
unset(_default)
unset(_SKY_PLUGIN_SWITCHES_CHANGED)
unset(_SKY_PLUGINS_SWITCHES_JSON)
unset(_SKY_PLUGINS_SWITCHES_HASH)
unset(_SKY_PLUGINS_SWITCHES_CONFIG)
