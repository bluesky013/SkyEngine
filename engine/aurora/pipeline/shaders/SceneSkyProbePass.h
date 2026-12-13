//
// Created on 2026/11/14.
//
#pragma once

#include <aurora/shader/SceneMediumLayout.h>
#include <aurora/shader/SharedShader.h>

#define AURORA_SCENE_SKY_PROBE_FIELDS(F, A, T)                                                                                                       \
    F(T, FLOAT4, camera)                                                                                                                             \
    F(T, FLOAT4, display)                                                                                                                            \
    A(T, FLOAT4, medium, ::sky::aurora::SCENE_MEDIUM_VECTOR_COUNT)

#define AURORA_SCENE_SKY_PROBE_RESOURCES(R)                                                                                                          \
    R(UNIFORM, SceneSkyProbeParams, gSkyProbe, 1, 0, AURORA_SCENE_SKY_PROBE_FIELDS)                                                                  \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSkyRadiance, 1, 1)                                                                                                \
    R(SAMPLER, REGULAR, gSkySampler, 1, 2)                                                                                                           \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSkyTransmittance, 1, 3)                                                                                           \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSkyCloudOpticalDepth, 1, 4)                                                                                       \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSkyMultipleScattering, 1, 5)                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSkyCloudScattering, 1, 6)

AURORA_SHADER_PASS(sky::aurora::shared, SceneSkyProbePass, AURORA_SCENE_SKY_PROBE_RESOURCES)

#undef AURORA_SCENE_SKY_PROBE_RESOURCES
#undef AURORA_SCENE_SKY_PROBE_FIELDS
