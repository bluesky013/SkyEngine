#include <aurora/pipeline/ShadowPass.slangh>
#include <aurora/pipeline/SceneBatch.slangh>

#if SKINNED
#include <aurora/materials/Skinning.slangh>
float4 VSMain(float3 position : POSITION, uint4 joints : JOINTS, float4 weights : WEIGHTS) : SV_Position
#elif INSTANCED
#include <aurora/materials/Instancing.slangh>
float4 VSMain(float3 position : POSITION, uint instanceId : SV_InstanceID) : SV_Position
#else
float4 VSMain(float3 position : POSITION) : SV_Position
#endif
{
#if SKINNED
    position = SkinPosition(position, joints, weights);
#endif
#if INSTANCED
    float4x4 drawWorld = mul(gSceneBatch.world, InstanceMatrix(instanceId));
#else
    float4x4 drawWorld = gSceneBatch.world;
#endif
    float4 clipPos = mul(gShadowPass.lightViewProjection, mul(drawWorld, float4(position, 1)));
    // Pancake casters behind the orthographic light near plane onto z=0 to avoid shadow holes.
    if (gShadowPass.shadowDepthParams.x > 0.5)
        clipPos.z = max(clipPos.z, 0.0);
    return clipPos;
}
void FSMain() {}
