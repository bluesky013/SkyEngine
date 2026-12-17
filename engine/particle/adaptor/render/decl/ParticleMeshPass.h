#pragma once

#include <aurora/shader/SceneMediumLayout.h>
#include <aurora/shader/SharedShader.h>

#define AURORA_PARTICLE_MESH_FIELDS(F, A, T)                                                                                                         \
    F(T, MAT4, viewProjection)                                                                                                                       \
    F(T, MAT4, emitterToWorld)                                                                                                                       \
    F(T, FLOAT4, cameraRight)                                                                                                                        \
    F(T, FLOAT4, cameraUp)                                                                                                                           \
    F(T, FLOAT4, cameraPosition)                                                                                                                     \
    F(T, FLOAT4, medium)                                                                                                                             \
    F(T, FLOAT4, mediumColor)                                                                                                                        \
    F(T, FLOAT4, meshScaleEmissive)                                                                                                                  \
    F(T, FLOAT4, meshFlags)                                                                                                                          \
    F(T, FLOAT4, lightDir)                                                                                                                           \
    A(T, FLOAT4, volume, ::sky::aurora::SCENE_MEDIUM_VECTOR_COUNT)

#define AURORA_PARTICLE_MESH_RESOURCES(R)                                                                                                            \
    R(UNIFORM, ParticleMeshParams, gParticleMesh, 1, 0, AURORA_PARTICLE_MESH_FIELDS)                                                                 \
    R(TEXTURE, TEXTURE2D, FLOAT4, gMeshTexture, 1, 1)                                                                                                \
    R(SAMPLER, REGULAR, gMeshSampler, 1, 2)                                                                                                          \
    R(TEXTURE, TEXTURE2D, FLOAT4, gMeshTransmittance, 1, 3)                                                                                          \
    R(TEXTURE, TEXTURE2D, FLOAT4, gMeshCloudOpticalDepth, 1, 4)                                                                                      \
    R(TEXTURE, TEXTURE2D, FLOAT4, gMeshMultipleScattering, 1, 5)                                                                                     \
    R(TEXTURE, TEXTURE2D, FLOAT4, gMeshCloudScattering, 1, 6)                                                                                        \
    R(STRUCTURED, FLOAT4, gParticleStates, 1, 7)                                                                                                     \
    R(STRUCTURED, UINT, gAliveIndices, 1, 8)                                                                                                         \
    R(STRUCTURED, FLOAT4, gMeshVertices, 1, 9)

AURORA_SHADER_PASS(sky::particle::shared, ParticleMeshPass, AURORA_PARTICLE_MESH_RESOURCES)

#undef AURORA_PARTICLE_MESH_RESOURCES
#undef AURORA_PARTICLE_MESH_FIELDS
