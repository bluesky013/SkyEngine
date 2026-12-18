#pragma once

#include <aurora/shader/SharedShader.h>

#define AURORA_INSTANCE_BATCH_RESOURCES(R) R(STRUCTURED, FLOAT4, gInstanceTransforms, 3, 2)

AURORA_SHADER_PASS(sky::aurora::shared, InstanceBatch, AURORA_INSTANCE_BATCH_RESOURCES)

#undef AURORA_INSTANCE_BATCH_RESOURCES
