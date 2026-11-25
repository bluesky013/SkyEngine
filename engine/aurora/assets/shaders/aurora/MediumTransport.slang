// Created on 2026/11/11.
#ifndef AURORA_MEDIUM_TRANSPORT
#define AURORA_MEDIUM_TRANSPORT
#include <aurora/CloudScattering.slang>
#include <aurora/MediumParameters.slang>

static const float MEDIUM_ATMOSPHERE_LUT_SCALE_HEIGHT_GUARD  = 32.0;
static const float MEDIUM_CLOUD_CACHE_MIN_HALF_EXTENT_METERS = 64.0;
static const float MEDIUM_CLOUD_CACHE_MAX_HALF_EXTENT_METERS = 2048.0;
static const float MEDIUM_CLOUD_CACHE_MAX_TEXEL_SCALE       = 1.0 / 32.0;
static const float MEDIUM_CLOUD_STEP_LOG2_BIAS              = 24.0;
static const float MEDIUM_CLOUD_STEP_CODES_PER_LOG2         = 32.0;
struct MediumSample {
    float3 extinction;
    float3 rayleigh;
    float  mie;
    float  fog;
    float  cloud;
};
struct MediumTransport {
    float3 scattering;
    float3 transmittance;
};
bool MediumUsesVolumetricFog(MediumParameters p)
{
    return p.volumetricFog > 0.5;
}
bool MediumHasVolumetricFog(MediumParameters p)
{
    return MediumUsesVolumetricFog(p) && p.heightFog.extinction > 0.0;
}
float MediumHash(float3 p)
{
    p -= floor(p / (float)SCENE_MEDIUM_CLOUD_MOTION_PERIOD) * (float)SCENE_MEDIUM_CLOUD_MOTION_PERIOD;
    return frac(sin(dot(p, float3(127.1, 311.7, 74.7))) * 43758.5453);
}
float MediumNoise(float3 p)
{
    float3 i = floor(p), u = frac(p);
    u       = u * u * (3.0 - 2.0 * u);
    float a = lerp(lerp(MediumHash(i), MediumHash(i + float3(1, 0, 0)), u.x),
                   lerp(MediumHash(i + float3(0, 1, 0)), MediumHash(i + float3(1, 1, 0)), u.x), u.y);
    float b = lerp(lerp(MediumHash(i + float3(0, 0, 1)), MediumHash(i + float3(1, 0, 1)), u.x),
                   lerp(MediumHash(i + float3(0, 1, 1)), MediumHash(i + 1.0), u.x), u.y);
    return lerp(a, b, u.z);
}
float MediumAltitude(float3 p, float radius)
{
    float numerator = dot(p.xz, p.xz) + p.y * (2.0 * radius + p.y);
    return numerator / (length(p + float3(0, radius, 0)) + radius);
}
float2 MediumSphere(float3 o, float3 d, float radius, float shellHeight)
{
    float b   = dot(o + float3(0, radius, 0), d);
    float c   = dot(o.xz, o.xz) + (o.y - shellHeight) * (2.0 * radius + o.y + shellHeight);
    float det = b * b - c;
    if (det < 0.0)
        return float2(-1, -1);
    float q     = -b - (b >= 0.0 ? 1.0 : -1.0) * sqrt(det);
    float other = abs(q) > 0.000001 ? c / q : 0.0;
    return float2(min(q, other), max(q, other));
}
float MediumGroundDistance(MediumParameters p, float3 o, float3 d, float limit)
{
    float2 ground = MediumSphere(o, d, p.planetRadius, 0.0);
    if (ground.x >= 0.0 && dot(o + float3(0, p.planetRadius, 0), d) < 0.0)
        return min(limit, ground.x);
    return limit;
}
float MediumFilteredNoise(float3 position, float footprint)
{
    float weight = 1.0 - smoothstep(0.25, 1.0, footprint);
    return weight > 0.0 ? lerp(0.5, MediumNoise(position), weight) : 0.5;
}
float SampleMediumFog(MediumParameters p, float3 position, float rayDistance)
{
    if (!MediumHasVolumetricFog(p) || rayDistance >= p.heightFog.maxDistance)
        return 0.0;
    float fog = HeightFogExtinctionAtHeight(p.heightFog, position.y);
    if (p.fogNoise > 0.0)
        fog *= lerp(1.0, 2.0 * MediumNoise(position * p.inverseFogNoiseScale), p.fogNoise);
    return fog;
}
float SampleMediumCloud(MediumParameters p, float3 position, float altitude, float footprint)
{
    if (p.cloudCoverage <= 0.0 || p.cloudExtinction <= 0.0)
        return 0.0;
    float height = (altitude - p.cloudBase) / p.cloudThickness;
    float cloud  = 0.0;
    if (height > 0.0 && height < 1.0) {
        float shape = 1.0;
        if (p.cloudCoverage < 1.0) {
            float3 q = position * p.inverseCloudScale + float3(p.cloudOffset.x, 0, p.cloudOffset.y);
            q.y *= 2.0;
            float f = footprint * p.inverseCloudScale * 2.0;
            float n = 0.6 * MediumFilteredNoise(q, f) + 0.25 * MediumFilteredNoise(q * 2.0, 2.0 * f) + 0.15 * MediumFilteredNoise(q * 4.0, 4.0 * f);
            shape   = smoothstep(1.0 - p.cloudCoverage, 1.0 - p.cloudCoverage + p.cloudEdge, n);
        }
        cloud = p.cloudExtinction * shape * smoothstep(0.0, 0.15, height) * smoothstep(0.0, 0.2, 1.0 - height);
    }
    return cloud;
}
MediumSample SampleMedium(MediumParameters p, float3 position, float rayDistance = 0.0, float footprint = 0.0)
{
    MediumSample s;
    float        h   = MediumAltitude(position, p.planetRadius);
    float        air = h >= 0.0 && h <= p.atmosphereHeight ? 1.0 : 0.0;
    s.rayleigh       = p.rayleighScattering * exp(-max(h, 0.0) / p.rayleighScaleHeight) * air;
    float mieDensity = exp(-max(h, 0.0) / p.mieScaleHeight) * air;
    s.mie            = p.mieScattering * mieDensity;
    s.fog            = SampleMediumFog(p, position, rayDistance);
    s.cloud          = SampleMediumCloud(p, position, h, footprint);
    s.extinction     = s.rayleigh + (p.mieScattering + p.mieAbsorption) * mieDensity + s.fog + s.cloud;
    return s;
}
float MediumHG(float mu, float g)
{
    float d = max(0.0001, 1.0 + g * g - 2.0 * g * mu);
    return (1.0 - g * g) / (12.5663706144 * d * sqrt(d));
}
float MediumBoundaryDistance(MediumParameters p, float3 origin, float3 direction)
{
    float distance = MediumHasVolumetricFog(p) ? p.heightFog.maxDistance : 0.0;
    if (max(p.rayleighScattering.x, max(p.rayleighScattering.y, p.rayleighScattering.z)) + p.mieScattering + p.mieAbsorption > 0.0)
        distance = max(distance, MediumSphere(origin, direction, p.planetRadius, p.atmosphereHeight).y);
    if (p.cloudCoverage > 0.0 && p.cloudExtinction > 0.0)
        distance = max(distance, MediumSphere(origin, direction, p.planetRadius, p.cloudBase + p.cloudThickness).y);
    return MediumGroundDistance(p, origin, direction, min(distance, 1.e7));
}
float MediumBackgroundDistance(MediumParameters p, float3 origin, float3 direction)
{
    float distance = MediumBoundaryDistance(p, origin, direction);
    // Scene height fog is not bounded by the atmosphere's virtual planet surface.
    return !MediumUsesVolumetricFog(p) && p.heightFog.extinction > 0.0 ? max(distance, p.heightFog.maxDistance) : distance;
}
void MediumCuts(MediumParameters p, float3 origin, float3 direction, float distance, out float cuts[7])
{
    float2 inner = float2(-1, -1), outer = float2(-1, -1);
    if (p.cloudCoverage > 0.0 && p.cloudExtinction > 0.0) {
        inner = MediumSphere(origin, direction, p.planetRadius, p.cloudBase);
        outer = MediumSphere(origin, direction, p.planetRadius, p.cloudBase + p.cloudThickness);
    }
    cuts[0] = 0.0;
    cuts[1] = inner.x;
    cuts[2] = inner.y;
    cuts[3] = outer.x;
    cuts[4] = outer.y;
    cuts[5] = MediumHasVolumetricFog(p) ? p.heightFog.maxDistance : distance;
    cuts[6] = distance;
    for (uint i = 1; i < 6; ++i)
        cuts[i] = clamp(cuts[i], 0.0, distance);
    for (uint i = 1; i < 6; ++i)
        for (uint j = i + 1; j < 6; ++j)
            if (cuts[j] < cuts[i]) {
                float t = cuts[i];
                cuts[i] = cuts[j];
                cuts[j] = t;
            }
}
float3 MediumAtmosphereLutOpticalDepth(MediumParameters p, float2 unit, uint count)
{
    float radius = p.planetRadius, top = p.atmosphereHeight;
    float horizon = sqrt(top * (2.0 * radius + top));
    float rho     = horizon * saturate(unit.y);
    float height  = min(rho * rho / (sqrt(rho * rho + radius * radius) + radius), top);
    float minimum = top - height, maximum = rho + horizon;
    float distance = lerp(minimum, maximum, saturate(unit.x));
    float mu =
        distance > 0.000001 ? ((top - height) * (2.0 * radius + top + height) - distance * distance) / (2.0 * (radius + height) * distance) : 1.0;
    mu               = clamp(mu, -1.0, 1.0);
    float3 direction = float3(sqrt(max(0.0, 1.0 - mu * mu)), mu, 0);
    float3 optical   = 0.0;
    for (uint i = 0; i < count; ++i) {
        float a = (float)i / count, b = (float)(i + 1) / count;
        float t0 = distance * a * a, t1 = distance * b * b;
        float h = max(0.0, MediumAltitude(float3(0, height, 0) + direction * ((t0 + t1) * 0.5), radius));
        optical +=
            (p.rayleighScattering * exp(-h / p.rayleighScaleHeight) + (p.mieScattering + p.mieAbsorption) * exp(-h / p.mieScaleHeight)) * (t1 - t0);
    }
    return min(optical, 80.0);
}

