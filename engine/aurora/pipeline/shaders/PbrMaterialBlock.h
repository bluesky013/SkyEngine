#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_PBR_MATERIAL_BLOCK_FIELDS(F, A, T)                                                                                                    \
    F(T, FLOAT4, baseColorFactor)                                                                                                                    \
    F(T, FLOAT4, surfaceFactors)                                                                                                                     \
    F(T, FLOAT4, emissiveFactor)                                                                                                                     \
    F(T, FLOAT4, uvAndDetail)                                                                                                                        \
    F(T, FLOAT4, mapFlags)

#define AURORA_PBR_MATERIAL_BLOCK_RESOURCES(R)                                                                                                       \
    R(UNIFORM, PbrMaterialParams, gPbrMaterial, 2, 0, AURORA_PBR_MATERIAL_BLOCK_FIELDS)                                                              \
    R(TEXTURE, TEXTURE2D, FLOAT4, gBaseColorMap, 2, 1)                                                                                               \
    R(TEXTURE, TEXTURE2D, FLOAT4, gNormalMap, 2, 2)                                                                                                  \
    R(TEXTURE, TEXTURE2D, FLOAT4, gOrmMap, 2, 3)                                                                                                     \
    R(TEXTURE, TEXTURE2D, FLOAT4, gEmissiveMap, 2, 4)                                                                                                \
    R(SAMPLER, REGULAR, gPbrSampler, 2, 5)

AURORA_SHADER_PASS(sky::aurora::shared, PbrMaterialBlock, AURORA_PBR_MATERIAL_BLOCK_RESOURCES)

#undef AURORA_PBR_MATERIAL_BLOCK_RESOURCES
#undef AURORA_PBR_MATERIAL_BLOCK_FIELDS
