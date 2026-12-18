#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_GLOBAL_BLOCK_FIELDS(F, A, T) F(T, FLOAT4, frameTime)

// Frame-global invariant Set 0 resources shared across scene passes (including NEAREST clamp sampler for D32 reads).
#define AURORA_GLOBAL_BLOCK_RESOURCES(R)                                                                                                             \
    R(UNIFORM, GlobalParams, gGlobal, 0, 0, AURORA_GLOBAL_BLOCK_FIELDS)                                                                              \
    R(SAMPLER, REGULAR, gPointClampSampler, 0, 1)

AURORA_SHADER_PASS(sky::aurora::shared, GlobalBlock, AURORA_GLOBAL_BLOCK_RESOURCES)

#undef AURORA_GLOBAL_BLOCK_RESOURCES
#undef AURORA_GLOBAL_BLOCK_FIELDS
