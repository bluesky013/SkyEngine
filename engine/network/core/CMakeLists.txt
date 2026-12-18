set(CURRENT_FOLDER Engine/Network)

file(GLOB_RECURSE SRC_FILES src/*)
file(GLOB_RECURSE INC_FILES include/*)
file(GLOB_RECURSE TEST_FILES test/*)

set(NET_PRIVATE_LIBS "")
if (SKY_BUILD_COMPRESSION AND EXISTS "${3RD_PATH}/lz4")
    sky_find_3rd(TARGET lz4 DIR lz4)
    if (TARGET 3rdParty::lz4)
        list(APPEND NET_PRIVATE_LIBS 3rdParty::lz4)
    endif ()
endif ()
if (WIN32)
    list(APPEND NET_PRIVATE_LIBS bcrypt)
endif ()

sky_add_library(TARGET Network STATIC
    SOURCES
        ${SRC_FILES}
        ${INC_FILES}
    PRIVATE_INC
        src
    PUBLIC_INC
        include
    LINK_LIBS
        Core
    PRIVATE_LINK_LIBS
        ${NET_PRIVATE_LIBS}
)
set_target_properties(Network PROPERTIES POSITION_INDEPENDENT_CODE ON)

if (SKY_BUILD_COMPRESSION AND TARGET 3rdParty::lz4)
    target_compile_definitions(Network PRIVATE SKY_NETWORK_LZ4=1)
endif ()

if (SKY_BUILD_TEST)
    sky_add_test(TARGET NetworkTest
        SOURCES
            ${TEST_FILES}
        INCS
            src
            test
        LIBS
            Network
            3rdParty::googletest
        WORKING_DIR
            $<TARGET_FILE_DIR:NetworkTest>
    )

    file(GLOB_RECURSE BENCH_FILES bench/*.cpp)
    if (BENCH_FILES)
        add_executable(NetworkBenchmark ${BENCH_FILES})
        target_link_libraries(NetworkBenchmark PRIVATE Network)
        set_target_properties(NetworkBenchmark PROPERTIES FOLDER "${CURRENT_FOLDER}")
    endif ()
endif ()
