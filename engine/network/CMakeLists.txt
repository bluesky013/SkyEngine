set(CURRENT_FOLDER Engine/Network)

add_subdirectory(core)

if (SKY_BUILD_NETWORK)
    add_subdirectory(adaptor)
endif ()
