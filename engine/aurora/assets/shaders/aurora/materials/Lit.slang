#include <aurora/pipeline/GlobalBlock.slangh>
#include <aurora/pipeline/OpaquePass.slangh>
#include <aurora/pipeline/SceneBatch.slangh>
#include <aurora/pipeline/MaterialBlock.slangh>
#include <aurora/pipeline/SceneLightingPass.slangh>
#include <aurora/pipeline/SceneSurfaceBatch.slangh>
#include <aurora/pipeline/SceneEnvironmentPass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE gMediumTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE gCloudOpticalDepth
#include <aurora/MediumTransport.slang>
#include <aurora/materials/SurfaceLighting.slang>
#include <aurora/pipeline/SceneGiCommon.slang>
#if SKINNED
#include <aurora/materials/Skinning.slangh>
#endif

struct SceneVarying
{
    float4 position : SV_Position;
    float3 worldPosition : TEXCOORD0;
#if SKINNED
    float3 worldNormal : TEXCOORD1;
#endif
};
#if SKINNED
SceneVarying VSMain(float3 position : POSITION, float3 normal : NORMAL, uint4 joints : JOINTS, float4 weights : WEIGHTS)
#else
SceneVarying VSMain(float3 position : POSITION)
#endif
{
    SceneVarying result;
#if SKINNED
    position = SkinPosition(position, joints, weights);
    float3 localNormal = SkinNormal(normal, joints, weights);
    float3x3 linearWorld = (float3x3)gSceneBatch.world;
    float3x3 cofactor = float3x3(cross(linearWorld[1], linearWorld[2]), cross(linearWorld[2], linearWorld[0]), cross(linearWorld[0], linearWorld[1]));
    float3 cofactorNormal = mul(cofactor, localNormal) * (determinant(linearWorld) < 0 ? -1 : 1);
    result.worldNormal = SkinSafeDirection(cofactorNormal, localNormal);
#endif
    float4 world = mul(gSceneBatch.world, float4(position, 1));
    result.position = mul(gOpaquePass.viewProjection, world);
    result.worldPosition = world.xyz;
    return result;
}
float ShadowVisibility(float3 worldPosition)
{
    float4 projected = mul(gSceneLighting.shadowViewProjection, float4(worldPosition, 1));
    float3 p = projected.xyz / projected.w;
    float2 uv = p.xy * float2(0.5, gSceneLighting.shadowControl.z * 0.5) + 0.5;
    float3 dx = ddx(float3(uv, p.z));
    float3 dy = ddy(float3(uv, p.z));
    float determinant = dx.x * dy.y - dx.y * dy.x;
    float2 gradient = 0;
    if (abs(determinant) > 1e-12)
        gradient = float2(dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / determinant;
    if (gSceneSurface.surface.x < 0.5 || gSceneLighting.shadowControl.x < 0.5)
        return 1;
    if (any(uv < 0) || any(uv > 1) || p.z < 0 || p.z > 1)
        return 1;
    uint width, height;
    gShadowImage.GetDimensions(width, height);
    float2 dimensions = float2(width, height);
    float visibility = 0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            float2 texel = clamp(floor(uv * dimensions) + float2(x, y), 0, dimensions - 1);
            float2 sampleUv = (texel + 0.5) / dimensions;
            // Each PCF tap compares depth on the same receiver plane as its sampled texel.
            float receiverDepth = p.z + clamp(dot(gradient, sampleUv - uv), -0.02, 0.02);
            float depth = gShadowImage.SampleLevel(gShadowSampler, sampleUv, 0);
            visibility += receiverDepth - gSceneLighting.shadowControl.y <= depth ? 1 : 0;
        }
    }
    return visibility / 9;
}
float2 EnvironmentUv(float3 direction)
{
    return float2(atan2(direction.z, direction.x) / (2 * 3.14159265) + .5, acos(clamp(direction.y, -1, 1)) / 3.14159265);
}
float4 ShadeLitSurface(float3 worldPosition, float3 normal, float4 tint, float roughness, float metallic)
{
    MediumParameters medium = DecodeMediumParameters(gSceneEnvironment.medium);
    float3 toEye = gOpaquePass.cameraPosition.xyz - worldPosition;
    float3 eye = toEye / max(length(toEye), .0001);
    float3 baseColor = saturate(tint.rgb);
    roughness = clamp(roughness, SURFACE_MIN_ROUGHNESS, 1.0);
    metallic = saturate(metallic);
    float3 f0 = lerp(float3(0.04), baseColor, metallic);
    float NoV = saturate(dot(normal, eye));
    bool dynamicEnvironment = gSceneEnvironment.environment.y > 0.5;
    float environmentIntensity = dynamicEnvironment ? 1.0 : gSceneEnvironment.environment.x;
    float3 diffuse = gDiffuseIrradiance.SampleLevel(gEnvironmentSampler, EnvironmentUv(normal), 0).rgb * environmentIntensity;
    float incidentDiffuseTransmission = dynamicEnvironment ? 1.0 : SURFACE_DIFFUSE_AVERAGE_TRANSMISSION;
    float3 radiance = diffuse * baseColor * (1.0 - metallic) * SurfaceDiffuseTransmission(NoV) * incidentDiffuseTransmission;
    float3 indirect = SampleSceneGi(worldPosition, normal) * baseColor * (1.0 - metallic) * SurfaceDiffuseTransmission(NoV)
        * SURFACE_DIFFUSE_AVERAGE_TRANSMISSION;
    if (gSceneGi.controls.w > 0.5) return float4(indirect, tint.a);
    radiance += indirect;
    for (uint i = 0; i < (uint)gSceneLighting.lightCount.x; ++i) {
        float kind = gSceneLighting.directions[i].w;
        float3 delta = gSceneLighting.positions[i].xyz - worldPosition;
        float distanceSquared = dot(delta, delta);
        float distance = sqrt(distanceSquared);
        float3 toLight = kind == 1 ? -gSceneLighting.directions[i].xyz : delta / max(distance, 0.0001);
        bool physical = gSceneLighting.cones[i].z > 0.5;
        float attenuation = kind == 1 ? 1.0 : physical ? SurfacePunctualAttenuation(distanceSquared, gSceneLighting.positions[i].w)
            : pow(saturate(1.0 - distance / max(gSceneLighting.positions[i].w, 0.0001)), 2);
        if (kind == 2) {
            float cone = dot(-toLight, gSceneLighting.directions[i].xyz);
            attenuation *= saturate((cone - gSceneLighting.cones[i].y) / max(gSceneLighting.cones[i].x - gSceneLighting.cones[i].y, 0.0001));
        }
        float shadow = gSceneLighting.shadowControl.x == i + 1 ? ShadowVisibility(worldPosition) : 1;
        float3 transmission = kind == 1 ? MediumSurfaceTransmittance(medium, worldPosition, toLight) : float3(1,1,1);
        float lightScale = physical ? gSceneLighting.cones[i].w : SURFACE_PI;
        float3 incoming = gSceneLighting.colors[i].rgb * (gSceneLighting.colors[i].w * lightScale);
        radiance += SurfaceDirectBrdf(normal, eye, toLight, baseColor, roughness, metallic) * incoming
            * saturate(dot(normal, toLight)) * attenuation * shadow * transmission;
    }
    uint width, height, levels;
    gSpecularEnvironment.GetDimensions(0, width, height, levels);
    float3 prefiltered = gSpecularEnvironment.SampleLevel(gEnvironmentSampler, EnvironmentUv(reflect(-eye, normal)), roughness * (levels - 1)).rgb;
    float2 brdf = gBrdfIntegration.SampleLevel(gBrdfSampler, float2(NoV, roughness), 0).rg;
    float3 specular = prefiltered * (f0 * brdf.x + brdf.y) * environmentIntensity;
    return float4(radiance + specular, tint.a);
}
float4 ShadeLitSurface(float3 worldPosition, float3 normal, float4 tint, float roughness)
{
    return ShadeLitSurface(worldPosition, normal, tint, roughness, 0.0);
}
float4 FSMain(SceneVarying input) : SV_Target
{
    float3 toEye = gOpaquePass.cameraPosition.xyz - input.worldPosition;
#if SKINNED
    float3 normal = SkinSafeDirection(input.worldNormal, float3(0, 1, 0));
#else
    float3 normal = normalize(cross(ddx(input.worldPosition), ddy(input.worldPosition)));
#endif
    if (dot(normal, toEye) < 0)
        normal = -normal;
    return ShadeLitSurface(input.worldPosition, normal, gMaterial.tint, gMaterial.surface.x, gMaterial.surface.y);
}
