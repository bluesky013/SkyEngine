#pragma once

#include <aurora/shader/SceneMediumLayout.h>
#include <aurora/shader/SharedShader.h>

#define AURORA_PARTICLE_SPRITE_FIELDS(F, A, T)                                                                                                       \
    F(T, MAT4, viewProjection)                                                                                                                       \
    F(T, MAT4, emitterToWorld)                                                                                                                       \
    F(T, FLOAT4, cameraRight)                                                                                                                        \
    F(T, FLOAT4, cameraUp)                                                                                                                           \
    F(T, FLOAT4, cameraPosition)                                                                                                                     \
    F(T, FLOAT4, medium)                                                                                                                             \
    F(T, FLOAT4, mediumColor)                                                                                                                        \
    F(T, FLOAT4, spriteParams0)                                                                                                                      \
    F(T, FLOAT4, spriteParams1)                                                                                                                      \
    F(T, FLOAT4, subUvParams)                                                                                                                        \
    F(T, FLOAT4, facingAxis)                                                                                                                         \
    F(T, FLOAT4, softParams)                                                                                                                         \
    F(T, FLOAT4, projParams)                                                                                                                         \
    A(T, FLOAT4, volume, ::sky::aurora::SCENE_MEDIUM_VECTOR_COUNT)

#define AURORA_PARTICLE_SPRITE_RESOURCES(R)                                                                                                          \
    R(UNIFORM, ParticleSpriteParams, gParticleSprite, 1, 0, AURORA_PARTICLE_SPRITE_FIELDS)                                                           \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSpriteTexture, 1, 1)                                                                                              \
    R(SAMPLER, REGULAR, gSpriteSampler, 1, 2)                                                                                                        \
    R(TEXTURE, TEXTURE2D, FLOAT4, gParticleTransmittance, 1, 3)                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gParticleCloudOpticalDepth, 1, 4)                                                                                  \
    R(TEXTURE, TEXTURE2D, FLOAT4, gParticleMultipleScattering, 1, 5)                                                                                 \
    R(TEXTURE, TEXTURE2D, FLOAT4, gParticleCloudScattering, 1, 6)                                                                                    \
    R(STRUCTURED, FLOAT4, gParticleStates, 1, 7)                                                                                                     \
    R(STRUCTURED, UINT, gAliveIndices, 1, 8)                                                                                                         \
    R(TEXTURE, TEXTURE2D, FLOAT, gSceneDepth, 1, 9)                                                                                                  \
    R(SAMPLER, REGULAR, gDepthSampler, 1, 10)

AURORA_SHADER_PASS(sky::particle::shared, ParticleSpritePass, AURORA_PARTICLE_SPRITE_RESOURCES)

#undef AURORA_PARTICLE_SPRITE_RESOURCES
#undef AURORA_PARTICLE_SPRITE_FIELDS
