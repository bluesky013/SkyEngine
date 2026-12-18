#pragma once

#include <aurora/shader/SharedShader.h>

// copyParams.x: max finite clamp (>0 clamps RGBA32F inputs safely for RGBA16F refraction targets).
#define AURORA_SCENE_COPY_PASS_FIELDS(F, A, T) F(T, FLOAT4, copyParams)

#define AURORA_SCENE_COPY_PASS_RESOURCES(R)                                                                                                          \
    R(UNIFORM, SceneCopyParams, gSceneCopy, 1, 0, AURORA_SCENE_COPY_PASS_FIELDS)                                                                     \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSceneCopySource, 1, 1)

AURORA_SHADER_PASS(sky::aurora::shared, SceneCopyPass, AURORA_SCENE_COPY_PASS_RESOURCES)

#undef AURORA_SCENE_COPY_PASS_RESOURCES
#undef AURORA_SCENE_COPY_PASS_FIELDS
