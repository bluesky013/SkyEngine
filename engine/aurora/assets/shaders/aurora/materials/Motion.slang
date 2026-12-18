#include <aurora/pipeline/MotionPass.slangh>
#include <aurora/pipeline/MotionBatch.slangh>
#include <aurora/pipeline/PreviousSkin.slangh>
#include <aurora/pipeline/SceneBatch.slangh>
#include <aurora/pipeline/MaterialBlock.slangh>
#if SKINNED
#include <aurora/materials/Skinning.slangh>
#endif
#if INSTANCED
#include <aurora/materials/Instancing.slangh>
#endif

struct MotionVertex {
    float4 position : SV_Position;
    float4 current : TEXCOORD0;
    float4 previous : TEXCOORD1;
    float previousDepth : TEXCOORD2;
};

#if SKINNED
MotionVertex VSMain(float3 position : POSITION, uint4 joints : JOINTS, float4 weights : WEIGHTS)
#elif INSTANCED
MotionVertex VSMain(float3 position : POSITION, uint instanceId : SV_InstanceID)
#else
MotionVertex VSMain(float3 position : POSITION)
#endif
{
    float3 previous = position;
#if SKINNED
    previous = 0;
    for (uint i = 0; i < 4; ++i) {
        uint base = joints[i] * 8;
        float4x4 matrix = transpose(float4x4(gPreviousPalette[base], gPreviousPalette[base+1],
                                            gPreviousPalette[base+2], gPreviousPalette[base+3]));
        previous += mul(matrix, float4(position, 1)).xyz * weights[i];
    }
    position = SkinPosition(position, joints, weights);
#endif
#if INSTANCED
    float4x4 instanceTransform = InstanceMatrix(instanceId);
    float4 world = mul(gSceneBatch.world, mul(instanceTransform, float4(position, 1)));
    float4 oldWorld = mul(gMotionBatch.previousWorld, mul(instanceTransform, float4(previous, 1)));
#else
    float4 world = mul(gSceneBatch.world, float4(position, 1));
    float4 oldWorld = mul(gMotionBatch.previousWorld, float4(previous, 1));
#endif
    MotionVertex result;
    result.position = mul(gMotionPass.rasterViewProjection, world);
    result.current = mul(gMotionPass.viewProjection, world);
    result.previous = mul(gMotionPass.previousViewProjection, oldWorld);
    // Preserve signed depth while interpolating triangles across the previous camera plane.
    result.previousDepth = mul(gMotionPass.previousView, oldWorld).z;
    return result;
}

float4 FSMain(MotionVertex input) : SV_Target
{
    if (gMotionBatch.valid.x == 0 || input.current.w <= 0 || input.previous.w <= 0 ||
        input.previous.z < 0 || input.previous.z > input.previous.w ||
        !all(isfinite(input.current)) || !all(isfinite(input.previous)) || !isfinite(input.previousDepth)) return 0;
    float2 current = input.current.xy / input.current.w * float2(.5, -.5) + .5;
    float2 previous = input.previous.xy / input.previous.w * float2(.5, -.5) + .5;
    return float4(previous-current, abs(input.previousDepth), 1);
}
