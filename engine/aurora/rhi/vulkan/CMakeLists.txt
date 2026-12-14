file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

if (WIN32)
    file(GLOB_RECURSE PLATFORM_SRC platform/windows/*)
elseif(${CMAKE_SYSTEM_NAME} STREQUAL "Darwin")
    file(GLOB_RECURSE PLATFORM_SRC platform/macos/*)
    # Aurora.Vulkan compiles with VK_NO_PROTOTYPES against 3rdParty::vulkan_headers
    # and dlopen()s libvulkan/MoltenVK at runtime; Vulkan SDK is optional at build time.
    find_package(Vulkan QUIET)
    if (Vulkan_FOUND)
        add_library(MoltenVk INTERFACE IMPORTED GLOBAL)
        target_link_libraries(MoltenVk INTERFACE ${Vulkan_LIBRARIES})
        target_include_directories(MoltenVk INTERFACE ${Vulkan_INCLUDE_DIRS})
    endif()

elseif(ANDROID)
    file(GLOB_RECURSE PLATFORM_SRC platform/android/*)
elseif(CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    file(GLOB_RECURSE PLATFORM_SRC platform/ohos/*)
endif()

sky_add_library(TARGET Aurora.Vulkan SHARED
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
        ${PLATFORM_SRC}
    PRIVATE_INC
        src
        platform
    PUBLIC_INC
        include
    LINK_LIBS
        Core
        Aurora.RHI.Static
        Aurora.FrameBackend.Static
        3rdParty::vulkan_headers
        3rdParty::vma
        ${MoltenVk}
)

target_compile_definitions(Aurora.Vulkan PUBLIC VK_NO_PROTOTYPES)

if (WIN32)
    target_compile_definitions(Aurora.Vulkan PUBLIC VK_USE_PLATFORM_WIN32_KHR)
elseif (APPLE)
    target_compile_definitions(Aurora.Vulkan PUBLIC VK_USE_PLATFORM_METAL_EXT)
    if (Vulkan_LIBRARY)
        target_compile_definitions(Aurora.Vulkan PRIVATE SKY_VULKAN_LIBRARY_PATH="${Vulkan_LIBRARY}")
    endif()
elseif (ANDROID)
    target_compile_definitions(Aurora.Vulkan PUBLIC VK_USE_PLATFORM_ANDROID_KHR)
elseif (CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    target_compile_definitions(Aurora.Vulkan PUBLIC VK_USE_PLATFORM_OHOS)
endif()

if(ANDROID)
    target_compile_definitions(Aurora.Vulkan PUBLIC VMA_VULKAN_VERSION=1003000)
    target_link_libraries(Aurora.Vulkan android)
endif()

sky_add_dependency(TARGET Aurora.Vulkan DEPENDENCIES Launcher Editor AuroraTest SandboxEditor)
