//
// Created on 2026/11/28.
//

#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_SCENE_GI_FIELDS(F, A, T)                                                                                                              \
    F(T, FLOAT4, originSpacing)                                                                                                                      \
    F(T, FLOAT4, countsDistance)                                                                                                                     \
    F(T, FLOAT4, controls)                                                                                                                           \
    F(T, FLOAT4, update)                                                                                                                             \
    F(T, FLOAT4, trace)                                                                                                                              \
    F(T, FLOAT4, lightCount)                                                                                                                         \
    F(T, FLOAT4, vct)                                                                                                                                \
    F(T, FLOAT4, vctExtent)                                                                                                                          \
    F(T, FLOAT4, vctTracing)                                                                                                                         \
    A(T, FLOAT4, positions, 8)                                                                                                                       \
    A(T, FLOAT4, directions, 8)                                                                                                                      \
    A(T, FLOAT4, colors, 8)                                                                                                                          \
    A(T, FLOAT4, cones, 8)

#define AURORA_SCENE_GI_RESOURCES(R)                                                                                                                 \
    R(UNIFORM, SceneGiParams, gSceneGi, 1, 12, AURORA_SCENE_GI_FIELDS)                                                                               \
    R(TEXTURE, TEXTURE2D, FLOAT4, gGiIrradiance, 1, 13)                                                                                              \
    R(TEXTURE, TEXTURE2D, FLOAT4, gGiDistance, 1, 14)                                                                                                \
    R(SAMPLER, REGULAR, gGiSampler, 1, 15)                                                                                                           \
    R(STRUCTURED, FLOAT4, gGiNodes, 1, 16)                                                                                                           \
    R(STRUCTURED, FLOAT4, gGiTriangles, 1, 17)                                                                                                       \
    R(TEXTURE, TEXTURE2D, FLOAT4, gGiRays, 1, 18)                                                                                                    \
    R(STRUCTURED, FLOAT4, gGiInstances, 1, 19)                                                                                                       \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVctSource, 1, 20)                                                                                                 \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVct0, 1, 21)                                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVct1, 1, 22)                                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVct2, 1, 23)                                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVct3, 1, 24)                                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVct4, 1, 25)                                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVct5, 1, 26)                                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVct6, 1, 27)                                                                                                      \
    R(STRUCTURED, FLOAT4, gVctTransforms, 1, 28)

AURORA_SHADER_PASS(sky::aurora::shared, SceneGiPass, AURORA_SCENE_GI_RESOURCES)

#undef AURORA_SCENE_GI_RESOURCES
#undef AURORA_SCENE_GI_FIELDS
