set(CURRENT_FOLDER Engine/Script)

set(SCRIPT_CORE_SRC
    src/ScriptBackendRegistry.cpp
    src/ScriptHostApi.cpp
    src/ScriptReflectionBridge.cpp
    src/ScriptWorldContext.cpp
)
set(SCRIPT_CORE_INC
    include/script/IScriptBackend.h
    include/script/IScriptInstance.h
    include/script/ScriptBackendRegistry.h
    include/script/ScriptHostApi.h
    include/script/ScriptReflectionBridge.h
    include/script/ScriptStatus.h
    include/script/ScriptValue.h
    include/script/ScriptWorldContext.h
)

set(SCRIPT_WORLD_SRC
    src/ScriptComponent.cpp
    src/ScriptWorldSubSystem.cpp
)
set(SCRIPT_WORLD_INC
    include/script/ScriptComponent.h
    include/script/ScriptWorldSubSystem.h
)

sky_add_library(TARGET Script STATIC
    SOURCES
        ${SCRIPT_CORE_SRC}
        ${SCRIPT_CORE_INC}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Framework
)
set_target_properties(Script PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_library(TARGET Script.World.Static STATIC
    SOURCES
        ${SCRIPT_WORLD_SRC}
        ${SCRIPT_WORLD_INC}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Script
        Framework
        3rdParty::rapidjson
)
set_target_properties(Script.World.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

sky_add_module(TARGET Script.Metadata
    SOURCES
        module/ScriptMetadataModule.cpp
    LINK_LIBS
        Script.World.Static
)
sky_add_dependency(TARGET Script.Metadata DEPENDENCIES Launcher SandboxEditor AssetTool)

sky_add_module(TARGET Script.World
    SOURCES
        module/ScriptWorldModule.cpp
    LINK_LIBS
        Script.World.Static
)
sky_add_dependency(TARGET Script.World DEPENDENCIES Launcher SandboxEditor)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*)
    sky_add_test(TARGET ScriptTest
        SOURCES
            ${TEST_FILES}
        LIBS
            Script.World.Static
            Script
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:ScriptTest>
    )
endif ()