#if defined(AURORA_MEDIUM_TRANSMITTANCE_TEXTURE)
float3 MediumReadAtmosphereLut(MediumParameters p, float height, float distance, uint2 dimensions)
{
    // Bruneton's distance/rho mapping samples both domain endpoints at texel centers.
    float  rho     = sqrt(max(0.0, height * (2.0 * p.planetRadius + height)));
    float  horizon = sqrt(p.atmosphereHeight * (2.0 * p.planetRadius + p.atmosphereHeight));
    float  minimum = p.atmosphereHeight - height;
    int2   last    = (int2)dimensions - 1;
    float2 texel   = saturate(float2((distance - minimum) / (rho + horizon - minimum), rho / horizon)) * (float2)last;
    int2   lower = (int2)floor(texel), upper = min(lower + 1, last);
    float2 weight = frac(texel);
    float3 a      = AURORA_MEDIUM_TRANSMITTANCE_TEXTURE.Load(int3(lower, 0)).rgb;
    float3 b      = AURORA_MEDIUM_TRANSMITTANCE_TEXTURE.Load(int3(upper.x, lower.y, 0)).rgb;
    float3 c      = AURORA_MEDIUM_TRANSMITTANCE_TEXTURE.Load(int3(lower.x, upper.y, 0)).rgb;
    float3 d      = AURORA_MEDIUM_TRANSMITTANCE_TEXTURE.Load(int3(upper, 0)).rgb;
    return exp(-lerp(lerp(a, b, weight.x), lerp(c, d, weight.x), weight.y));
}
#endif

