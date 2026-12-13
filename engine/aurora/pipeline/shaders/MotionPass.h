//
// Created on 2026/12/06.
//

#pragma once
#include <aurora/shader/SharedShader.h>

#define AURORA_MOTION_FIELDS(F, A, T)                                                                                                                \
    F(T, MAT4, rasterViewProjection)                                                                                                                 \
    F(T, MAT4, viewProjection)                                                                                                                       \
    F(T, MAT4, previousViewProjection)                                                                                                               \
    F(T, MAT4, previousView)
#define AURORA_MOTION_RESOURCES(R) R(UNIFORM, MotionParams, gMotionPass, 1, 0, AURORA_MOTION_FIELDS)
AURORA_SHADER_PASS(sky::aurora::shared, MotionPass, AURORA_MOTION_RESOURCES)
#undef AURORA_MOTION_RESOURCES
#undef AURORA_MOTION_FIELDS
