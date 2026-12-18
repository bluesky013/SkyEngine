#ifndef AURORA_SHADOW_SAMPLING
#define AURORA_SHADOW_SAMPLING

// UE-aligned Whole-Scene Directional CSM sampling:
//   * Linear view-space depth cascade selection with smooth cascade transition blending
//   * World-space texel-scaled normal-offset bias + slope-scaled NDC depth bias
//   * 9-tap Interleaved Gradient Noise (IGN) rotated Vogel-disk PCF with 2x2 bilinear GatherRed (36 taps/px)
//   * Smooth far-distance shadow fade-out

static const float SHADOW_TWO_PI = 6.28318530717958647692;
static const float SHADOW_GOLDEN_ANGLE = 2.39996322972865332223;

float ShadowInterleavedGradientNoise(float2 screenPos)
{
    return frac(52.9829189 * frac(dot(screenPos, float2(0.06711056, 0.00583715))));
}

float4x4 ShadowCascadeMatrix(uint cascade)
{
    if (cascade == 0u)
        return gSceneLighting.shadowViewProjection0;
    if (cascade == 1u)
        return gSceneLighting.shadowViewProjection1;
    if (cascade == 2u)
        return gSceneLighting.shadowViewProjection2;
    return gSceneLighting.shadowViewProjection3;
}

float ShadowCascadeSplit(uint cascade)
{
    if (cascade == 0u)
        return gSceneLighting.shadowCascadeSplits.x;
    if (cascade == 1u)
        return gSceneLighting.shadowCascadeSplits.y;
    if (cascade == 2u)
        return gSceneLighting.shadowCascadeSplits.z;
    return gSceneLighting.shadowCascadeSplits.w;
}

float ShadowCascadeTexelSize(uint cascade)
{
    if (cascade == 0u)
        return gSceneLighting.shadowCascadeTexelSizes.x;
    if (cascade == 1u)
        return gSceneLighting.shadowCascadeTexelSizes.y;
    if (cascade == 2u)
        return gSceneLighting.shadowCascadeTexelSizes.z;
    return gSceneLighting.shadowCascadeTexelSizes.w;
}

float ShadowCascadeDepthRange(uint cascade)
{
    if (cascade == 0u)
        return gSceneLighting.shadowCascadeDepthRanges.x;
    if (cascade == 1u)
        return gSceneLighting.shadowCascadeDepthRanges.y;
    if (cascade == 2u)
        return gSceneLighting.shadowCascadeDepthRanges.z;
    return gSceneLighting.shadowCascadeDepthRanges.w;
}

// Hardware-exact 2x2 bilinear depth compare using a single GatherRed fetch.
float SampleShadowBilinearPcf(float2 uv, uint cascade, float receiverDepth, float2 dimensions, float2 invDimensions)
{
    float2 texelPos = uv * dimensions - 0.5;
    float2 f = frac(texelPos);
    // Snap gather center strictly inside the 2x2 texel quad to avoid GPU sub-texel rounding seams.
    float2 gatherUv = (floor(texelPos) + 1.0) * invDimensions;
    gatherUv = clamp(gatherUv, invDimensions * 0.5, 1.0 - invDimensions * 0.5);
    float4 depths = gShadowImage.GatherRed(gShadowSampler, float3(gatherUv, float(cascade)));
    // GatherRed order: w=(0,0), z=(1,0), y=(1,1), x=(0,1).
    float4 cmp = float4(
        receiverDepth <= depths.x ? 1.0 : 0.0,
        receiverDepth <= depths.y ? 1.0 : 0.0,
        receiverDepth <= depths.z ? 1.0 : 0.0,
        receiverDepth <= depths.w ? 1.0 : 0.0);
    float top = lerp(cmp.w, cmp.z, f.x);
    float bot = lerp(cmp.x, cmp.y, f.x);
    return lerp(top, bot, f.y);
}