float3 MediumAtmosphereTransmittance(MediumParameters p, float3 position, float3 direction)
{
    if (p.viewSteps < 0.5)
        return float3(1, 1, 1);
    float2 ground = MediumSphere(position, direction, p.planetRadius, 0.0);
    if (ground.x >= 0.0 && dot(position + float3(0, p.planetRadius, 0), direction) < 0.0)
        return float3(0, 0, 0);
    float2 shell = MediumSphere(position, direction, p.planetRadius, p.atmosphereHeight);
    float  begin = max(shell.x, 0.0), end = max(shell.y, 0.0);
#if defined(AURORA_MEDIUM_TRANSMITTANCE_TEXTURE)
    if (p.cachedLighting > 0.5) {
        uint width, rows;
        AURORA_MEDIUM_TRANSMITTANCE_TEXTURE.GetDimensions(width, rows);
        float height = MediumAltitude(position, p.planetRadius);
        if (width > 1 && rows > 1 && height >= 0.0 && height <= p.atmosphereHeight) {
            float rowIntervals       = (float)(rows - 1);
            float rhoStepSquared     = p.atmosphereHeight * (2.0 * p.planetRadius + p.atmosphereHeight) / (rowIntervals * rowIntervals);
            float minimumScaleHeight = MEDIUM_ATMOSPHERE_LUT_SCALE_HEIGHT_GUARD * rhoStepSquared /
                                       (sqrt(p.planetRadius * p.planetRadius + rhoStepSquared) + p.planetRadius);
            // Thin active density layers fall back; this conservative resolution guard is not an error bound.
            bool resolved = (max(p.rayleighScattering.x, max(p.rayleighScattering.y, p.rayleighScattering.z)) <= 0.0 ||
                             p.rayleighScaleHeight >= minimumScaleHeight) &&
                            (p.mieScattering + p.mieAbsorption <= 0.0 || p.mieScaleHeight >= minimumScaleHeight);
            if (resolved)
                return MediumReadAtmosphereLut(p, height, end, uint2(width, rows));
        }
    }
#endif
    float3 optical = 0.0;
    uint   count   = max(8u, (uint)p.lightSteps);
    for (uint i = 0; i < count; ++i) {
        float a = (float)i / count, b = (float)(i + 1) / count;
        float t0 = lerp(begin, end, a * a), t1 = lerp(begin, end, b * b);
        float h = max(0.0, MediumAltitude(position + direction * ((t0 + t1) * 0.5), p.planetRadius));
        optical +=
            (p.rayleighScattering * exp(-h / p.rayleighScaleHeight) + (p.mieScattering + p.mieAbsorption) * exp(-h / p.mieScaleHeight)) * (t1 - t0);
    }
    return exp(-min(optical, 80.0));
}

float3 MediumAtmosphereLutIncidentRadiance(MediumParameters p, float2 unit, uint count)
{
    float       height            = p.atmosphereHeight * unit.y * unit.y;
    float       angularCoordinate = unit.x * 2.0 - 1.0;
    float       mu                = angularCoordinate * abs(angularCoordinate);
    float3      origin            = float3(0, height, 0);
    float3      light             = float3(sqrt(max(0.0, 1.0 - mu * mu)), mu, 0);
    float3      incident = 0.0, feedback = 0.0;
    const float nodes[8]   = {-.9602898565, -.7966664774, -.5255324099, -.1834346425, .1834346425, .5255324099, .7966664774, .9602898565};
    const float weights[8] = {.1012285363, .2223810345, .3137066459, .3626837834, .3626837834, .3137066459, .2223810345, .1012285363};
    float       horizon    = -sqrt(height * (2.0 * p.planetRadius + height)) / (p.planetRadius + height);
    // Split the ground horizon; azimuth reflection symmetry halves the 64-direction quadrature.
    for (uint directionIndex = 0; directionIndex < 32; ++directionIndex) {
        bool   upperHemisphere = directionIndex >= 16;
        float  lower           = upperHemisphere ? horizon : -1.0;
        float  upper           = upperHemisphere ? 1.0 : horizon;
        uint   node            = (directionIndex % 16) / 2;
        float  y               = 0.5 * (lower + upper + (upper - lower) * nodes[node]);
        float  horizontal      = sqrt(max(0.0, (1.0 - y * y) * 0.5));
        float3 direction       = float3(directionIndex % 2 == 0 ? horizontal : -horizontal, y, horizontal);
        float  angularWeight   = weights[node] * (upper - lower) / 8.0;
        float  distance        = max(0.0, MediumSphere(origin, direction, p.planetRadius, p.atmosphereHeight).y);
        distance               = MediumGroundDistance(p, origin, direction, distance);
        if (distance <= 0.0)
            continue;
        float3 transmission = 1.0;
        for (uint i = 0; i < count; ++i) {
            float  a = (float)i / count, b = (float)(i + 1) / count;
            float  t0 = distance * a * a, t1 = distance * b * b;
            float3 position   = origin + direction * ((t0 + t1) * 0.5);
            float  altitude   = max(0.0, MediumAltitude(position, p.planetRadius));
            float3 rayleigh   = p.rayleighScattering * exp(-altitude / p.rayleighScaleHeight);
            float  mieDensity = exp(-altitude / p.mieScaleHeight);
            float3 scattering = rayleigh + p.mieScattering * mieDensity;
            float3 extinction = rayleigh + (p.mieScattering + p.mieAbsorption) * mieDensity;
            float3 optical    = extinction * (t1 - t0);
            float3 stepT      = exp(-min(optical, 80.0));
            float3 mean       = select(optical < 0.0001, 1.0 - optical * 0.5, (1.0 - stepT) / max(optical, 0.000001));
            float3 weight     = transmission * scattering * ((t1 - t0) * mean);
            incident += angularWeight * weight * MediumAtmosphereTransmittance(p, position, light) / 12.5663706144;
            feedback += angularWeight * weight;
            transmission *= stepT;
        }
    }
    return incident / max(1.0 - feedback, 0.0001);
}

