#include <aurora/pipeline/SceneCopyPass.slangh>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

float4 FSMain(float4 position : SV_Position) : SV_Target
{
    float4 src = gSceneCopySource.Load(int3(int2(position.xy), 0));
    float3 rgb = max(select(isfinite(src.rgb), src.rgb, float3(0.0, 0.0, 0.0)), 0.0);
    float  cap = gSceneCopy.copyParams.x;
    if (cap > 0.0) {
        rgb = min(rgb, float3(cap, cap, cap));
    }
    float a = isfinite(src.a) ? saturate(src.a) : 1.0;
    return float4(rgb, a);
}
