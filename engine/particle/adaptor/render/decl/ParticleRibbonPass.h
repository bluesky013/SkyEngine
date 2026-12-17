#pragma once

#include <aurora/shader/SceneMediumLayout.h>
#include <aurora/shader/SharedShader.h>

#define AURORA_PARTICLE_RIBBON_FIELDS(F, A, T)                                                                                                       \
    F(T, MAT4, viewProjection)                                                                                                                       \
    F(T, FLOAT4, cameraRight)                                                                                                                        \
    F(T, FLOAT4, cameraUp)                                                                                                                           \
    F(T, FLOAT4, cameraPosition)                                                                                                                     \
    F(T, FLOAT4, medium)                                                                                                                             \
    F(T, FLOAT4, mediumColor)                                                                                                                        \
    F(T, FLOAT4, ribbonParams)                                                                                                                       \
    A(T, FLOAT4, volume, ::sky::aurora::SCENE_MEDIUM_VECTOR_COUNT)

#define AURORA_PARTICLE_RIBBON_RESOURCES(R)                                                                                                          \
    R(UNIFORM, ParticleRibbonParams, gParticleRibbon, 1, 0, AURORA_PARTICLE_RIBBON_FIELDS)                                                           \
    R(TEXTURE, TEXTURE2D, FLOAT4, gRibbonTexture, 1, 1)                                                                                              \
    R(SAMPLER, REGULAR, gRibbonSampler, 1, 2)                                                                                                        \
    R(TEXTURE, TEXTURE2D, FLOAT4, gRibbonTransmittance, 1, 3)                                                                                        \
    R(TEXTURE, TEXTURE2D, FLOAT4, gRibbonCloudOpticalDepth, 1, 4)                                                                                    \
    R(TEXTURE, TEXTURE2D, FLOAT4, gRibbonMultipleScattering, 1, 5)                                                                                   \
    R(TEXTURE, TEXTURE2D, FLOAT4, gRibbonCloudScattering, 1, 6)                                                                                      \
    R(STRUCTURED, FLOAT4, gRibbonSegments, 1, 7)

AURORA_SHADER_PASS(sky::particle::shared, ParticleRibbonPass, AURORA_PARTICLE_RIBBON_RESOURCES)

#undef AURORA_PARTICLE_RIBBON_RESOURCES
#undef AURORA_PARTICLE_RIBBON_FIELDS
