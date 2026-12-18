# Out-of-process cook worker: built independent of SKY_BUILD_TOOL.
add_subdirectory(asset_tool)

if (SKY_BUILD_NETWORK AND NOT SKY_MOBILE)
    add_subdirectory(dedicated_server)
endif ()

if (TARGET McpIpc.Static)
    add_subdirectory(sky_mcp)
endif ()

#add_subdirectory(assettools)
#add_subdirectory(terrain)
