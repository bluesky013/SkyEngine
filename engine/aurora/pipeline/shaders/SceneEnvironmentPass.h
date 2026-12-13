#pragma once

#include <aurora/shader/SceneMediumLayout.h>
#include <aurora/shader/SharedShader.h>

#define AURORA_SCENE_ENVIRONMENT_PASS_FIELDS(F, A, T)                                                                                                \
    F(T, FLOAT4, environment)                                                                                                                        \
    A(T, FLOAT4, medium, ::sky::aurora::SCENE_MEDIUM_VECTOR_COUNT)

#define AURORA_SCENE_ENVIRONMENT_PASS_RESOURCES(R)                                                                                                   \
    R(UNIFORM, SceneEnvironmentParams, gSceneEnvironment, 1, 4, AURORA_SCENE_ENVIRONMENT_PASS_FIELDS)                                                \
    R(TEXTURE, TEXTURE2D, FLOAT4, gDiffuseIrradiance, 1, 5)                                                                                          \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSpecularEnvironment, 1, 6)                                                                                        \
    R(TEXTURE, TEXTURE2D, FLOAT4, gBrdfIntegration, 1, 7)                                                                                            \
    R(SAMPLER, REGULAR, gEnvironmentSampler, 1, 8)                                                                                                   \
    R(SAMPLER, REGULAR, gBrdfSampler, 1, 9)                                                                                                          \
    R(TEXTURE, TEXTURE2D, FLOAT4, gMediumTransmittance, 1, 10)                                                                                       \
    R(TEXTURE, TEXTURE2D, FLOAT4, gCloudOpticalDepth, 1, 11)

AURORA_SHADER_PASS(sky::aurora::shared, SceneEnvironmentPass, AURORA_SCENE_ENVIRONMENT_PASS_RESOURCES)

#undef AURORA_SCENE_ENVIRONMENT_PASS_RESOURCES
#undef AURORA_SCENE_ENVIRONMENT_PASS_FIELDS
