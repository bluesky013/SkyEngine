set(CURRENT_FOLDER Engine/Foundation)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)

file(GLOB_RECURSE UNIX_ASYNC_SRC platform/unix/async/*)
file(GLOB_RECURSE UNIX_FILE_SRC platform/unix/file/*)

if (${CMAKE_SYSTEM_NAME} STREQUAL "Windows")
    file(GLOB_RECURSE CORE_PLATFORM_SRC
        platform/windows/*)
elseif(${CMAKE_SYSTEM_NAME} STREQUAL "Darwin")
    file(GLOB_RECURSE CORE_PLATFORM_SRC
        platform/macos/*)
    list(APPEND CORE_PLATFORM_SRC ${UNIX_FILE_SRC})
elseif(${CMAKE_SYSTEM_NAME} STREQUAL "iOS")
    # iOS reuses the macOS mach-based async primitives (Semaphore/Thread).
    file(GLOB_RECURSE CORE_PLATFORM_SRC
        platform/macos/*)
    list(APPEND CORE_PLATFORM_SRC ${UNIX_FILE_SRC})
elseif(${CMAKE_SYSTEM_NAME} STREQUAL "Android")
    file(GLOB_RECURSE CORE_PLATFORM_SRC
        platform/android/*)
    list(APPEND CORE_PLATFORM_SRC ${UNIX_ASYNC_SRC} ${UNIX_FILE_SRC})
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB_RECURSE CORE_PLATFORM_SRC
        platform/unix/*)
elseif(CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    file(GLOB_RECURSE CORE_PLATFORM_SRC platform/ohos/*)
    list(APPEND CORE_PLATFORM_SRC ${UNIX_ASYNC_SRC} ${UNIX_FILE_SRC})
endif ()

if (NOT CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    list(APPEND CORE_PLATFORM_SRC platform/common/PlatformLog.cpp)
endif ()

set(CORE_OPT_LIBS)
if (SKY_USE_TRACY)
    list(APPEND CORE_OPT_LIBS   3rdParty::tracy)
endif ()

# The LOG_* macros map to __android_log_print on Android; every artifact that
# uses them must link liblog. Attaching it to Core makes it propagate to all
# consumers (Aurora backends, plugins, launcher).
set(CORE_PLATFORM_LIBS)
if (${CMAKE_SYSTEM_NAME} STREQUAL "Android")
    list(APPEND CORE_PLATFORM_LIBS log)
elseif(${CMAKE_SYSTEM_NAME} STREQUAL "Linux")
    list(APPEND CORE_PLATFORM_LIBS ${CMAKE_DL_LIBS})
elseif(CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    list(APPEND CORE_PLATFORM_LIBS hilog_ndk.z)
endif ()

sky_add_library(TARGET Core STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
        ${CORE_PLATFORM_SRC}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        3rdParty::sfmt
        3rdParty::rapidjson
        ${CORE_OPT_LIBS}
        ${CORE_PLATFORM_LIBS}
    INSTALL_DIR
        include
    )

if (SKY_BUILD_TEST)
    add_subdirectory(test)
endif ()
