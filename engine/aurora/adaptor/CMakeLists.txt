add_library(Aurora.Adaptor.Interface INTERFACE)
target_compile_features(Aurora.Adaptor.Interface INTERFACE cxx_std_20)
target_include_directories(Aurora.Adaptor.Interface INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(Aurora.Adaptor.Interface INTERFACE Aurora.Renderer.Interface Aurora.Pipeline.Interface Framework Core)
install(TARGETS Aurora.Adaptor.Interface EXPORT SkyEngineExport)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

set(ASSET_SRC_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/MeshAsset.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SkinAsset.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/MaterialReflection.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/assets/LodGroupAsset.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/assets/AuroraAssetReflection.cpp
)
list(REMOVE_ITEM SRC_FILES ${ASSET_SRC_FILES})

sky_add_library(TARGET Aurora.Assets.Static STATIC
    SOURCES
        ${ASSET_SRC_FILES}
    LINK_LIBS
        Aurora.Adaptor.Interface
        Aurora.Core.Static
        Aurora.Pipeline.Static
        Animation.Assets.Static
        Framework
        Core
)

# Runtime/world integration consumes the shared persistent formats.
sky_add_library(TARGET Aurora.Adaptor.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    LINK_LIBS
        Aurora.Adaptor.Interface
        Aurora.Assets.Static
        Aurora.Core.Static
        Aurora.Pipeline.Static
        Aurora.RHI.Static
        Animation
        Framework
        Core
)

file(GLOB_RECURSE TEST_FILES test/*)
if (SKY_BUILD_TEST)
    sky_add_test(TARGET Aurora.AdaptorTest
        SOURCES
            ${TEST_FILES}
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/src/renderer
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test
            ${CMAKE_CURRENT_SOURCE_DIR}/../core/test
        LIBS
            Aurora.Adaptor.Static
            Content.Assets.Static
            Aurora.RHI.Static
            Aurora.ShaderCompiler.Static
            Core
            3rdParty::googletest
    )
    target_compile_definitions(Aurora.AdaptorTest PRIVATE
        SHADER_TEST_SOURCE_ROOT="$<TARGET_FILE_DIR:Aurora.AdaptorTest>/assets/shaders")
endif ()