#if defined(AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE)
float3 MediumReadAtmosphereIncident(MediumParameters p, float3 position, float3 light)
{
    uint width, rows;
    AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE.GetDimensions(width, rows);
    if (width <= 1 || rows <= 1)
        return float3(0, 0, 0);
    float height = MediumAltitude(position, p.planetRadius);
    // The local incident approximation is defined inside the atmosphere only.
    if (height < 0.0 || height > p.atmosphereHeight)
        return float3(0, 0, 0);
    float3 up    = normalize(position + float3(0, p.planetRadius, 0));
    float  mu    = clamp(dot(up, light), -1.0, 1.0);
    float2 unit  = float2(0.5 + 0.5 * sign(mu) * sqrt(abs(mu)), sqrt(saturate(height / p.atmosphereHeight)));
    int2   last  = int2(width - 1, rows - 1);
    float2 texel = saturate(unit) * (float2)last;
    int2   lower = (int2)floor(texel), upper = min(lower + 1, last);
    float2 weight = frac(texel);
    float3 a      = AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE.Load(int3(lower, 0)).rgb;
    float3 b      = AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE.Load(int3(upper.x, lower.y, 0)).rgb;
    float3 c      = AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE.Load(int3(lower.x, upper.y, 0)).rgb;
    float3 d      = AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE.Load(int3(upper, 0)).rgb;
    return lerp(lerp(a, b, weight.x), lerp(c, d, weight.x), weight.y);
}
#endif

float3 MediumAtmosphereIncidentRadiance(MediumParameters p, float3 position)
{
    if (p.atmosphereMultipleScattering < 0.5)
        return 0.5 * p.skyRadiance;
    float3 incident = 0.0;
#if defined(AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE)
    if (max(p.sunRadiance.x, max(p.sunRadiance.y, p.sunRadiance.z)) > 0.0)
        incident += p.sunRadiance * MediumReadAtmosphereIncident(p, position, p.sunDirection);
    if (max(p.moonRadiance.x, max(p.moonRadiance.y, p.moonRadiance.z)) > 0.0)
        incident += p.moonRadiance * MediumReadAtmosphereIncident(p, position, p.moonDirection);
#endif
    return incident;
}

float MediumCloudCacheExtent(MediumParameters p)
{
    return clamp(0.5 / p.inverseCloudScale, MEDIUM_CLOUD_CACHE_MIN_HALF_EXTENT_METERS, MEDIUM_CLOUD_CACHE_MAX_HALF_EXTENT_METERS);
}
void MediumCloudCacheBasis(float3 direction, out float3 u, out float3 v)
{
    u = normalize(cross(abs(direction.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0), direction));
    v = cross(direction, u);
}
float2 MediumCloudColumnOpticalDepth(MediumParameters p, float2 unit, float3 direction, float3 radiance)
{
    if (p.cloudBase <= 0.0 || p.cloudCoverage <= 0.0 || p.cloudExtinction <= 0.0 || max(radiance.x, max(radiance.y, radiance.z)) <= 0.0)
        return float2(0, -1);
    float3 u, v;
    MediumCloudCacheBasis(direction, u, v);
    float2 coordinate = (unit * 2.0 - 1.0) * MediumCloudCacheExtent(p);
    float3 origin     = p.lightingCacheOrigin + u * coordinate.x + v * coordinate.y;
    float2 inner      = MediumSphere(origin, direction, p.planetRadius, p.cloudBase);
    float2 outer      = MediumSphere(origin, direction, p.planetRadius, p.cloudBase + p.cloudThickness);
    if (inner.x == inner.y || outer.y <= inner.y)
        return float2(0, -1);
    float length  = outer.y - inner.y;
    uint  count   = (uint)p.lightSteps;
    float step    = length / count;
    float optical = 0.0;
    for (uint i = 0; i < count; ++i) {
        float t0 = inner.y + length * ((float)i / count), t1 = inner.y + length * ((float)(i + 1) / count);
        step            = min(step, t1 - t0);
        float3 position = origin + direction * ((t0 + t1) * 0.5);
        optical += SampleMediumCloud(p, position, MediumAltitude(position, p.planetRadius), t1 - t0) * (t1 - t0);
    }
    if (step <= 0.0)
        return float2(0, -1);
    // Quantize downward before FP16 storage so the footprint limit cannot round upward.
    float stepCode = floor((log2(step) + MEDIUM_CLOUD_STEP_LOG2_BIAS) * MEDIUM_CLOUD_STEP_CODES_PER_LOG2) / MEDIUM_CLOUD_STEP_CODES_PER_LOG2;
    return float2(min(optical, 80.0), stepCode);
}

