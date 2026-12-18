#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_SSR_PASS_FIELDS(F, A, T)                                                                                                              \
    F(T, MAT4, viewProjection)                                                                                                                       \
    F(T, MAT4, inverseViewProjection)                                                                                                                \
    F(T, FLOAT4, cameraPosition)                                                                                                                     \
    F(T, FLOAT4, viewport)                                                                                                                           \
    F(T, FLOAT4, tuning)

#define AURORA_SSR_PASS_RESOURCES(R)                                                                                                                 \
    R(UNIFORM, SsrParams, gSsr, 1, 0, AURORA_SSR_PASS_FIELDS)                                                                                        \
    R(TEXTURE, TEXTURE2D, FLOAT4, gSsrColor, 1, 1)                                                                                                   \
    R(TEXTURE, TEXTURE2D, FLOAT, gSsrHiZ, 1, 2)                                                                                                      \
    R(SAMPLER, REGULAR, gSsrSampler, 1, 3)

AURORA_SHADER_PASS(sky::aurora::shared, SsrPass, AURORA_SSR_PASS_RESOURCES)

#undef AURORA_SSR_PASS_RESOURCES
#undef AURORA_SSR_PASS_FIELDS
