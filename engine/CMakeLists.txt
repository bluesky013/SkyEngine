set(CURRENT_FOLDER Engine)

include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/module_resources.cmake)
file(GLOB engine_resource_configs LIST_DIRECTORIES false CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*/resources.json")
list(SORT engine_resource_configs)
foreach(resource_config IN LISTS engine_resource_configs)
    sky_register_module_resources(CONFIG "${resource_config}")
endforeach()

add_subdirectory(framework)
add_subdirectory(core)
add_subdirectory(animation)
add_subdirectory(animation/assets)

add_subdirectory(content)
add_subdirectory(audio)
add_subdirectory(aurora)
add_subdirectory(particle)
add_subdirectory(weather)
add_subdirectory(ui)
add_subdirectory(physics)
add_subdirectory(network)
add_subdirectory(navigation)
add_subdirectory(terrain)
add_subdirectory(vegetation)
add_subdirectory(script)
add_subdirectory(mcp)

# The launcher is no longer an engine target: it is project-owned (see the
# `add-project-native-layout` change). Engine/plugin targets still register
# `DEPENDENCIES Launcher`, which the project's native entry binds via
# `sky_set_dependency(TARGET Launcher)`.

# Non-Qt editor (editor core + shell + tests).
if (SKY_BUILD_SANDBOX OR SKY_BUILD_TEST)
    add_subdirectory(sandbox)
endif()

# Feature editor-extension modules (asset-view data + custom views). They depend on the
# editor framework (EditorCore / EditorUi), so they must be configured after `sandbox`.
if (SKY_BUILD_SANDBOX)
    add_subdirectory(aurora/editor)
endif()

# Animation integration requires the engine and editor targets configured above.
if (SKY_BUILD_ANIMATION)
    set(CURRENT_FOLDER Engine/Animation)
    add_subdirectory(animation/adaptor)
    set(CURRENT_FOLDER Engine)
endif ()
if (SKY_DEVELOP)
    add_subdirectory(animation/builder)
    if (SKY_BUILD_ANIMATION AND SKY_BUILD_SANDBOX)
        add_subdirectory(animation/editor)
    endif ()
endif ()

if (SKY_BUILD_PARTICLE AND SKY_DEVELOP AND SKY_BUILD_SANDBOX)
    add_subdirectory(particle/editor)
endif ()

if (SKY_BUILD_SANDBOX OR SKY_BUILD_TEST)
    add_subdirectory(content/editor)
endif ()

# Configure sandbox tests after feature editor modules (e.g. particle/editor)
# so optional authoring integration tests see those targets.
if (SKY_BUILD_TEST)
    add_subdirectory(sandbox/test)
endif ()

if (SKY_BUILD_SANDBOX)
    sky_set_dependency(TARGET SandboxEditor)
endif()
