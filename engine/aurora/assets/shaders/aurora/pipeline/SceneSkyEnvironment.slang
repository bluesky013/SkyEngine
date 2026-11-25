#include <aurora/pipeline/SceneSkyProbePass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE       gSkyTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE       gSkyCloudOpticalDepth
#define AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE gSkyMultipleScattering
#define AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE    gSkyCloudScattering
#include <aurora/MediumTransport.slang>
#include <aurora/materials/SurfaceLighting.slang>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}

float4 FSAtmosphereTransmittance(float4 position : SV_Position) : SV_Target
{
    MediumParameters medium = DecodeMediumParameters(gSkyProbe.medium);
    float2           unit   = (position.xy - 0.5) / max(1.0 / gSkyProbe.display.xy - 1.0, 1.0);
    return float4(MediumAtmosphereLutOpticalDepth(medium, unit, (uint)gSkyProbe.display.w), 1);
}

float4 FSCloudOpticalDepth(float4 position : SV_Position) : SV_Target
{
    MediumParameters medium = DecodeMediumParameters(gSkyProbe.medium);
    float2           unit   = (position.xy - 0.5) / max(1.0 / gSkyProbe.display.xy - 1.0, 1.0);
    float2           sun    = MediumCloudColumnOpticalDepth(medium, unit, medium.sunDirection, medium.sunRadiance);
    float2           moon   = MediumCloudColumnOpticalDepth(medium, unit, medium.moonDirection, medium.moonRadiance);
    return float4(sun, moon);
}

float4 FSMultipleScattering(float4 position : SV_Position) : SV_Target
{
    MediumParameters medium = DecodeMediumParameters(gSkyProbe.medium);
    float2           unit   = (position.xy - 0.5) / max(1.0 / gSkyProbe.display.xy - 1.0, 1.0);
    return float4(MediumAtmosphereLutIncidentRadiance(medium, unit, (uint)gSkyProbe.display.w), 1);
}

float4 FSCloudScattering(float4 position : SV_Position) : SV_Target
{
    MediumParameters medium    = DecodeMediumParameters(gSkyProbe.medium);
    float            g         = medium.cloudAnisotropy;
    float            retention = CloudHemisphereRetention(g);
    if (position.y < 1.0)
        return float4(0, 0, 0, retention);
    float2 dimensions = 1.0 / gSkyProbe.display.xy;
    float2 unit       = float2((position.x - 0.5) / (dimensions.x - 1.0), (position.y - 1.5) / (dimensions.y - 2.0));
    float  optical    = (float)CLOUD_SCATTERING_MAX_OPTICAL_DEPTH * unit.x * unit.x * unit.x * unit.x;
    float  signedUnit = 2.0 * unit.y - 1.0;
    float  mu         = signedUnit * abs(signedUnit);
    float3 albedo     = medium.cloudAlbedo * medium.cloudColor;
    float3 normalization =
        medium.cloudMultipleScattering > 0.5 ? CloudScatteringNormalization(optical, albedo, g, max(abs(mu), 0.001), retention) : float3(0, 0, 0);
    return float4(normalization, CloudHemisphereTransmission(optical, mu, g));
}

float3 SkyDirection(float2 uv)
{
    float phi   = (uv.x - 0.5) * 6.28318530718;
    float theta = uv.y * 3.14159265359;
    return float3(cos(phi) * sin(theta), cos(theta), sin(phi) * sin(theta));
}

float2 SkyUv(float3 direction)
{
    return float2(atan2(direction.z, direction.x) / 6.28318530718 + 0.5, acos(clamp(direction.y, -1.0, 1.0)) / 3.14159265359);
}

float3 SkyLocalDirection(float3 normal, float3 local)
{
    float3 tangent = normalize(cross(abs(normal.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0), normal));
    return tangent * local.x + cross(normal, tangent) * local.y + normal * local.z;
}

float2 SkySequence(uint i, uint count)
{
    return float2((i + 0.5) / count, reversebits(i) * 2.3283064365386963e-10);
}

