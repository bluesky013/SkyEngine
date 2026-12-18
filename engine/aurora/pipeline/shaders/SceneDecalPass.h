#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_SCENE_DECAL_PASS_FIELDS(F, A, T)                                                                                                      \
    F(T, MAT4, inverseViewProjection)                                                                                                                \
    F(T, MAT4, worldToDecal)                                                                                                                         \
    F(T, FLOAT4, baseColor)                                                                                                                          \
    F(T, FLOAT4, surface)                                                                                                                            \
    F(T, FLOAT4, control)

#define AURORA_SCENE_DECAL_PASS_RESOURCES(R)                                                                                                         \
    R(UNIFORM, SceneDecalParams, gSceneDecal, 1, 0, AURORA_SCENE_DECAL_PASS_FIELDS)                                                                  \
    R(TEXTURE, TEXTURE2D, FLOAT, gDecalSceneDepth, 1, 1)

AURORA_SHADER_PASS(sky::aurora::shared, SceneDecalPass, AURORA_SCENE_DECAL_PASS_RESOURCES)

#undef AURORA_SCENE_DECAL_PASS_RESOURCES
#undef AURORA_SCENE_DECAL_PASS_FIELDS
