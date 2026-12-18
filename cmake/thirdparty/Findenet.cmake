# ENet static transport used by plugins/network/udp (Network.Transport.Udp).
# zpl-c/enet installs a single header (include/enet.h) and a static lib named enet.
if (TARGET 3rdParty::enet)
    set(enet_FOUND True)
    return()
endif ()

if (NOT EXISTS "${enet_PATH}/include/enet.h")
    set(enet_FOUND False)
    return()
endif ()

if (WIN32)
    sky_3rd_static(enet LIBS enet EXT_LIBS ws2_32 winmm)
else()
    sky_3rd_static(enet LIBS enet)
endif()
