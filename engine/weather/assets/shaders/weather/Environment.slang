// Created on 2026/11/10.
#include <weather/EnvironmentPass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE       gAtmosphereTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE       gEnvironmentCloudOpticalDepth
#define AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE gAtmosphereMultipleScattering
#define AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE    gCloudScattering
#include <aurora/MediumTransport.slang>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0, 1);
}
float Hash(float2 p)
{
    p -= floor(p / (float)SCENE_MEDIUM_CLOUD_MOTION_PERIOD) * (float)SCENE_MEDIUM_CLOUD_MOTION_PERIOD;
    return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
}
float Noise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(Hash(i), Hash(i + float2(1, 0)), u.x), lerp(Hash(i + float2(0, 1)), Hash(i + 1.0), u.x), u.y);
}
float CelestialDisk(float3 direction, float3 light, float radius)
{
    float  inner      = 2.0 * sin(radius * 0.475);
    float  outer      = 2.0 * sin(radius * 0.525);
    float3 difference = direction - light;
    return 1.0 - smoothstep(inner * inner, outer * outer, dot(difference, difference));
}
struct EnvironmentRay {
    float3 origin;
    float3 direction;
    float3 endpoint;
    bool   background;
    float  depth;
};
EnvironmentRay EnvironmentViewRay(float2 position, MediumParameters medium)
{
    HeightFogParameters heightFog = DecodeHeightFogParameters(gEnvironment.medium);
    float               depth     = gSceneDepth.Load(int3(int2(position), 0));
    float2              clip      = (position * gEnvironment.display.xy * 2.0 - 1.0) * float2(1, gEnvironment.display.z);
    float4              farPoint  = mul(gEnvironment.inverseViewProjection, float4(clip, gEnvironment.depthPolicy.x > .5 ? 0 : 1, 1));
    float4              nearPoint = mul(gEnvironment.inverseViewProjection, float4(clip, gEnvironment.depthPolicy.x > .5 ? 1 : 0, 1));
    float3              origin    = gEnvironment.camera.xyz;
    float3              direction = normalize(farPoint.xyz - origin * farPoint.w);
    if (gEnvironment.camera.w > 0.5) {
        float3 nearWorld = nearPoint.xyz / nearPoint.w;
        direction        = normalize(farPoint.xyz - nearWorld * farPoint.w);
        origin           = nearWorld + direction * dot(origin - nearWorld, direction);
    }
    bool   background = gEnvironment.depthPolicy.x > .5 ? depth <= 0.0 : depth >= 1.0;
    float3 endpoint   = origin + direction * heightFog.maxDistance;
    if (background && medium.viewSteps > 0.5)
        endpoint = origin + direction * MediumBackgroundDistance(medium, origin, direction);
    if (!background) {
        float4 world = mul(gEnvironment.inverseViewProjection, float4(clip, depth, 1));
        endpoint     = world.xyz / world.w;
    }
    EnvironmentRay ray;
    ray.origin     = origin;
    ray.direction  = direction;
    ray.endpoint   = endpoint;
    ray.background = background;
    ray.depth      = depth;
    return ray;
}
bool EnvironmentHitsPlanet(EnvironmentRay ray, MediumParameters medium)
{
    float  radius = medium.planetRadius;
    float2 planet = MediumSphere(ray.origin, ray.direction, radius, 0.0);
    return planet.x >= 0.0 && dot(ray.origin + float3(0, radius, 0), ray.direction) < 0.0;
}
float3 EnvironmentSky(EnvironmentRay ray, MediumParameters medium, out bool celestial)
{
    celestial         = false;
    float3 direction  = ray.direction;
    float3 sky        = 0.0;
    if (!EnvironmentHitsPlanet(ray, medium)) {
        float sun     = CelestialDisk(direction, medium.sunDirection, gEnvironment.horizon.w);
        float moon    = CelestialDisk(direction, medium.moonDirection, gEnvironment.zenith.w);
        float sunSine = sin(gEnvironment.horizon.w), moonSine = sin(gEnvironment.zenith.w);
        celestial = (sun > 0.0 && any(medium.sunRadiance > 0.0)) || (moon > 0.0 && any(medium.moonRadiance > 0.0));
        sky += sun * medium.sunRadiance / (3.14159265 * sunSine * sunSine) + moon * medium.moonRadiance / (3.14159265 * moonSine * moonSine);
    }
    return sky;
}
float4 EnvironmentComposite(EnvironmentRay ray, MediumParameters medium, MediumTransport transport, bool scattering)
{
    bool skyEnabled = ray.background && gEnvironment.display.w > 0.5;
    if (!scattering)
        return float4(skyEnabled ? float3(0, 0, 0) : transport.transmittance, 0);
    float3 radiance = transport.scattering;
    if (skyEnabled) {
        bool   celestial;
        float3 sky          = EnvironmentSky(ray, medium, celestial);
        float3 transmission = transport.transmittance;
        if (celestial && medium.cachedLighting > 0.5)
            transmission = IntegrateMedium(medium, ray.origin, ray.endpoint, false).transmittance;
        radiance += sky * transmission;
    }
    return float4(radiance, 0);
}
float4 FSMain(float4 position : SV_Position) : SV_Target
{
    HeightFogParameters heightFog = DecodeHeightFogParameters(gEnvironment.medium);
    MediumParameters    medium    = DecodeMediumParameters(gEnvironment.volume);
    EnvironmentRay      ray       = EnvironmentViewRay(position.xy, medium);
    float3              origin = ray.origin, direction = ray.direction, endpoint = ray.endpoint;
    bool                background = ray.background;
    if (medium.viewSteps > 0.5) {
        bool skyEnabled        = background && gEnvironment.display.w > 0.5;
        bool includeScattering = gEnvironment.ground.w >= 0.5;
        if (!includeScattering && skyEnabled)
            return float4(0, 0, 0, 0);
        MediumTransport transport = IntegrateMedium(medium, origin, endpoint, includeScattering);
        return EnvironmentComposite(ray, medium, transport, includeScattering);
    }
    float  t          = HeightFogTransmittance(heightFog, origin, endpoint);
    float3 scattering = gEnvironment.mediumColor.xyz * (1.0 - t);
    if (!background || gEnvironment.display.w < 0.5)
        return float4(scattering, 1.0 - t);
    float3 sky           = direction.y >= 0.0 ? lerp(gEnvironment.horizon.xyz, gEnvironment.zenith.xyz, sqrt(direction.y))
                                              : lerp(gEnvironment.horizon.xyz, gEnvironment.ground.xyz, sqrt(-direction.y));
    float  cloudDistance = (gEnvironment.cloud.x - origin.y) / (abs(direction.y) > 0.001 ? direction.y : 0.001);
    if (abs(direction.y) > 0.001 && cloudDistance > 0.0 && cloudDistance < heightFog.maxDistance) {
        float2 p        = (origin.xz + direction.xz * cloudDistance) * gEnvironment.cloud.y + gEnvironment.cloudOffset.xy;
        float  noise    = Noise(p) * 0.57 + Noise(p * 2.0) * 0.28 + Noise(p * 4.0) * 0.15;
        float  coverage = gEnvironment.cloudColor.w;
        float  cloud    = coverage >= 1.0 ? 1.0 : smoothstep(1.0 - coverage, 1.0 - coverage + gEnvironment.cloud.z, noise);
        cloud *= smoothstep(0.001, 0.05, abs(direction.y));
        sky = lerp(sky, gEnvironment.cloudColor.xyz, cloud);
    }
    return float4(sky * t + scattering, 1);
}

