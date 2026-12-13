add_library(Aurora.Renderer.Interface INTERFACE)
target_compile_features(Aurora.Renderer.Interface INTERFACE cxx_std_20)
target_include_directories(Aurora.Renderer.Interface INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(Aurora.Renderer.Interface INTERFACE Core Aurora.RHI.Interface)
install(TARGETS Aurora.Renderer.Interface EXPORT SkyEngineExport)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

set(RESOURCE_DATA_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/resource/Skin.cpp)
list(REMOVE_ITEM SRC_FILES ${RESOURCE_DATA_SRC})
sky_add_library(TARGET Aurora.ResourceData.Static STATIC
    SOURCES ${RESOURCE_DATA_SRC}
    PUBLIC_INC include
    LINK_LIBS Core Aurora.RHI.Interface
    INSTALL_DIR include
)

sky_add_library(TARGET Aurora.Core.Static STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
        src/renderer
    PUBLIC_INC
        include
    LINK_LIBS
        Core
        Aurora.ResourceData.Static
        Aurora.RHI.Static
        3rdParty::rapidjson
    INSTALL_DIR
        include
)

file(GLOB TEST_FILES test/*.cpp)
set(GPU_TEST_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/test/BufferResourceTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test/BuiltinGeometryTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test/FrameGraphCompositionTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test/RenderGeometryTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test/TextureResourceTest.cpp
)
list(REMOVE_ITEM TEST_FILES ${GPU_TEST_FILES})

if (SKY_BUILD_TEST)
    sky_add_test(TARGET Aurora.CoreTest
        SOURCES
            ${TEST_FILES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test/main.cpp
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test
            ${CMAKE_CURRENT_SOURCE_DIR}/src/renderer
        LIBS
            Aurora.Core.Static
            Aurora.RHI.Static
            3rdParty::googletest
    )
    target_compile_definitions(Aurora.CoreTest PRIVATE
        SHADER_TEST_PACKAGE_ROOT="${PROJECT_BINARY_DIR}/shader-package-test/relocated/shaders")

    sky_add_test(TARGET Aurora.Core.GpuTest
        SOURCES
            ${GPU_TEST_FILES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test/main.cpp
        INCS
            ${CMAKE_CURRENT_SOURCE_DIR}/../rhi/test
            ${CMAKE_CURRENT_SOURCE_DIR}/src/renderer
        LIBS
            Aurora.Core.Static
            Aurora.RHI.Static
            3rdParty::googletest
        LABELS gpu
    )
    if (TARGET Aurora.Vulkan)
        add_dependencies(Aurora.Core.GpuTest Aurora.Vulkan)
    endif()
    if (TARGET Aurora.DX12)
        add_dependencies(Aurora.Core.GpuTest Aurora.DX12)
    endif()
    if (TARGET Aurora.Metal)
        add_dependencies(Aurora.Core.GpuTest Aurora.Metal)
    endif()
endif ()