float SampleShadowCascade(float3 worldPosition,
                          float3 geometricNormal,
                          float3 toLight,
                          float2 screenPos,
                          uint   cascade,
                          float2 dimensions,
                          float2 invDimensions)
{
    float texelSize = max(ShadowCascadeTexelSize(cascade), 1e-4);
    float depthRange = max(ShadowCascadeDepthRange(cascade), 0.1);

    float NoL = saturate(dot(geometricNormal, toLight));
    float sinTheta = sqrt(saturate(1.0 - NoL * NoL));

    // World-space normal offset scales directly with cascade texel size (eliminates acne without Peter-Panning).
    float normalOffsetMeters = gSceneLighting.shadowControl.w * texelSize * (0.25 + 0.75 * sinTheta);
    float3 biasedWorldPos = worldPosition + geometricNormal * normalOffsetMeters;

    float4 projected = mul(ShadowCascadeMatrix(cascade), float4(biasedWorldPos, 1.0));
    float3 p = projected.xyz / projected.w;
    float2 uv = p.xy * float2(0.5, gSceneLighting.shadowControl.z * 0.5) + 0.5;
    if (any(uv <= 0.0) || any(uv >= 1.0) || p.z <= 0.0 || p.z >= 1.0)
        return 1.0;

    // Constant + slope-scaled depth bias in world meters converted cleanly to cascade NDC depth.
    float slopeFactor = min(sinTheta / max(NoL, 0.12), 4.0);
    float depthBiasMeters = (gSceneLighting.shadowControl.y + gSceneLighting.shadowParams.x * slopeFactor) * texelSize;
    float receiverDepth = p.z - (depthBiasMeters / depthRange);

    // 9-tap Vogel disk rotated by per-pixel Interleaved Gradient Noise; each tap does 2x2 bilinear PCF (36 total).
    float angleOffset = ShadowInterleavedGradientNoise(screenPos) * SHADOW_TWO_PI;
    // Slightly tighter filter footprint in far cascades avoids light/shadow bleeding on distant thin walls.
    float filterRadiusTexels = lerp(1.85, 1.15, float(cascade) / 3.0);
    float2 filterRadiusUv = filterRadiusTexels * invDimensions;

    float visibility = 0.0;
    [unroll]
    for (int i = 0; i < 9; ++i) {
        float r = sqrt((float(i) + 0.5) / 9.0);
        float theta = float(i) * SHADOW_GOLDEN_ANGLE + angleOffset;
        float2 offset = float2(cos(theta), sin(theta)) * (r * filterRadiusUv);
        float2 sampleUv = clamp(uv + offset, invDimensions * 0.5, 1.0 - invDimensions * 0.5);
        visibility += SampleShadowBilinearPcf(sampleUv, cascade, receiverDepth, dimensions, invDimensions);
    }
    return visibility * (1.0 / 9.0);
}

float SampleDirectionalShadow(float3 worldPosition,
                              float3 geometricNormal,
                              float3 toLight,
                              float2 screenPos,
                              float  receiveShadowFlag)
{
    if (receiveShadowFlag < 0.5 || gSceneLighting.shadowControl.x < 0.5)
        return 1.0;

    float3 camPos = gOpaquePass.cameraPosition.xyz;
    float3 camFwd = gSceneLighting.shadowCameraForward.xyz;
    float  maxDist = gSceneLighting.shadowCameraForward.w;
    float  viewDepth = dot(worldPosition - camPos, camFwd);
    if (viewDepth <= 0.0 || viewDepth >= maxDist)
        return 1.0;

    uint cascadeCount = clamp((uint)(gSceneLighting.shadowParams.w + 0.5), 1u, 4u);
    uint cascade = cascadeCount - 1u;
    for (uint c = 0u; c + 1u < cascadeCount; ++c) {
        if (viewDepth <= ShadowCascadeSplit(c)) {
            cascade = c;
            break;
        }
    }

    uint width, height, layers;
    gShadowImage.GetDimensions(width, height, layers);
    float2 dimensions = max(float2(width, height), float2(1.0, 1.0));
    float2 invDimensions = 1.0 / dimensions;

    float visibility = SampleShadowCascade(worldPosition, geometricNormal, toLight, screenPos, cascade, dimensions, invDimensions);

    // Smooth cascade transition blending across the last transitionFraction of each cascade (UE CascadeTransitionFraction).
    float transitionFraction = saturate(gSceneLighting.shadowParams.y);
    if (cascade + 1u < cascadeCount && transitionFraction > 1e-4) {
        float splitFar = ShadowCascadeSplit(cascade);
        float splitNear = (cascade == 0u) ? 0.0 : ShadowCascadeSplit(cascade - 1u);
        float bandWidth = max((splitFar - splitNear) * transitionFraction, splitFar * transitionFraction * 0.5);
        float bandStart = max(splitNear, splitFar - bandWidth);
        if (viewDepth > bandStart) {
            float blend = smoothstep(bandStart, splitFar, viewDepth);
            float nextVis = SampleShadowCascade(worldPosition, geometricNormal, toLight, screenPos, cascade + 1u, dimensions, invDimensions);
            visibility = lerp(visibility, nextVis, blend);
        }
    }

    // Smooth far-distance shadow fade so shadows never cut off abruptly at maxShadowDistance.
    float fadeFraction = saturate(gSceneLighting.shadowParams.z);
    if (fadeFraction > 1e-4) {
        float fadeStart = maxDist * (1.0 - fadeFraction);
        if (viewDepth > fadeStart) {
            float fadeT = smoothstep(fadeStart, maxDist, viewDepth);
            visibility = lerp(visibility, 1.0, fadeT);
        }
    }

    return visibility;
}

#endif