float EnvironmentDepthGuide(EnvironmentRay ray, MediumParameters medium)
{
    // Negative guides distinguish unobstructed sky and planet; geometry retains world-space distance.
    return ray.background ? (EnvironmentHitsPlanet(ray, medium) ? -2.0 : -1.0) : length(ray.endpoint - ray.origin);
}
struct FSIntegrateOut {
    float4 transmittance : SV_Target0;
    float4 scattering    : SV_Target1;
};
FSIntegrateOut FSIntegrate(float4 position : SV_Position)
{
    MediumParameters medium         = DecodeMediumParameters(gEnvironment.volume);
    float2           samplePosition = floor(position.xy / gEnvironment.reconstruction.xy) + 0.5;
    EnvironmentRay   ray            = EnvironmentViewRay(samplePosition, medium);
    MediumTransport  transport      = IntegrateMedium(medium, ray.origin, ray.endpoint, true);
    float            guide          = EnvironmentDepthGuide(ray, medium);
    FSIntegrateOut   result;
    result.transmittance = float4(transport.transmittance, guide);
    result.scattering    = float4(transport.scattering, guide);
    return result;
}
float EnvironmentGuideAtDepth(float2 position, float depth, float3 origin)
{
    float2 clip  = (position * gEnvironment.display.xy * 2.0 - 1.0) * float2(1, gEnvironment.display.z);
    float4 world = mul(gEnvironment.inverseViewProjection, float4(clip, depth, 1));
    return length(world.xyz / world.w - origin);
}
float4 FSResolve(float4 position : SV_Position) : SV_Target
{
    HeightFogParameters heightFog     = DecodeHeightFogParameters(gEnvironment.medium);
    MediumParameters    medium        = DecodeMediumParameters(gEnvironment.volume);
    EnvironmentRay      ray           = EnvironmentViewRay(position.xy, medium);
    bool                scattering    = gEnvironment.ground.w >= 0.5;
    float2              depthGradient = float2(ddx(ray.depth), ddy(ray.depth));
    float3              originDx = ddx(ray.origin), originDy = ddy(ray.origin);
    float               guide         = EnvironmentDepthGuide(ray, medium);
    float               guideGradient = max(abs(ddx(guide)), abs(ddy(guide)));
    bool                continuous    = guide >= 0.0 && guideGradient < max(guide * gEnvironment.reconstructionPolicy.x, 0.0001);
    if (!scattering && ray.background && gEnvironment.display.w > 0.5)
        return float4(0, 0, 0, 0);
    float fogEndHeight  = ray.origin.y + ray.direction.y * min(length(ray.endpoint - ray.origin), heightFog.maxDistance);
    float fogExtinction = HeightFogExtinctionAtHeight(heightFog, min(ray.origin.y, fogEndHeight));
    if (MediumUsesVolumetricFog(medium))
        fogExtinction *= 1.0 + medium.fogNoise;
    float maximumExtinction = max(medium.rayleighScattering.x, max(medium.rayleighScattering.y, medium.rayleighScattering.z)) + medium.mieScattering +
                              medium.mieAbsorption + fogExtinction + (medium.cloudCoverage > 0.0 ? medium.cloudExtinction : 0.0);
    float depthTolerance =
        min(max(guide * gEnvironment.reconstructionPolicy.y, 0.0001), gEnvironment.reconstructionPolicy.z / max(maximumExtinction, 0.000001));
    if (continuous) {
        int2  pixel = int2(position.xy), last = int2(round(1.0 / gEnvironment.display.xy)) - 1;
        float left  = gSceneDepth.Load(int3(max(pixel - int2(1, 0), int2(0, 0)), 0));
        float right = gSceneDepth.Load(int3(min(pixel + int2(1, 0), last), 0));
        float up    = gSceneDepth.Load(int3(max(pixel - int2(0, 1), int2(0, 0)), 0));
        float down  = gSceneDepth.Load(int3(min(pixel + int2(0, 1), last), 0));
        continuous  = abs(EnvironmentGuideAtDepth(position.xy, (left + right) * 0.5, ray.origin) - guide) <= depthTolerance &&
                     abs(EnvironmentGuideAtDepth(position.xy, (up + down) * 0.5, ray.origin) - guide) <= depthTolerance;
    }
    float2          low           = position.xy * gEnvironment.reconstruction.xy - 0.5;
    int2            base          = int2(floor(low));
    int2            lower         = clamp(base, int2(0, 0), int2(gEnvironment.reconstruction.zw) - 1);
    int2            upper         = clamp(base + 1, int2(0, 0), int2(gEnvironment.reconstruction.zw) - 1);
    float2          lowerPosition = floor((float2(lower) + 0.5) / gEnvironment.reconstruction.xy) + 0.5;
    float2          upperPosition = floor((float2(upper) + 0.5) / gEnvironment.reconstruction.xy) + 0.5;
    float2          fraction      = saturate((position.xy - lowerPosition) / max(upperPosition - lowerPosition, 1.0));
    MediumTransport transport;
    transport.scattering    = 0.0;
    transport.transmittance = 0.0;
    float weightSum         = 0.0;
    for (uint y = 0; y < 2; ++y) {
        for (uint x = 0; x < 2; ++x) {
            int2   pixel          = clamp(base + int2(x, y), int2(0, 0), int2(gEnvironment.reconstruction.zw) - 1);
            float4 sampleT        = gVolumeTransmittance.Load(int3(pixel, 0));
            float2 samplePosition = floor((float2(pixel) + 0.5) / gEnvironment.reconstruction.xy) + 0.5;
            float  predictedDepth = ray.depth + dot(depthGradient, samplePosition - position.xy);
            float3 sampleOrigin   = ray.origin + originDx * (samplePosition.x - position.x) + originDy * (samplePosition.y - position.y);
            bool   samePlane      = continuous && sampleT.w >= 0.0 &&
                             abs(EnvironmentGuideAtDepth(samplePosition, predictedDepth, sampleOrigin) - sampleT.w) <= depthTolerance;
            float  agreement = guide < 0.0 ? (sampleT.w == guide ? 1.0 : 0.0)
                                           : (samePlane ? 1.0 : (sampleT.w >= 0.0 ? saturate(1.0 - abs(sampleT.w - guide) / depthTolerance) : 0.0));
            float2 spatial   = lerp(1.0 - fraction, fraction, float2(x, y));
            float  weight    = spatial.x * spatial.y * agreement;
            transport.transmittance += sampleT.xyz * weight;
            if (scattering)
                transport.scattering += gVolumeScattering.Load(int3(pixel, 0)).xyz * weight;
            weightSum += weight;
        }
    }
    // Thin geometry and depth discontinuities without compatible neighbors use the same physical integrator.
    if (weightSum < 0.00001)
        transport = IntegrateMedium(medium, ray.origin, ray.endpoint, scattering);
    else {
        transport.transmittance /= weightSum;
        transport.scattering /= weightSum;
    }
    return EnvironmentComposite(ray, medium, transport, scattering);
}

float4 FSReactive(float4 position : SV_Position) : SV_Target
{
    MediumParameters medium = DecodeMediumParameters(gEnvironment.volume);
    EnvironmentRay ray = EnvironmentViewRay(position.xy, medium);
    HeightFogParameters fog = DecodeHeightFogParameters(gEnvironment.medium);
    float transmittance = HeightFogTransmittance(fog, ray.origin, ray.endpoint);
    // Media without previous transport/lighting data conservatively reject their affected coverage.
    bool affected = transmittance < .9999 || medium.viewSteps > .5 || (ray.background && gEnvironment.display.w > .5);
    if (!affected) discard;
    return 1;
}