#if defined(AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE)
bool MediumReadCloudOpticalDepth(MediumParameters p, float3 position, float3 direction, float footprint, out float optical)
{
    optical = 0.0;
    if (p.cachedLighting <= 0.5 || p.cloudCoverage <= 0.0 || p.cloudExtinction <= 0.0)
        return false;
    float height = MediumAltitude(position, p.planetRadius);
    if (height < 0.0 || height >= p.cloudBase)
        return false;
    float3 sunDifference = direction - p.sunDirection, moonDifference = direction - p.moonDirection;
    bool   sun = dot(sunDifference, sunDifference) <= 1.e-10;
    if (!sun && dot(moonDifference, moonDifference) > 1.e-10)
        return false;
    float3 u, v;
    MediumCloudCacheBasis(direction, u, v);
    float3 offset = position - p.lightingCacheOrigin;
    float2 unit   = float2(dot(offset, u), dot(offset, v)) / (2.0 * MediumCloudCacheExtent(p)) + 0.5;
    if (any(unit < 0.0) || any(unit > 1.0))
        return false;
    if (MediumHasVolumetricFog(p)) {
        float entry = MediumSphere(position, direction, p.planetRadius, p.cloudBase).y;
        float exit  = MediumSphere(position, direction, p.planetRadius, p.cloudBase + p.cloudThickness).y;
        if (p.heightFog.maxDistance > entry && p.heightFog.maxDistance < exit)
            return false;
    }
    uint width, rows;
    AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE.GetDimensions(width, rows);
    if (width <= 1 || rows <= 1)
        return false;
    float texelWorld = 2.0 * MediumCloudCacheExtent(p) / (float)min(width - 1, rows - 1);
    if (texelWorld * p.inverseCloudScale > MEDIUM_CLOUD_CACHE_MAX_TEXEL_SCALE)
        return false;
    int2   last  = int2(width, rows) - 1;
    float2 texel = unit * (float2)last;
    int2   lower = (int2)floor(texel), upper = min(lower + 1, last);
    float4 a  = AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE.Load(int3(lower, 0));
    float4 b  = AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE.Load(int3(upper.x, lower.y, 0));
    float4 c  = AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE.Load(int3(lower.x, upper.y, 0));
    float4 d  = AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE.Load(int3(upper, 0));
    float2 pa = sun ? a.xy : a.zw, pb = sun ? b.xy : b.zw, pc = sun ? c.xy : c.zw, pd = sun ? d.xy : d.zw;
    float  minimumStepCode = min(min(pa.y, pb.y), min(pc.y, pd.y));
    if (minimumStepCode < 0.0 || footprint > exp2(minimumStepCode - MEDIUM_CLOUD_STEP_LOG2_BIAS))
        return false;
    float2 weight = frac(texel);
    optical       = lerp(lerp(pa.x, pb.x, weight.x), lerp(pc.x, pd.x, weight.x), weight.y);
    return true;
}
#endif

