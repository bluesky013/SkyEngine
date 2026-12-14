# Valve GameNetworkingSockets static library (X25519 + AES-GCM encrypted UDP).
if (WIN32)
    sky_3rd_static(gns LIBS GameNetworkingSockets_s INCLUDE_SUBDIR GameNetworkingSockets EXT_LIBS ws2_32 crypt32 winmm iphlpapi)
elseif (APPLE)
    sky_3rd_static(gns LIBS GameNetworkingSockets_s INCLUDE_SUBDIR GameNetworkingSockets EXT_LIBS "-framework CoreFoundation")
elseif (ANDROID)
    sky_3rd_static(gns LIBS GameNetworkingSockets_s INCLUDE_SUBDIR GameNetworkingSockets EXT_LIBS log)
else ()
    sky_3rd_static(gns LIBS GameNetworkingSockets_s INCLUDE_SUBDIR GameNetworkingSockets EXT_LIBS pthread dl)
endif ()

if (TARGET 3rdParty::gns)
    target_compile_definitions(3rdParty::gns INTERFACE STEAMNETWORKINGSOCKETS_STATIC_LINK)
endif ()