float3 SkyGgxHalfVector(float2 xi, float roughness)
{
    float alpha  = max(roughness * roughness, SURFACE_MIN_GGX_ALPHA);
    float a2     = alpha * alpha;
    float phi    = 6.28318530718 * xi.y;
    float cosine = sqrt((1.0 - xi.x) / (1.0 + (a2 - 1.0) * xi.x));
    float sine   = sqrt(max(0.0, 1.0 - cosine * cosine));
    return float3(cos(phi) * sine, sin(phi) * sine, cosine);
}

float4 FSRadiance(float4 position : SV_Position) : SV_Target
{
    MediumParameters medium    = DecodeMediumParameters(gSkyProbe.medium);
    float3           direction = SkyDirection(position.xy * gSkyProbe.display.xy);
    float3           origin    = gSkyProbe.camera.xyz;
    float            distance  = MediumBoundaryDistance(medium, origin, direction);
    // Celestial disks are represented by direct lights; the probe stores only scattered radiance.
    MediumTransport transport = IntegrateMedium(medium, origin, origin + direction * distance);
    return float4(transport.scattering, 1);
}

float4 FSDiffuse(float4 position : SV_Position) : SV_Target
{
    float3 normal = SkyDirection(position.xy * gSkyProbe.display.xy);
    float3 result = 0;
    uint   count  = (uint)gSkyProbe.display.w;
    for (uint i = 0; i < count; ++i) {
        float2 xi        = SkySequence(i, count);
        float  phi       = 6.28318530718 * xi.y;
        float  radius    = sqrt(xi.x);
        float  cosine    = sqrt(1.0 - xi.x);
        float3 direction = SkyLocalDirection(normal, float3(cos(phi) * radius, sin(phi) * radius, cosine));
        result += gSkyRadiance.SampleLevel(gSkySampler, SkyUv(direction), 0).rgb * SurfaceDiffuseTransmission(cosine);
    }
    // Dielectric incident transmission is integrated here; the material applies outgoing transmission.
    return float4(result / count, 1);
}

float4 FSSpecular(float4 position : SV_Position) : SV_Target
{
    float3 normal    = SkyDirection(position.xy * gSkyProbe.display.xy);
    float  roughness = gSkyProbe.display.z;
    if (roughness <= 0.0)
        return float4(gSkyRadiance.SampleLevel(gSkySampler, SkyUv(normal), 0).rgb, 1);
    float3 result = 0;
    float  weight = 0;
    uint   count  = (uint)gSkyProbe.display.w;
    for (uint i = 0; i < count; ++i) {
        float3 halfVector = SkyLocalDirection(normal, SkyGgxHalfVector(SkySequence(i, count), roughness));
        float3 direction  = reflect(-normal, halfVector);
        float  cosine     = saturate(dot(normal, direction));
        result += gSkyRadiance.SampleLevel(gSkySampler, SkyUv(direction), 0).rgb * cosine;
        weight += cosine;
    }
    return float4(result / max(weight, 0.000001), 1);
}

float4 FSBrdf(float4 position : SV_Position) : SV_Target
{
    float2 uv     = position.xy * gSkyProbe.display.xy;
    float  noV    = max(uv.x, 0.0001);
    float3 view   = float3(sqrt(max(0.0, 1.0 - noV * noV)), 0, noV);
    float  alpha  = max(uv.y * uv.y, SURFACE_MIN_GGX_ALPHA);
    float2 result = 0;
    uint   count  = (uint)gSkyProbe.display.w;
    for (uint i = 0; i < count; ++i) {
        float3 halfVector = SkyGgxHalfVector(SkySequence(i, count), uv.y);
        float  voH        = saturate(dot(view, halfVector));
        float3 light      = reflect(-view, halfVector);
        float  noL        = saturate(light.z);
        if (noL <= 0.0)
            continue;
        float visibility = SurfaceGgxVisibility(noV, noL, alpha);
        float weight     = 4.0 * visibility * voH * noL / max(halfVector.z, 0.000001);
        float fresnel    = pow(1.0 - voH, 5.0);
        result += float2(1.0 - fresnel, fresnel) * weight;
    }
    result /= count;
    // Finite quadrature must not reflect more than a white furnace supplies.
    result /= max(1.0, result.x + result.y);
    return float4(result, 0, 1);
}
