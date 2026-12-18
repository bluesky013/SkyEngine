#pragma once

#include <aurora/shader/SharedShader.h>

// exposure: x=exposureGain, y=invExposureGain, z=useTexelLoad (RGBA32F), w=anamorphicStrideTexels.
#define AURORA_BLOOM_PASS_FIELDS(F, A, T)                                                                                                            \
    F(T, FLOAT4, texelSize)                                                                                                                          \
    F(T, FLOAT4, curve)                                                                                                                              \
    F(T, FLOAT4, params)                                                                                                                             \
    F(T, FLOAT4, anamorphicTint)                                                                                                                     \
    F(T, FLOAT4, exposure)

#define AURORA_BLOOM_PASS_RESOURCES(R)                                                                                                               \
    R(UNIFORM, BloomParams, gBloom, 1, 0, AURORA_BLOOM_PASS_FIELDS)                                                                                  \
    R(TEXTURE, TEXTURE2D, FLOAT4, gBloomSource, 1, 1)                                                                                                \
    R(TEXTURE, TEXTURE2D, FLOAT4, gBloomSecondary, 1, 2)                                                                                             \
    R(SAMPLER, REGULAR, gBloomSampler, 1, 3)

AURORA_SHADER_PASS(sky::aurora::shared, BloomPass, AURORA_BLOOM_PASS_RESOURCES)

#undef AURORA_BLOOM_PASS_RESOURCES
#undef AURORA_BLOOM_PASS_FIELDS
