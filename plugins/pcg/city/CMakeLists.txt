set(CURRENT_FOLDER Plugins/PCG/City)

add_subdirectory(core)
add_subdirectory(assets)
if (SKY_DEVELOP AND NOT SKY_MOBILE)
    add_subdirectory(builder)
endif ()
