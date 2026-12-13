add_subdirectory(assets)
add_subdirectory(adaptor)

if (SKY_DEVELOP AND NOT SKY_MOBILE)
    add_subdirectory(builder)
endif ()
