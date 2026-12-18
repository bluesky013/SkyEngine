#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_SCENE_LIGHTING_PASS_FIELDS(F, A, T)                                                                                                   \
    F(T, FLOAT4, lightCount)                                                                                                                         \
    A(T, FLOAT4, positions, 8)                                                                                                                       \
    A(T, FLOAT4, directions, 8)                                                                                                                      \
    A(T, FLOAT4, colors, 8)                                                                                                                          \
    A(T, FLOAT4, cones, 8)                                                                                                                           \
    F(T, MAT4, shadowViewProjection0)                                                                                                                \
    F(T, MAT4, shadowViewProjection1)                                                                                                                \
    F(T, MAT4, shadowViewProjection2)                                                                                                                \
    F(T, MAT4, shadowViewProjection3)                                                                                                                \
    F(T, FLOAT4, shadowCascadeSplits)                                                                                                                \
    F(T, FLOAT4, shadowCascadeTexelSizes)                                                                                                            \
    F(T, FLOAT4, shadowCascadeDepthRanges)                                                                                                           \
    F(T, FLOAT4, shadowControl)                                                                                                                      \
    F(T, FLOAT4, shadowParams)                                                                                                                       \
    F(T, FLOAT4, shadowCameraForward)                                                                                                                \
    F(T, FLOAT4, clusterGrid)                                                                                                                        \
    F(T, FLOAT4, clusterProjection)                                                                                                                  \
    F(T, MAT4, clusterView)

// Bindings (0, 2..3) keep clustered light buffers in invariant Set 0 so Set 1 (0..31) has room for TransparentPass (29..31).
#define AURORA_SCENE_LIGHTING_PASS_RESOURCES(R)                                                                                                      \
    R(UNIFORM, SceneLightingParams, gSceneLighting, 1, 1, AURORA_SCENE_LIGHTING_PASS_FIELDS)                                                         \
    R(TEXTURE, TEXTURE2D_ARRAY, FLOAT, gShadowImage, 1, 2)                                                                                           \
    R(SAMPLER, REGULAR, gShadowSampler, 1, 3)                                                                                                        \
    R(STRUCTURED, FLOAT4, gSceneLights, 0, 2)                                                                                                        \
    R(STRUCTURED, FLOAT4, gLightClusters, 0, 3)

AURORA_SHADER_PASS(sky::aurora::shared, SceneLightingPass, AURORA_SCENE_LIGHTING_PASS_RESOURCES)

#undef AURORA_SCENE_LIGHTING_PASS_RESOURCES
#undef AURORA_SCENE_LIGHTING_PASS_FIELDS
