#include <aurora/pipeline/SceneDecalPass.slangh>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

float4 FSMain(float4 position : SV_Position) : SV_Target
{
    int2 pixel = int2(position.xy);
    float depth = gDecalSceneDepth.Load(int3(pixel, 0));
    bool reverseZ = gSceneDecal.control.x > 0.5;
    float skyDepth = reverseZ ? 0.0 : 1.0;
    if (abs(depth - skyDepth) < 1e-6)
        discard;

    float2 invViewport = 1.0 / max(gSceneDecal.control.yz, float2(1.0, 1.0));
    float2 uv = position.xy * invViewport;
    float2 ndcXY = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 worldH = mul(gSceneDecal.inverseViewProjection, float4(ndcXY, depth, 1.0));
    if (abs(worldH.w) <= 1e-6)
        discard;
    float3 worldPos = worldH.xyz / worldH.w;

    float3 localPos = mul(gSceneDecal.worldToDecal, float4(worldPos, 1.0)).xyz;
    float3 absLocal = abs(localPos);
    if (any(absLocal > 0.5))
        discard;

    // Smooth vertical fade near top/bottom of projection box to avoid hard projection cutoffs.
    float verticalFade = saturate((0.5 - absLocal.y) * 5.0);
    float patternMask = 1.0;
    uint pattern = (uint)gSceneDecal.control.w;
    if (pattern == 1u) {
        // Dashed road lane / crosswalk bar pattern along local Z.
        float stripe = frac((localPos.z + 0.5) * 4.0);
        patternMask = stripe < 0.55 ? 1.0 : 0.0;
    } else if (pattern == 2u) {
        // Soft radial stain / puddle falloff in local XZ.
        float r = length(localPos.xz) * 2.0;
        patternMask = saturate(1.0 - r * r);
    }

    float alpha = saturate(gSceneDecal.baseColor.a * gSceneDecal.surface.w) * verticalFade * patternMask;
    if (alpha <= 1e-4)
        discard;

    float3 color = gSceneDecal.baseColor.rgb * (1.0 + max(gSceneDecal.surface.z, 0.0));
    return float4(color, alpha);
}
