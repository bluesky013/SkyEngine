#include <aurora/pipeline/SsrPass.slangh>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

float3 ReconstructWorldPos(float2 uv, float depth)
{
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 h = mul(gSsr.inverseViewProjection, float4(ndc, depth, 1.0));
    return h.xyz / max(abs(h.w), 1e-5);
}

float4 FSSsr(float4 position : SV_Position) : SV_Target
{
    float2 viewport = max(gSsr.viewport.xy, float2(1.0, 1.0));
    int2 pixel = int2(position.xy);
    int2 maxPx = int2(viewport - 1.0);
    float2 uv = (position.xy) / viewport;
    float4 baseColor = gSsrColor.Load(int3(clamp(pixel, int2(0, 0), maxPx), 0));

    float depth = gSsrHiZ.SampleLevel(gSsrSampler, uv, 0.0);
    bool reverseZ = gSsr.cameraPosition.w > 0.5;
    float skyDepth = reverseZ ? 0.0 : 1.0;
    if (abs(depth - skyDepth) < 1e-6)
        return baseColor;

    float3 worldPos = ReconstructWorldPos(uv, depth);
    float2 texel = 1.0 / viewport;
    float depthR = gSsrHiZ.SampleLevel(gSsrSampler, saturate(uv + float2(texel.x, 0.0)), 0.0);
    float depthD = gSsrHiZ.SampleLevel(gSsrSampler, saturate(uv + float2(0.0, texel.y)), 0.0);
    float3 worldR = ReconstructWorldPos(saturate(uv + float2(texel.x, 0.0)), depthR);
    float3 worldD = ReconstructWorldPos(saturate(uv + float2(0.0, texel.y)), depthD);

    float3 dX = worldR - worldPos;
    float3 dY = worldD - worldPos;
    float3 nCross = cross(dX, dY);
    if (dot(nCross, nCross) < 1e-10)
        return baseColor;
    float3 N = normalize(nCross);
    float3 eye = normalize(gSsr.cameraPosition.xyz - worldPos);
    if (dot(N, eye) < 0.0)
        N = -N;

    float3 reflDir = reflect(-eye, N);
    float maxDist = max(gSsr.tuning.x, 1.0);
    float thickness = max(gSsr.tuning.y, 0.01);
    float intensity = saturate(gSsr.tuning.z);
    uint maxSteps = clamp((uint)gSsr.viewport.w, 4u, 64u);
    float maxMip = max(gSsr.viewport.z - 1.0, 0.0);

    float4 clipStart = mul(gSsr.viewProjection, float4(worldPos + N * 0.05, 1.0));
    float4 clipEnd = mul(gSsr.viewProjection, float4(worldPos + N * 0.05 + reflDir * maxDist, 1.0));
    if (clipStart.w <= 1e-5 || clipEnd.w <= 1e-5)
        return baseColor;

    float3 ndcStart = clipStart.xyz / clipStart.w;
    float3 ndcEnd = clipEnd.xyz / clipEnd.w;
    float3 rayStart = float3(ndcStart.x * 0.5 + 0.5, -ndcStart.y * 0.5 + 0.5, ndcStart.z);
    float3 rayEnd   = float3(ndcEnd.x * 0.5 + 0.5, -ndcEnd.y * 0.5 + 0.5, ndcEnd.z);
    float3 rayDelta = rayEnd - rayStart;

    bool hit = false;
    float2 hitUv = uv;
    float hitT = 1.0;
    float mip = min(2.0, maxMip);
    float t = 1.0 / float(maxSteps);

    for (uint stepIdx = 0; stepIdx < maxSteps; ++stepIdx) {
        if (t > 1.0)
            break;
        float3 sampleP = rayStart + rayDelta * t;
        if (any(sampleP.xy < 0.0) || any(sampleP.xy > 1.0) || sampleP.z < 0.0 || sampleP.z > 1.0)
            break;

        float hiZDepth = gSsrHiZ.SampleLevel(gSsrSampler, sampleP.xy, mip);
        bool behind = reverseZ ? (sampleP.z < hiZDepth) : (sampleP.z > hiZDepth);
        if (behind) {
            if (mip <= 0.5) {
                float depthDelta = abs(hiZDepth - sampleP.z);
                if (depthDelta <= thickness * 0.02 + 0.002 && abs(hiZDepth - skyDepth) > 1e-5) {
                    hit = true;
                    hitUv = sampleP.xy;
                    hitT = t;
                    break;
                }
                t += 1.0 / float(maxSteps);
            } else {
                mip = max(mip - 1.0, 0.0);
            }
        } else {
            t += exp2(mip) / float(maxSteps);
            mip = min(mip + 0.5, maxMip);
        }
    }

    if (!hit)
        return baseColor;

    float3 reflColor = gSsrColor.SampleLevel(gSsrSampler, hitUv, 0.0).rgb;
    float NoV = saturate(dot(N, eye));
    float fresnel = 0.04 + 0.96 * pow(1.0 - NoV, 5.0);
    float2 edgeDist = min(hitUv, 1.0 - hitUv);
    float edgeFade = saturate(min(edgeDist.x, edgeDist.y) * 8.0);
    float distFade = saturate(1.0 - hitT);
    float weight = saturate(fresnel * edgeFade * distFade * intensity);
    return float4(lerp(baseColor.rgb, reflColor, weight), baseColor.a);
}
