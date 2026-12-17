file(GLOB_RECURSE SRC_FILES src/* include/*)
file(GLOB_RECURSE TEST_FILES test/*)

sky_find_3rd(TARGET stb DIR stb)

sky_add_library(TARGET Particle.Editor.Static STATIC
    SOURCES
        ${SRC_FILES}
    PUBLIC_INC
        include
    LINK_LIBS
        Particle
        Particle.Assets.Static
        Framework
        EditorCore
        EditorUi
        EditorWidgets
)
set_target_properties(Particle.Editor.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)
if (MSVC)
    target_compile_options(Particle.Editor.Static PRIVATE /bigobj)
endif ()

set(PARTICLE_EDITOR_EXTRA_LIBS)
set(PARTICLE_EDITOR_EXTRA_DEFS)
if (SKY_DEVELOP AND TARGET Mcp)
    file(GLOB_RECURSE MCP_SRC_FILES mcp/src/*)
    file(GLOB_RECURSE MCP_INC_FILES mcp/include/*)

    sky_add_library(TARGET Particle.Editor.Mcp.Static STATIC
        SOURCES
            ${MCP_SRC_FILES}
            ${MCP_INC_FILES}
        PUBLIC_INC
            mcp/include
        LINK_LIBS
            Particle
            Particle.Assets.Static
            Mcp
            EditorCore
            Framework
            Core
            3rdParty::stb
    )
    set_target_properties(Particle.Editor.Mcp.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if (MSVC)
        target_compile_options(Particle.Editor.Mcp.Static PRIVATE /bigobj)
    endif ()
    list(APPEND PARTICLE_EDITOR_EXTRA_LIBS Particle.Editor.Mcp.Static)
    list(APPEND PARTICLE_EDITOR_EXTRA_DEFS SKY_PARTICLE_EDITOR_HAS_MCP=1)
endif ()

sky_add_module(TARGET Particle.Editor
    SOURCES
        module/ParticleEditorModule.cpp
    PRIVATE_DEFS
        ${PARTICLE_EDITOR_EXTRA_DEFS}
    LINK_LIBS
        Particle.Editor.Static
        ${PARTICLE_EDITOR_EXTRA_LIBS}
)
sky_add_dependency(TARGET Particle.Editor DEPENDENCIES SandboxEditor)

if (SKY_BUILD_TEST)
    sky_add_test(TARGET Particle.EditorTest
        SOURCES
            ${TEST_FILES}
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/../../aurora/rhi/test
        LIBS
            Particle.Editor.Static
            3rdParty::googletest
    )

    if (TARGET Particle.Editor.Mcp.Static)
        sky_add_test(TARGET Particle.EditorMcpTest
            SOURCES
                ${CMAKE_CURRENT_SOURCE_DIR}/mcp/test/ParticleMcpTest.cpp
            LIBS
                Particle.Editor.Mcp.Static
                Particle.Adaptor.Static
                Particle.Builder.Static
                Content.Assets.Static
                Core
                3rdParty::googletest
        )
    endif ()
endif ()
