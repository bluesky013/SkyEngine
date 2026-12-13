set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} ${ENGINE_ROOT}/cmake/thirdparty)
include(${ENGINE_ROOT}/cmake/thirdparty_helpers.cmake)

if(EXISTS ${3RD_PATH})
    # core
    sky_find_3rd(TARGET sfmt          DIR sfmt)

    # framework
    sky_find_3rd(TARGET rapidjson     DIR rapidjson)

    # vulkan
    sky_find_3rd(TARGET vulkan_headers DIR vulkan_headers)
    sky_find_3rd(TARGET vma           DIR vma)

    # d3d12
    if (WIN32)
        sky_find_3rd(TARGET d3d12ma  DIR d3d12ma)
    endif()

    # test
    sky_find_3rd(TARGET googletest    DIR googletest)

    # network backend
    if (SKY_BUILD_NETWORK_ENET)
        sky_find_3rd(TARGET enet        DIR enet)
    endif()

    # animation
    if (SKY_ANIMATION_ACL)
        sky_find_3rd(TARGET acl         DIR acl)
        add_compile_definitions(SKY_ANIMATION_ACL=1)
    endif()

    if (SKY_USE_TRACY)
        sky_find_3rd(TARGET tracy         DIR tracy)
        add_definitions(-DTRACY_ENABLE)
    endif ()

    if (SKY_BUILD_USD)
        sky_find_3rd(TARGET usd DIR usd)
    endif()
else()
    message(FATAL_ERROR "3rdParty folder: ${3RD_PATH} does not exist, call cmake defining a valid 3RD_PATH")
endif()