float2 MediumLocalOpticalDepth(MediumParameters p, float3 position, float3 direction, float footprint)
{
    bool hasCloud = p.cloudCoverage > 0.0 && p.cloudExtinction > 0.0;
    bool hasFog   = MediumHasVolumetricFog(p);
    if (!hasFog && !hasCloud)
        return float2(0, 0);
    float cachedCloud = 0.0;
    bool  cloudCached = false;
#if defined(AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE)
    cloudCached = MediumReadCloudOpticalDepth(p, position, direction, footprint, cachedCloud);
#endif
    if (cloudCached && !hasFog)
        return float2(0, cachedCloud);
    float maximum = MediumBoundaryDistance(p, position, direction);
    // Cached mode integrates noiseless volumetric-fog light depth analytically; reference mode retains midpoint quadrature.
    bool  analyticFogLight = hasFog && p.cachedLighting > 0.5 && p.fogNoise <= 0.0;
    bool  sampleFog        = hasFog && !analyticFogLight;
    bool  sampleCloud      = hasCloud && !cloudCached;
    float fogOptical       = analyticFogLight ? HeightFogOpticalDepthAlongRay(p.heightFog, position.y, direction.y, maximum) : 0.0;
    if (!sampleFog && !sampleCloud)
        return float2(fogOptical, cachedCloud);
    float cuts[7];
    MediumCuts(p, position, direction, maximum, cuts);
    float2 optical = float2(fogOptical, cachedCloud);
    uint   count   = (uint)p.lightSteps;
    for (uint segment = 0; segment < 6; ++segment) {
        float a = cuts[segment], length = cuts[segment + 1] - a;
        if (length <= 0.0)
            continue;
        float h     = MediumAltitude(position + direction * (a + 0.5 * length), p.planetRadius);
        bool  cloud = hasCloud && h > p.cloudBase && h < p.cloudBase + p.cloudThickness;
        if ((!cloud || !sampleCloud) && (!sampleFog || a >= p.heightFog.maxDistance))
            continue;
        for (uint i = 0; i < count; ++i) {
            float  x0 = (float)i / count, x1 = (float)(i + 1) / count;
            float  t0 = a + length * (cloud ? x0 : x0 * x0), t1 = a + length * (cloud ? x1 : x1 * x1);
            float  t              = (t0 + t1) * 0.5;
            float3 samplePosition = position + direction * t;
            if (sampleFog)
                optical.x += SampleMediumFog(p, samplePosition, t) * (t1 - t0);
            if (sampleCloud)
                optical.y +=
                    SampleMediumCloud(p, samplePosition, MediumAltitude(samplePosition, p.planetRadius), max(footprint, t1 - t0)) * (t1 - t0);
        }
    }
    return min(optical, 80.0);
}
float3 MediumSurfaceTransmittance(MediumParameters p, float3 position, float3 direction)
{
    if (p.viewSteps < 0.5)
        return float3(1, 1, 1);
    float3 air = MediumAtmosphereTransmittance(p, position, direction);
    if (max(air.x, max(air.y, air.z)) <= 0.0)
        return float3(0, 0, 0);
    float2 optical = MediumLocalOpticalDepth(p, position, direction, 0.0);
    return air * exp(-min(optical.x + optical.y, 80.0));
}
float2 MediumCloudVerticalOpticalDepth(MediumParameters p, float3 position, float3 up, float footprint)
{
    float  height   = MediumAltitude(position, p.planetRadius);
    float2 distance = max(float2(p.cloudBase + p.cloudThickness - height, height - max(p.cloudBase, 0.0)), 0.0);
    float2 optical  = 0.0;
    uint   count    = max(8u, (uint)p.lightSteps);
    for (uint i = 0; i < count; ++i) {
        float  unit  = ((float)i + 0.5) / count;
        float3 upper = position + up * (unit * distance.x);
        float3 lower = position - up * (unit * distance.y);
        optical.x += SampleMediumCloud(p, upper, height + unit * distance.x, max(footprint, distance.x / count));
        optical.y += SampleMediumCloud(p, lower, height - unit * distance.y, max(footprint, distance.y / count));
    }
    // K accuracy is validated for total tau [0,160]; the lookup holds its boundary value outside.
    // That extrapolation is not strictly energy-conserving; two-stream transport retains the actual depths.
    return optical * distance / count;
}

float4 MediumReadCloudScattering(float optical, float mu)
{
#if defined(AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE)
    uint width, rows;
    AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE.GetDimensions(width, rows);
    if (width <= 1 || rows <= 2)
        return 0.0;
    // Row zero stores closure metadata; the remaining rows include both signed angular endpoints.
    float2 unit  = float2(sqrt(sqrt(saturate(optical / (float)CLOUD_SCATTERING_MAX_OPTICAL_DEPTH))), 0.5 + 0.5 * sign(mu) * sqrt(saturate(abs(mu))));
    int2   last  = int2(width - 1, rows - 1);
    float2 texel = float2(unit.x * last.x, 1.0 + unit.y * (rows - 2));
    int2   lower = (int2)floor(texel), upper = min(lower + 1, last);
    float2 weight = frac(texel);
    float4 a      = AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE.Load(int3(lower, 0));
    float4 b      = AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE.Load(int3(upper.x, lower.y, 0));
    float4 c      = AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE.Load(int3(lower.x, upper.y, 0));
    float4 d      = AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE.Load(int3(upper, 0));
    return lerp(lerp(a, b, weight.x), lerp(c, d, weight.x), weight.y);
#else
    return 0.0;
#endif
}

float MediumCloudRetention()
{
#if defined(AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE)
    return AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE.Load(int3(0, 0, 0)).a;
#else
    return 0.0;
#endif
}

float3 MediumCloudMultipleSource(MediumParameters p, float2 verticalOptical, float viewProbability, float retention, float lightCosine)
{
    float2 optical       = lightCosine >= 0.0 ? verticalOptical : verticalOptical.yx;
    float  mu            = max(abs(lightCosine), 0.001);
    float  probability   = MediumReadCloudScattering(0.0, mu).a;
    float3 normalization = MediumReadCloudScattering(optical.x + optical.y, mu).rgb;
    float3 albedo        = p.cloudAlbedo * p.cloudColor;
    float3 result        = 0.0;
    if (albedo.x == albedo.y && albedo.y == albedo.z) {
        float2 incident = CloudTwoStreamIncident(optical.x, optical.y, albedo.x, retention, probability, mu);
        if (lightCosine < 0.0)
            incident = incident.yx;
        result = lerp(incident.y, incident.x, viewProbability);
    } else {
        for (uint channel = 0; channel < 3; ++channel) {
            float2 incident = CloudTwoStreamIncident(optical.x, optical.y, albedo[channel], retention, probability, mu);
            if (lightCosine < 0.0)
                incident = incident.yx;
            result[channel] = lerp(incident.y, incident.x, viewProbability);
        }
    }
    return normalization * result;
}

