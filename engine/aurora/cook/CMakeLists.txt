# Lightweight Core-only procedural modeling + .skymesh recipe kernel shared by
# AuroraCook.Static and Aurora.Editor.Mcp.Static without pulling Assimp/RHI.
file(GLOB_RECURSE PROCEDURAL_SRC_FILES procedural/src/*)
file(GLOB_RECURSE PROCEDURAL_INC_FILES procedural/include/*)

sky_add_library(TARGET AuroraProcedural.Static STATIC
    SOURCES
        ${PROCEDURAL_SRC_FILES}
        ${PROCEDURAL_INC_FILES}
    PRIVATE_INC
        procedural/src
    PUBLIC_INC
        procedural/include
    LINK_LIBS
        Core
    )
set_target_properties(AuroraProcedural.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

# one AuroraCook.Static for all cookers; each cooker contributes its sources
# under <name>/src + <name>/include and its own third-party deps
file(GLOB_RECURSE SRC_FILES image/src/* mesh/src/* material/src/* lodgroup/src/*)
file(GLOB_RECURSE INC_FILES image/include/* mesh/include/* material/include/* lodgroup/include/*)

sky_find_3rd(TARGET stb          DIR stb)
sky_find_3rd(TARGET astc         DIR astc)
sky_find_3rd(TARGET assimp       DIR assimp)
sky_find_3rd(TARGET meshoptimizer DIR meshoptimizer)

set(COOK_THIRD_PARTY_LIBS
    3rdParty::stb
    3rdParty::astc
    3rdParty::assimp
    3rdParty::meshoptimizer)

# BC7 uses ispc_texcomp, which currently ships only Win32 and MacOS-x86 binaries.
set(_sky_cook_has_ispc_texcomp ON)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_sky_cook_has_ispc_texcomp OFF)
elseif (CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    if (CMAKE_OSX_ARCHITECTURES)
        if (CMAKE_OSX_ARCHITECTURES MATCHES "arm64")
            set(_sky_cook_has_ispc_texcomp OFF)
        endif ()
    elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
        set(_sky_cook_has_ispc_texcomp OFF)
    endif ()
endif ()
set(COOK_DEFINITIONS)
if (_sky_cook_has_ispc_texcomp)
    sky_find_3rd(TARGET ispc_texcomp DIR ispc_texcomp)
    list(APPEND COOK_THIRD_PARTY_LIBS 3rdParty::ispc_texcomp)
    list(APPEND COOK_DEFINITIONS SKY_COOK_HAS_ISPC_TEXCOMP=1)
endif ()
unset(_sky_cook_has_ispc_texcomp)

sky_add_library(TARGET AuroraCook.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        image/src
        mesh/src
    PUBLIC_INC
        image/include
        mesh/include
        material/include
        lodgroup/include
    LINK_LIBS
        AuroraProcedural.Static
        Aurora.Assets.Static
        Aurora.RHI.Data.Static
        Animation.Authoring.Static
        Animation.Assets.Static
        Framework
        Physics.SoftBody.Interface
        Core
        ${COOK_THIRD_PARTY_LIBS}
    )
if (COOK_DEFINITIONS)
    target_compile_definitions(AuroraCook.Static PUBLIC ${COOK_DEFINITIONS})
endif ()

sky_add_library(TARGET Aurora.Cook SHARED
    SOURCES
        module/AuroraCookModule.cpp
    LINK_LIBS
        AuroraCook.Static
    )
sky_add_dependency(TARGET Aurora.Cook DEPENDENCIES Launcher Editor SandboxEditor AssetTool)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET Aurora.CookTest
        SOURCES
            ${TEST_FILES}
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test
        LIBS
            AuroraCook.Static
            Content.Assets.Static
            Aurora.RHI.Static
            Core
            3rdParty::googletest
        )
endif ()
