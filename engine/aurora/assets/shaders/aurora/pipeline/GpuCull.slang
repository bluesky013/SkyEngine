#include <aurora/pipeline/GpuCullPass.slangh>

bool FrustumTestAabb(float3 bmin, float3 bmax)
{
    [unroll]
    for (uint i = 0; i < 6; ++i) {
        float4 plane = gGpuCull.frustumPlanes[i];
        float3 pVertex = float3(
            plane.x >= 0.0 ? bmax.x : bmin.x,
            plane.y >= 0.0 ? bmax.y : bmin.y,
            plane.z >= 0.0 ? bmax.z : bmin.z);
        if (dot(plane.xyz, pVertex) + plane.w < 0.0)
            return false;
    }
    return true;
}

bool HiZOcclusionTestAabb(float3 bmin, float3 bmax)
{
    if (gGpuCull.counts.y < 0.5)
        return true;

    bool reverseZ = gGpuCull.hiZInfo.w > 0.5;
    float2 minUv = float2(1.0, 1.0);
    float2 maxUv = float2(0.0, 0.0);
    float nearestDepth = reverseZ ? 0.0 : 1.0;

    [unroll]
    for (uint c = 0; c < 8; ++c) {
        float3 corner = float3(
            (c & 1u) != 0u ? bmax.x : bmin.x,
            (c & 2u) != 0u ? bmax.y : bmin.y,
            (c & 4u) != 0u ? bmax.z : bmin.z);
        float4 clip = mul(gGpuCull.viewProjection, float4(corner, 1.0));
        // Conservatively keep draws that cross or lie behind the camera plane.
        if (clip.w <= 1e-5)
            return true;
        float3 ndc = clip.xyz / clip.w;
        float2 uv = saturate(ndc.xy * float2(0.5, -0.5) + 0.5);
        minUv = min(minUv, uv);
        maxUv = max(maxUv, uv);
        float z = saturate(ndc.z);
        nearestDepth = reverseZ ? max(nearestDepth, z) : min(nearestDepth, z);
    }

    float2 hiZSize = max(gGpuCull.hiZInfo.xy, float2(1.0, 1.0));
    float2 rectPixels = (maxUv - minUv) * hiZSize;
    float maxDim = max(rectPixels.x, rectPixels.y);
    float maxMip = max(gGpuCull.hiZInfo.z - 1.0, 0.0);
    float mip = clamp(ceil(log2(max(maxDim, 1.0))), 0.0, maxMip);

    float d00 = gCullHiZ.SampleLevel(gCullSampler, float2(minUv.x, minUv.y), mip);
    float d10 = gCullHiZ.SampleLevel(gCullSampler, float2(maxUv.x, minUv.y), mip);
    float d01 = gCullHiZ.SampleLevel(gCullSampler, float2(minUv.x, maxUv.y), mip);
    float d11 = gCullHiZ.SampleLevel(gCullSampler, float2(maxUv.x, maxUv.y), mip);

    if (reverseZ) {
        float farthestOccluder = min(min(d00, d10), min(d01, d11));
        return nearestDepth >= farthestOccluder;
    } else {
        float farthestOccluder = max(max(d00, d10), max(d01, d11));
        return nearestDepth <= farthestOccluder;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    uint idx = dispatchThreadId.x;
    uint candidateCount = (uint)gGpuCull.counts.x;
    if (idx >= candidateCount)
        return;

    float3 bmin = gCullBounds[idx * 2u].xyz;
    float3 bmax = gCullBounds[idx * 2u + 1u].xyz;

    uint baseIn = idx * 5u;
    uint indexCount    = gCullInputs[baseIn + 0u];
    uint instanceCount = gCullInputs[baseIn + 1u];
    uint firstIndex    = gCullInputs[baseIn + 2u];
    uint vertexOffset  = gCullInputs[baseIn + 3u];
    uint firstInstance = gCullInputs[baseIn + 4u];

    bool visible = true;
    if (!FrustumTestAabb(bmin, bmax)) {
        visible = false;
        InterlockedAdd(gCullStats[1], 1u);
    } else if (!HiZOcclusionTestAabb(bmin, bmax)) {
        visible = false;
        InterlockedAdd(gCullStats[2], 1u);
    } else {
        InterlockedAdd(gCullStats[0], 1u);
    }

    gCullOutputs[baseIn + 0u] = indexCount;
    gCullOutputs[baseIn + 1u] = visible ? instanceCount : 0u;
    gCullOutputs[baseIn + 2u] = firstIndex;
    gCullOutputs[baseIn + 3u] = vertexOffset;
    gCullOutputs[baseIn + 4u] = firstInstance;
}
