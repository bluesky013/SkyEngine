add_library(Aurora.Pipeline.Interface INTERFACE)
target_compile_features(Aurora.Pipeline.Interface INTERFACE cxx_std_20)
target_include_directories(Aurora.Pipeline.Interface INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(Aurora.Pipeline.Interface INTERFACE Aurora.Renderer.Interface)
install(TARGETS Aurora.Pipeline.Interface EXPORT SkyEngineExport)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

file(GLOB SHARED_HEADERS shaders/*.h)

sky_add_library(TARGET Aurora.Pipeline.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
        ${SHARED_HEADERS}
    PRIVATE_INC
        src
        shaders
    LINK_LIBS
        Core
        Aurora.Pipeline.Interface
        Aurora.RHI.Static
        Aurora.Core.Static
)

file(GLOB_RECURSE TEST_FILES test/*)
set(GPU_TEST_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/test/ResourceTiersTest.cpp
)
list(REMOVE_ITEM TEST_FILES ${GPU_TEST_FILES})

if (SKY_BUILD_TEST)
    sky_add_test(TARGET Aurora.PipelineTest
        SOURCES
            ${TEST_FILES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test/main.cpp
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test
            ${CMAKE_CURRENT_SOURCE_DIR}/../core/test
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders
        LIBS
            Aurora.Pipeline.Static
            Aurora.ShaderCompiler.Static
            3rdParty::googletest
    )
    target_compile_definitions(Aurora.PipelineTest PRIVATE
        AURORA_SHADER_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../assets/shaders"
        AURORA_TEST_SHADER_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/assets/shaders"
        SHADER_TEST_SOURCE_ROOT="$<TARGET_FILE_DIR:Aurora.PipelineTest>/assets/shaders")

    sky_add_test(TARGET Aurora.Pipeline.GpuTest
        SOURCES
            ${GPU_TEST_FILES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test/main.cpp
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test
            ${CMAKE_CURRENT_SOURCE_DIR}/../core/test
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders
        LIBS
            Aurora.Pipeline.Static
            Aurora.ShaderCompiler.Static
            3rdParty::googletest
        LABELS gpu
    )
    target_compile_definitions(Aurora.Pipeline.GpuTest PRIVATE
        AURORA_SHADER_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../assets/shaders"
        AURORA_TEST_SHADER_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/assets/shaders"
        SHADER_TEST_SOURCE_ROOT="$<TARGET_FILE_DIR:Aurora.Pipeline.GpuTest>/assets/shaders")
    if (TARGET Aurora.Vulkan)
        add_dependencies(Aurora.Pipeline.GpuTest Aurora.Vulkan)
    endif()
    if (TARGET Aurora.DX12)
        add_dependencies(Aurora.Pipeline.GpuTest Aurora.DX12)
    endif()
    if (TARGET Aurora.Metal)
        add_dependencies(Aurora.Pipeline.GpuTest Aurora.Metal)
    endif()
endif ()
