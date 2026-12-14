sky_3rd_header_only(rapidjson)
if (TARGET 3rdParty::rapidjson AND NOT _sky_rapidjson_gcc15_configured
    AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
    AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 15)
    # RapidJSON v1.1.0 assigns to const length in uninstantiated GenericStringRef::operator=.
    target_compile_options(3rdParty::rapidjson INTERFACE $<$<COMPILE_LANGUAGE:CXX>:-Wno-template-body>)
    set(_sky_rapidjson_gcc15_configured TRUE)
endif()
