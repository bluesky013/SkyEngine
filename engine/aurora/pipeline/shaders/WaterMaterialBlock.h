#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_WATER_MATERIAL_BLOCK_FIELDS(F, A, T)                                                                                                  \
    F(T, FLOAT4, shallowColor)                                                                                                                       \
    F(T, FLOAT4, deepColor)                                                                                                                          \
    F(T, FLOAT4, waveParams)                                                                                                                         \
    F(T, FLOAT4, surfaceParams)

#define AURORA_WATER_MATERIAL_BLOCK_RESOURCES(R)                                                                                                     \
    R(UNIFORM, WaterMaterialParams, gWaterMaterial, 2, 0, AURORA_WATER_MATERIAL_BLOCK_FIELDS)

AURORA_SHADER_PASS(sky::aurora::shared, WaterMaterialBlock, AURORA_WATER_MATERIAL_BLOCK_RESOURCES)

#undef AURORA_WATER_MATERIAL_BLOCK_RESOURCES
#undef AURORA_WATER_MATERIAL_BLOCK_FIELDS
