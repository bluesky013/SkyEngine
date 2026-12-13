#pragma once

#if defined(_WIN32)
    #if defined(AURORA_EDITOR_IMPLEMENTATION)
        #define AURORA_EDITOR_API __declspec(dllexport)
    #else
        #define AURORA_EDITOR_API __declspec(dllimport)
    #endif
#else
    #define AURORA_EDITOR_API __attribute__((visibility("default")))
#endif
