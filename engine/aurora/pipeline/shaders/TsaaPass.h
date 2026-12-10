//
// Created on 2026/12/06.
//

#pragma once
#include <aurora/shader/SharedShader.h>

#define AURORA_TSAA_FIELDS(F, A, T)                                                                                                                  \
    F(T, MAT4, inverseViewProjection)                                                                                                                \
    F(T, MAT4, view)                                                                                                                                 \
    F(T, MAT4, previousViewProjection)                                                                                                               \
    F(T, MAT4, previousView)                                                                                                                         \
    F(T, FLOAT4, cameraPosition)                                                                                                                     \
    F(T, FLOAT4, extentJitter)                                                                                                                       \
    F(T, FLOAT4, filter)                                                                                                                             \
    F(T, FLOAT4, temporal)                                                                                                                           \
    F(T, FLOAT4, options)                                                                                                                            \
    F(T, FLOAT4, exposure)
#define AURORA_TSAA_RESOURCES(R)                                                                                                                     \
    R(UNIFORM, TsaaParams, gTsaa, 1, 0, AURORA_TSAA_FIELDS)                                                                                          \
    R(TEXTURE, TEXTURE2D, FLOAT4, gCurrent, 1, 1)                                                                                                    \
    R(TEXTURE, TEXTURE2D, FLOAT, gDepth, 1, 2)                                                                                                       \
    R(TEXTURE, TEXTURE2D, FLOAT4, gMotion, 1, 3)                                                                                                     \
    R(TEXTURE, TEXTURE2D, FLOAT4, gHistory, 1, 4)                                                                                                    \
    R(TEXTURE, TEXTURE2D, FLOAT, gHistoryDepth, 1, 5)                                                                                                \
    R(TEXTURE, TEXTURE2D, FLOAT4, gReactive, 1, 6)
AURORA_SHADER_PASS(sky::aurora::shared, TsaaPass, AURORA_TSAA_RESOURCES)
#undef AURORA_TSAA_RESOURCES
#undef AURORA_TSAA_FIELDS
