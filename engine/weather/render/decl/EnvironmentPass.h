//
// Created on 2026/11/10.
//
#pragma once

#include <aurora/shader/SceneMediumLayout.h>
#include <aurora/shader/SharedShader.h>

#define WEATHER_ENVIRONMENT_FIELDS(F, A, T)                                                                                                          \
    F(T, MAT4, inverseViewProjection)                                                                                                                \
    F(T, FLOAT4, depthPolicy)                                                                                                                        \
    F(T, FLOAT4, camera)                                                                                                                             \
    F(T, FLOAT4, display)                                                                                                                            \
    F(T, FLOAT4, reconstruction)                                                                                                                     \
    F(T, FLOAT4, reconstructionPolicy)                                                                                                               \
    F(T, FLOAT4, horizon)                                                                                                                            \
    F(T, FLOAT4, zenith)                                                                                                                             \
    F(T, FLOAT4, ground)                                                                                                                             \
    F(T, FLOAT4, medium)                                                                                                                             \
    F(T, FLOAT4, mediumColor)                                                                                                                        \
    F(T, FLOAT4, cloudColor) F(T, FLOAT4, cloud) F(T, FLOAT4, cloudOffset) A(T, FLOAT4, volume, ::sky::aurora::SCENE_MEDIUM_VECTOR_COUNT)
#define WEATHER_ENVIRONMENT_RESOURCES(R)                                                                                                             \
    R(UNIFORM, EnvironmentParams, gEnvironment, 1, 0, WEATHER_ENVIRONMENT_FIELDS)                                                                    \
    R(TEXTURE, TEXTURE2D, FLOAT, gSceneDepth, 1, 1)                                                                                                  \
    R(TEXTURE, TEXTURE2D, FLOAT4, gAtmosphereTransmittance, 1, 2)                                                                                    \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVolumeTransmittance, 1, 3)                                                                                        \
    R(TEXTURE, TEXTURE2D, FLOAT4, gVolumeScattering, 1, 4)                                                                                           \
    R(TEXTURE, TEXTURE2D, FLOAT4, gEnvironmentCloudOpticalDepth, 1, 5)                                                                               \
    R(TEXTURE, TEXTURE2D, FLOAT4, gAtmosphereMultipleScattering, 1, 6)                                                                               \
    R(TEXTURE, TEXTURE2D, FLOAT4, gCloudScattering, 1, 7)
AURORA_SHADER_PASS(sky::weather::shared, EnvironmentPass, WEATHER_ENVIRONMENT_RESOURCES)
#undef WEATHER_ENVIRONMENT_RESOURCES
#undef WEATHER_ENVIRONMENT_FIELDS
