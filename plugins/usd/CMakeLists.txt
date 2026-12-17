if(NOT SKY_DEVELOP OR SKY_MOBILE OR NOT CMAKE_SYSTEM_NAME MATCHES "^(Windows|Darwin)$" OR
   NOT SKY_MODULE_PACKAGING STREQUAL "dynamic")
    message(FATAL_ERROR "SKY_BUILD_USD requires a Windows/macOS desktop Develop host with dynamic modules")
endif()

include(${ENGINE_ROOT}/cmake/plugin_config.cmake)
include(${ENGINE_ROOT}/cmake/module_resources.cmake)
if(NOT TARGET 3rdParty::usd)
    message(FATAL_ERROR "SKY_BUILD_USD requires the pinned shared USD bootstrap package")
endif()
foreach(property USD_SDK_ID USD_RUNTIME_LIBRARIES USD_PLUGIN_RESOURCE_DIRECTORY USD_ADDITIONAL_PLUGIN_RESOURCE_DIRECTORY USD_LICENSE_FILES USD_SDK_MANIFEST USD_SDK_DIRECTORY)
    get_target_property(${property} 3rdParty::usd ${property})
    if(NOT ${property})
        message(FATAL_ERROR "USD package is missing ${property}")
    endif()
endforeach()

sky_runtime_resource_directory(usd_runtime_directory)
set(usd_resource_subdir "usd/${USD_SDK_ID}")
set(usd_staged_directory "${usd_runtime_directory}/${usd_resource_subdir}")
set(_usd_stage_config "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/StageSdkConfig.cmake")
file(GENERATE OUTPUT "${_usd_stage_config}"
    CONTENT
"set(SDK_DIRECTORY \"${USD_SDK_DIRECTORY}\")
set(PLUGIN_DIRECTORY \"${USD_PLUGIN_RESOURCE_DIRECTORY}\")
set(ADDITIONAL_PLUGIN_DIRECTORY \"${USD_ADDITIONAL_PLUGIN_RESOURCE_DIRECTORY}\")
set(SDK_MANIFEST \"${USD_SDK_MANIFEST}\")
set(RUNTIME_LIBRARIES \"${USD_RUNTIME_LIBRARIES}\")
set(LICENSE_FILES \"${USD_LICENSE_FILES}\")
set(DESTINATION \"${usd_staged_directory}\")
set(RUNTIME_DIRECTORY \"${usd_runtime_directory}\")
set(TARGET_SYSTEM \"${CMAKE_SYSTEM_NAME}\")
")
add_custom_target(SkyUsd.Resources.Stage
    COMMAND ${CMAKE_COMMAND}
        "-DCONFIG_FILE=${_usd_stage_config}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/StageSdk.cmake"
    VERBATIM)

add_subdirectory(core)
sky_add_module(TARGET SkyUsd.Metadata
    SOURCES core/module/UsdMetadataModule.cpp
    LINK_LIBS SkyUsd.Core Framework Core)
target_compile_definitions(SkyUsd.Metadata PRIVATE SKY_USD_RESOURCE_SUBDIR="${usd_resource_subdir}/lib/usd")
foreach(configuration Debug Release)
    set(manifest "${3RD_PATH}/usd/${configuration}/sky-sdk.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    file(READ "${manifest}" manifest_hex HEX)
    string(REGEX REPLACE "(..)" "0x\\1," manifest_bytes "${manifest_hex}")
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/${configuration}/UsdSdkManifest.generated.h"
        CONTENT "#pragma once\nnamespace sky::usd::detail {\ninline constexpr unsigned char SDK_MANIFEST[] = {${manifest_bytes}};\n}\n")
endforeach()
target_include_directories(SkyUsd.Metadata PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/$<IF:$<CONFIG:Debug>,Debug,Release>")
add_subdirectory(exporter)
if(SKY_BUILD_SANDBOX)
    add_subdirectory(editor)
endif()

foreach(consumer SkyUsd.Core SkyUsd.Metadata SkyUsd.Exporter SkyUsd.Editor SkyUsd.CoreTest SkyUsd.ExporterTest SkyUsd.EditorTest)
    if(TARGET ${consumer})
        add_dependencies(${consumer} SkyUsd.Resources.Stage)
        if(APPLE)
            set_property(TARGET ${consumer} APPEND PROPERTY BUILD_RPATH "@loader_path" "@loader_path/${usd_resource_subdir}/lib")
            set_property(TARGET ${consumer} APPEND PROPERTY INSTALL_RPATH "@loader_path" "@loader_path/${usd_resource_subdir}/lib")
        endif()
    endif()
endforeach()
foreach(test_target SkyUsd.CoreTest SkyUsd.ExporterTest SkyUsd.EditorTest)
    if(TARGET ${test_target})
        target_compile_definitions(${test_target} PRIVATE SKY_USD_TEST_PLUGIN_DIRECTORY="${usd_staged_directory}/lib/usd")
    endif()
endforeach()

install(TARGETS SkyUsd.Core SkyUsd.Metadata SkyUsd.Exporter
    LIBRARY DESTINATION bin COMPONENT UsdTools
    RUNTIME DESTINATION bin COMPONENT UsdTools)
if(TARGET SkyUsd.Editor)
    install(TARGETS SkyUsd.Editor
        LIBRARY DESTINATION bin COMPONENT UsdTools
        RUNTIME DESTINATION bin COMPONENT UsdTools)
endif()
install(DIRECTORY "${usd_staged_directory}/" DESTINATION "bin/${usd_resource_subdir}" COMPONENT UsdTools)
if(WIN32)
    install(FILES ${USD_RUNTIME_LIBRARIES} DESTINATION bin COMPONENT UsdTools)
endif()
sky_plugin_apply_target_dependencies(CONFIG "${CMAKE_CURRENT_LIST_DIR}/plugin.json")
