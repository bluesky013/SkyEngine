#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_GPU_CULL_PASS_FIELDS(F, A, T)                                                                                                         \
    F(T, MAT4, viewProjection)                                                                                                                       \
    A(T, FLOAT4, frustumPlanes, 6)                                                                                                                   \
    F(T, FLOAT4, hiZInfo)                                                                                                                            \
    F(T, FLOAT4, counts)

#define AURORA_GPU_CULL_PASS_RESOURCES(R)                                                                                                            \
    R(UNIFORM, GpuCullParams, gGpuCull, 1, 0, AURORA_GPU_CULL_PASS_FIELDS)                                                                           \
    R(STRUCTURED, FLOAT4, gCullBounds, 1, 1)                                                                                                         \
    R(STRUCTURED, UINT, gCullInputs, 1, 2)                                                                                                           \
    R(TEXTURE, TEXTURE2D, FLOAT, gCullHiZ, 1, 3)                                                                                                     \
    R(SAMPLER, REGULAR, gCullSampler, 1, 4)                                                                                                          \
    R(RW_STRUCTURED, UINT, gCullOutputs, 1, 5)                                                                                                       \
    R(RW_STRUCTURED, UINT, gCullStats, 1, 6)

AURORA_SHADER_PASS(sky::aurora::shared, GpuCullPass, AURORA_GPU_CULL_PASS_RESOURCES)

#undef AURORA_GPU_CULL_PASS_RESOURCES
#undef AURORA_GPU_CULL_PASS_FIELDS
