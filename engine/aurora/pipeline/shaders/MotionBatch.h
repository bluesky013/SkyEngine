//
// Created on 2026/12/06.
//

#pragma once
#include <aurora/shader/SharedShader.h>

#define AURORA_MOTION_BATCH_FIELDS(F, A, T)                                                                                                          \
    F(T, MAT4, previousWorld)                                                                                                                        \
    F(T, FLOAT4, valid)
#define AURORA_MOTION_BATCH_RESOURCES(R) R(UNIFORM, MotionBatchParams, gMotionBatch, 3, 4, AURORA_MOTION_BATCH_FIELDS)
AURORA_SHADER_PASS(sky::aurora::shared, MotionBatch, AURORA_MOTION_BATCH_RESOURCES)
#undef AURORA_MOTION_BATCH_RESOURCES
#undef AURORA_MOTION_BATCH_FIELDS
