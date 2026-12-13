//
// Created on 2026/12/06.
//

#pragma once
#include <aurora/shader/SharedShader.h>

#define AURORA_PREVIOUS_SKIN_RESOURCES(R) R(STRUCTURED, FLOAT4, gPreviousPalette, 3, 5)
AURORA_SHADER_PASS(sky::aurora::shared, PreviousSkin, AURORA_PREVIOUS_SKIN_RESOURCES)
#undef AURORA_PREVIOUS_SKIN_RESOURCES
