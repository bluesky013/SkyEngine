#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_HIZ_PASS_FIELDS(F, A, T)                                                                                                              \
    F(T, FLOAT4, sourceExtent)                                                                                                                       \
    F(T, FLOAT4, control)

#define AURORA_HIZ_PASS_RESOURCES(R)                                                                                                                 \
    R(UNIFORM, HiZParams, gHiZ, 1, 0, AURORA_HIZ_PASS_FIELDS)                                                                                        \
    R(TEXTURE, TEXTURE2D, FLOAT, gHiZSource, 1, 1)                                                                                                   \
    R(TEXTURE, RW_TEXTURE2D, FLOAT, gHiZDest, 1, 2)

AURORA_SHADER_PASS(sky::aurora::shared, HiZPass, AURORA_HIZ_PASS_RESOURCES)

#undef AURORA_HIZ_PASS_RESOURCES
#undef AURORA_HIZ_PASS_FIELDS
