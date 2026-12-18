#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_FACADE_MATERIAL_BLOCK_FIELDS(F, A, T)                                                                                                 \
    F(T, FLOAT4, glassTint)                                                                                                                          \
    F(T, FLOAT4, mullionColor)                                                                                                                       \
    F(T, FLOAT4, layout)                                                                                                                             \
    F(T, FLOAT4, interior)                                                                                                                           \
    F(T, FLOAT4, surface)

#define AURORA_FACADE_MATERIAL_BLOCK_RESOURCES(R)                                                                                                    \
    R(UNIFORM, FacadeMaterialParams, gFacadeMaterial, 2, 0, AURORA_FACADE_MATERIAL_BLOCK_FIELDS)

AURORA_SHADER_PASS(sky::aurora::shared, FacadeMaterialBlock, AURORA_FACADE_MATERIAL_BLOCK_RESOURCES)

#undef AURORA_FACADE_MATERIAL_BLOCK_RESOURCES
#undef AURORA_FACADE_MATERIAL_BLOCK_FIELDS