float3 MediumGroundSource(MediumParameters p, float3 position, float3 up, float3 ray, float cloudDownOptical)
{
    float3 groundAlbedo = p.groundAlbedo;
    if (max(groundAlbedo.x, max(groundAlbedo.y, groundAlbedo.z)) <= 0.0)
        return 0.0;
    float  height     = max(MediumAltitude(position, p.planetRadius), 0.0);
    float3 ground     = position - up * (height - 0.25);
    float3 irradiance = 0.0;
    for (uint index = 0; index < 2; ++index) {
        float3 light  = index == 0 ? p.sunDirection : p.moonDirection;
        float3 beam   = index == 0 ? p.sunRadiance : p.moonRadiance;
        float  cosine = saturate(dot(up, light));
        if (cosine > 0.0 && max(beam.x, max(beam.y, beam.z)) > 0.0)
            irradiance += beam * cosine * MediumSurfaceTransmittance(p, ground, light);
    }
    float fog = 0.0;
    if (MediumHasVolumetricFog(p)) {
        if (p.fogNoise <= 0.0)
            fog = HeightFogOpticalDepthAlongRay(p.heightFog, position.y, -up.y, height);
        else {
            uint  count    = max(8u, (uint)p.lightSteps);
            float distance = min(height, p.heightFog.maxDistance);
            for (uint i = 0; i < count; ++i) {
                float t = distance * (((float)i + 0.5) / count);
                fog += SampleMediumFog(p, position - up * t, t) * (distance / count);
            }
        }
    }
    float  airHeight = min(height, p.atmosphereHeight);
    float3 optical   = p.rayleighScattering * p.rayleighScaleHeight * CloudOneMinusExp(airHeight / p.rayleighScaleHeight) +
                     (p.mieScattering + p.mieAbsorption) * p.mieScaleHeight * CloudOneMinusExp(airHeight / p.mieScaleHeight) + fog + cloudDownOptical;
    float  mu = clamp(-dot(ray, up), -1.0, 1.0);
    float3 transport =
        float3(MediumReadCloudScattering(optical.x, mu).a, MediumReadCloudScattering(optical.y, mu).a, MediumReadCloudScattering(optical.z, mu).a);
    // Mean Lambert ground, with separate light visibility and phase-weighted return transmission.
    return groundAlbedo * irradiance * transport / CLOUD_PI;
}

