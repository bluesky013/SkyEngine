#ifndef AURORA_SURFACE_LIGHTING
#define AURORA_SURFACE_LIGHTING

static const float SURFACE_PI = 3.14159265358979323846;
static const float SURFACE_MIN_ROUGHNESS = 0.045;
static const float SURFACE_MIN_GGX_ALPHA = 0.002025;
// Cosine-weighted hemispherical mean of the dielectric incident transmission.
static const float SURFACE_DIFFUSE_AVERAGE_TRANSMISSION = 0.9142857142857143;

float3 SurfaceFresnel(float cosine, float3 f0)
{
    float x = 1.0 - saturate(cosine);
    float x2 = x * x;
    return f0 + (1.0 - f0) * (x2 * x2 * x);
}

float SurfaceDiffuseTransmission(float cosine)
{
    return 1.0 - SurfaceFresnel(cosine, float3(0.04)).x;
}

float SurfaceGgxDistribution(float NoH, float alpha)
{
    float alpha2 = alpha * alpha;
    float denominator = (NoH * alpha2 - NoH) * NoH + 1.0;
    return alpha2 / (SURFACE_PI * denominator * denominator);
}

float SurfaceGgxVisibility(float NoV, float NoL, float alpha)
{
    float alpha2 = alpha * alpha;
    return 0.5 / max(NoL * sqrt(NoV * NoV * (1.0 - alpha2) + alpha2)
        + NoV * sqrt(NoL * NoL * (1.0 - alpha2) + alpha2), 1e-8);
}

float3 SurfaceDirectBrdf(float3 normal, float3 eye, float3 light, float3 baseColor, float roughness, float metallic)
{
    float NoV = saturate(dot(normal, eye));
    float NoL = saturate(dot(normal, light));
    if (NoV <= 0.0 || NoL <= 0.0)
        return 0.0;
    float3 sum = eye + light;
    float3 halfVector = sum * rsqrt(max(dot(sum, sum), 1e-8));
    float NoH = saturate(dot(normal, halfVector));
    float VoH = saturate(dot(eye, halfVector));
    // A finite minimum lobe prevents singular delta highlights in the raster path.
    float alpha = max(roughness * roughness, SURFACE_MIN_GGX_ALPHA);
    float distribution = SurfaceGgxDistribution(NoH, alpha);
    float visibility = SurfaceGgxVisibility(NoV, NoL, alpha);
    float3 f0 = lerp(float3(0.04), baseColor, metallic);
    float3 fresnel = SurfaceFresnel(VoH, f0);
    float3 diffuse = baseColor * ((1.0 - metallic) / SURFACE_PI)
        * SurfaceDiffuseTransmission(NoV) * SurfaceDiffuseTransmission(NoL);
    return diffuse + distribution * visibility * fresnel;
}

float SurfacePunctualAttenuation(float distanceSquared, float range)
{
    if (range <= 0.0)
        return 0.0;
    float ratio = distanceSquared / (range * range);
    float window = saturate(1.0 - ratio * ratio);
    // Point emitters have no finite near-field solution; bound the singularity at 1 cm.
    return window * window / max(distanceSquared, 0.0001);
}

#endif
