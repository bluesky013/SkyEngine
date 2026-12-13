// Created on 2026/11/10.
#ifndef AURORA_HEIGHT_FOG
#define AURORA_HEIGHT_FOG
struct HeightFogParameters {
    float extinction;
    float baseHeight;
    float inverseScaleHeight;
    float maxDistance;
};
HeightFogParameters DecodeHeightFogParameters(float4 packed)
{
    HeightFogParameters result;
    result.extinction         = packed.x;
    result.baseHeight         = packed.y;
    result.inverseScaleHeight = packed.z;
    result.maxDistance        = packed.w;
    return result;
}
float HeightFogMean(float x)
{
    return x < 0.001 ? 1.0 - x * 0.5 + x * x / 6.0 : (1.0 - exp(-x)) / x;
}
float HeightFogExtinctionAtHeight(HeightFogParameters medium, float height)
{
    if (medium.extinction <= 0.0)
        return 0.0;
    return exp(min(log(medium.extinction) - (height - medium.baseHeight) * medium.inverseScaleHeight, log(1.e10)));
}
// Log-domain evaluation keeps downward rays finite without flattening density below the base.
float HeightFogOpticalDepthAlongRay(HeightFogParameters medium, float originHeight, float directionY, float rayLength)
{
    float distance = min(rayLength, medium.maxDistance);
    if (medium.extinction <= 0.0 || distance <= 0.0)
        return 0.0;
    float startHeight = originHeight - medium.baseHeight;
    float endHeight   = startHeight + directionY * distance;
    float low         = min(startHeight, endHeight);
    float high        = max(startHeight, endHeight);
    float dh          = high - low;
    float logOptical  = log(medium.extinction) + log(distance) - low * medium.inverseScaleHeight + log(HeightFogMean(dh * medium.inverseScaleHeight));
    return exp(min(log(80.0), logOptical));
}
float HeightFogOpticalDepth(HeightFogParameters medium, float3 origin, float3 point)
{
    float3 ray       = point - origin;
    float  rayLength = length(ray);
    return HeightFogOpticalDepthAlongRay(medium, origin.y, ray.y / max(rayLength, 1e-10), rayLength);
}
float HeightFogTransmittance(HeightFogParameters medium, float3 origin, float3 point)
{
    return exp(-HeightFogOpticalDepth(medium, origin, point));
}
#endif