float3 MediumDirectSource(MediumParameters p,
                          MediumSample     s,
                          float3           position,
                          float3           ray,
                          float3           light,
                          float3           radiance,
                          float            footprint,
                          float3           up,
                          float2           verticalOptical,
                          float            viewProbability,
                          float            retention)
{
    if (max(radiance.x, max(radiance.y, radiance.z)) <= 0.0)
        return float3(0, 0, 0);
    float  mu    = clamp(dot(ray, light), -1.0, 1.0);
    float3 phase = s.rayleigh * (3.0 * (1.0 + mu * mu) / 50.2654824574) + s.mie * MediumHG(mu, p.mieAnisotropy) +
                   s.fog * p.fogAlbedo * saturate(p.fogColor) * MediumHG(mu, p.fogAnisotropy) +
                   s.cloud * p.cloudAlbedo * p.cloudColor * MediumHG(mu, p.cloudAnisotropy);
    float3 air = MediumAtmosphereTransmittance(p, position, light);
    if (max(air.x, max(air.y, air.z)) <= 0.0)
        return float3(0, 0, 0);
    float2 optical = MediumLocalOpticalDepth(p, position, light, footprint);
    float  single  = exp(-min(optical.x + optical.y, 80.0));
    float3 source  = phase * single;
    if (s.cloud > 0.0 && p.cloudAlbedo > 0.0 && p.cloudMultipleScattering > 0.5 && verticalOptical.x + verticalOptical.y > 0.0) {
        float3 angular = CloudAzimuthalRedistribution(verticalOptical.x + verticalOptical.y, p.cloudAlbedo * p.cloudColor, p.cloudAnisotropy,
                                                      dot(up, light), dot(up, ray), mu);
        source += s.cloud * p.cloudAlbedo * p.cloudColor * exp(-optical.x) *
                  MediumCloudMultipleSource(p, verticalOptical, viewProbability, retention, dot(up, light)) * angular;
    }
    return source * radiance * air;
}
MediumTransport IntegrateVolume(MediumParameters p, float3 origin, float3 endpoint, bool includeScattering)
{
    MediumTransport result;
    result.scattering    = 0.0;
    result.transmittance = 1.0;
    float distance       = length(endpoint - origin);
    if (distance <= 0.000001)
        return result;
    if (p.viewSteps < 0.5) {
        float t              = HeightFogTransmittance(p.heightFog, origin, endpoint);
        result.transmittance = t;
        if (includeScattering)
            result.scattering = p.fogColor * (1.0 - t);
        return result;
    }
    float3 direction = (endpoint - origin) / distance;
    distance         = min(distance, MediumBoundaryDistance(p, origin, direction));
    float cuts[7];
    MediumCuts(p, origin, direction, distance, cuts);
    bool cloudSegments[6];
    for (uint i = 0; i < 6; ++i)
        cloudSegments[i] = false;
    int   frontSegment = -1;
    float cloudLength  = 0.0;
    if (p.cloudCoverage > 0.0 && p.cloudExtinction > 0.0) {
        for (uint segment = 0; segment < 6; ++segment) {
            float length = cuts[segment + 1] - cuts[segment];
            float y      = MediumAltitude(origin + direction * ((cuts[segment] + cuts[segment + 1]) * 0.5), p.planetRadius);
            if (length > 0.0 && y > p.cloudBase && y < p.cloudBase + p.cloudThickness) {
                cloudSegments[segment] = true;
                cloudLength += length;
            } else if (length > 0.0 && cloudLength == 0.0 && frontSegment < 0)
                frontSegment = (int)segment;
        }
    }
    // Reserve samples for optically significant clouds instead of spending the budget on distant clear air.
    float cloudImportance = 0.75 * (1.0 - exp(-min(cloudLength * p.cloudExtinction * p.cloudCoverage, 80.0)));
    // Cloud shadows vary along the clear-air interval too; retain samples there when scattering is visible.
    float airScattering = max(p.rayleighScattering.x, max(p.rayleighScattering.y, p.rayleighScattering.z)) + p.mieScattering;
    float frontLength   = frontSegment >= 0 ? cuts[frontSegment + 1] - cuts[frontSegment] : 0.0;
    float frontShare    = 0.6 * saturate(frontLength * airScattering * 10.0) * saturate((1.0 - p.cloudCoverage) * 5.0);
    for (uint segment = 0; segment < 6; ++segment) {
        float a = cuts[segment], length = cuts[segment + 1] - a;
        if (length <= 0.0)
            continue;
        float share = (1.0 - cloudImportance) * length / max(distance, 0.000001);
        if (cloudSegments[segment])
            share += cloudImportance * (1.0 - frontShare) * length / max(cloudLength, 0.000001);
        if ((int)segment == frontSegment)
            share += cloudImportance * frontShare;
        // A fractional budget keeps existing sample locations continuous when the last cell appears.
        float budget = max(8.0, p.viewSteps * share);
        uint  count  = (uint)ceil(budget);
        for (uint i = 0; i < count; ++i) {
            float        x0 = (float)i / budget, x1 = min((float)(i + 1) / budget, 1.0);
            float        t0 = a + length * (cloudSegments[segment] ? x0 : x0 * x0), t1 = a + length * (cloudSegments[segment] ? x1 : x1 * x1);
            float3       position = origin + direction * ((t0 + t1) * 0.5);
            MediumSample s        = SampleMedium(p, position, (t0 + t1) * 0.5, t1 - t0);
            float        dt       = t1 - t0;
            float3       optical = s.extinction * dt, stepT = exp(-min(optical, 80.0));
            if (includeScattering) {
                float3 localScattering = s.fog * p.fogAlbedo * saturate(p.fogColor) + s.cloud * p.cloudAlbedo * p.cloudColor;
                float3 incident        = MediumAtmosphereIncidentRadiance(p, position);
                float3 source          = localScattering * (p.ambientRadiance + incident);
                if (p.atmosphereMultipleScattering > 0.5)
                    source += (s.rayleigh + s.mie) * incident;
                float3 up              = float3(0, 1, 0);
                float2 cloudOptical    = 0.0;
                float  viewProbability = 0.5;
                float  retention       = 0.5;
                bool   cloudLighting =
                    s.cloud > 0.0 && p.cloudAlbedo > 0.0 &&
                    (p.cloudMultipleScattering > 0.5 || max(p.groundAlbedo.x, max(p.groundAlbedo.y, p.groundAlbedo.z)) > 0.0) &&
                    max(p.sunRadiance.x + p.moonRadiance.x, max(p.sunRadiance.y + p.moonRadiance.y, p.sunRadiance.z + p.moonRadiance.z)) > 0.0;
                if (cloudLighting) {
                    up              = normalize(position + float3(0, p.planetRadius, 0));
                    cloudOptical    = MediumCloudVerticalOpticalDepth(p, position, up, dt);
                    viewProbability = MediumReadCloudScattering(0.0, dot(direction, up)).a;
                    retention       = MediumCloudRetention();
                    source += s.cloud * p.cloudAlbedo * p.cloudColor * MediumGroundSource(p, position, up, direction, cloudOptical.y);
                }
                source +=
                    MediumDirectSource(p, s, position, direction, p.sunDirection, p.sunRadiance, dt, up, cloudOptical, viewProbability, retention);
                source +=
                    MediumDirectSource(p, s, position, direction, p.moonDirection, p.moonRadiance, dt, up, cloudOptical, viewProbability, retention);
                float3 mean = select(optical < 0.0001, 1.0 - optical * 0.5, (1.0 - stepT) / max(optical, 0.000001));
                result.scattering += result.transmittance * source * (dt * mean);
            }
            result.transmittance *= stepT;
        }
    }
    return result;
}
MediumTransport IntegrateMedium(MediumParameters p, float3 origin, float3 endpoint, bool includeScattering = true)
{
    MediumTransport result   = IntegrateVolume(p, origin, endpoint, includeScattering);
    float           distance = min(length(endpoint - origin), p.heightFog.maxDistance);
    if (p.viewSteps < 0.5 || MediumUsesVolumetricFog(p) || p.heightFog.extinction <= 0.0 || distance <= 0.000001)
        return result;
    float3 direction = normalize(endpoint - origin);
    float  t         = HeightFogTransmittance(p.heightFog, origin, endpoint);
    result.scattering *= t;
    result.transmittance *= t;
    if (includeScattering) {
        // UE's distant-sky contribution is a sphere-mean radiance at 6 km, independent of view depth.
        float3              source            = (p.ambientRadiance + MediumAtmosphereIncidentRadiance(p, float3(0, 6000, 0))) * (1.0 - t);
        HeightFogParameters directionalMedium = p.heightFog;
        directionalMedium.extinction *= saturate(1.0 - p.directionalFogStartDistance / distance);
        float directionalT = HeightFogTransmittance(directionalMedium, origin, endpoint);
        for (uint index = 0; index < 2; ++index) {
            float3 light = index == 0 ? p.sunDirection : p.moonDirection;
            float3 beam  = index == 0 ? p.sunRadiance : p.moonRadiance;
            float  phase = pow(saturate(dot(direction, light)), p.directionalFogExponent) / (4.0 * CLOUD_PI);
            source += beam * MediumAtmosphereTransmittance(p, float3(0, 0, 0), light) * phase * (1.0 - directionalT);
        }
        result.scattering += p.fogColor * source;
    }
    return result;
}
#endif
