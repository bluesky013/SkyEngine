#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_GTAO_PASS_FIELDS(F, A, T)                                                                                                             \
    F(T, MAT4, inverseProjection)                                                                                                                    \
    F(T, FLOAT4, viewport)                                                                                                                           \
    F(T, FLOAT4, params)                                                                                                                             \
    F(T, FLOAT4, sampling)

#define AURORA_GTAO_PASS_RESOURCES(R)                                                                                                                \
    R(UNIFORM, GtaoParams, gGtao, 1, 0, AURORA_GTAO_PASS_FIELDS)                                                                                     \
    R(TEXTURE, TEXTURE2D, FLOAT, gGtaoDepth, 1, 1)                                                                                                   \
    R(TEXTURE, TEXTURE2D, FLOAT4, gGtaoColor, 1, 2)                                                                                                  \
    R(TEXTURE, TEXTURE2D, FLOAT4, gGtaoAo, 1, 3)

AURORA_SHADER_PASS(sky::aurora::shared, GtaoPass, AURORA_GTAO_PASS_RESOURCES)

#undef AURORA_GTAO_PASS_RESOURCES
#undef AURORA_GTAO_PASS_FIELDS
