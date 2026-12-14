# Standalone pre-Abseil protobuf static runtime used by GameNetworkingSockets.
if (WIN32)
    sky_3rd_static(protobuf LIBS libprotobuf DEBUG_SUFFIX d LIB_PREFIX "")
else ()
    sky_3rd_static(protobuf LIBS protobuf DEBUG_SUFFIX d)
endif ()
