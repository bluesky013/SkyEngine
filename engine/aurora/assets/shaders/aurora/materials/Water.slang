#include <aurora/pipeline/GlobalBlock.slangh>
#include <aurora/pipeline/OpaquePass.slangh>
#include <aurora/pipeline/SceneBatch.slangh>
#include <aurora/pipeline/WaterMaterialBlock.slangh>
#include <aurora/pipeline/SceneLightingPass.slangh>
#include <aurora/pipeline/SceneSurfaceBatch.slangh>
#include <aurora/pipeline/SceneEnvironmentPass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE gMediumTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE gCloudOpticalDepth
#include <aurora/MediumTransport.slang>
#include <aurora/materials/SurfaceLighting.slang>
#include <aurora/materials/ShadowSampling.slang>

struct WaterVarying
{
    float4 position      : SV_Position;
    float3 worldPosition : TEXCOORD0;
    float3 worldNormal   : TEXCOORD1;
};

WaterVarying VSMain(float3 position : POSITION, float3 normal : NORMAL)
{
    WaterVarying result;
    float4 world = mul(gSceneBatch.world, float4(position, 1.0));
    result.position = mul(gOpaquePass.viewProjection, world);
    result.worldPosition = world.xyz;
    float3 wNormal = mul((float3x3)gSceneBatch.world, normal);
    float nLen = length(wNormal);
    result.worldNormal = nLen > 1e-5 ? (wNormal / nLen) : float3(0.0, 1.0, 0.0);
    return result;
}

float WaterWaveHeight(float2 p, float t)
{
    float w0 = sin(p.x * 0.85 + p.y * 0.42 + t * 1.35) * 0.45;
    float w1 = sin(p.x * -0.52 + p.y * 1.15 - t * 1.75) * 0.30;
    float w2 = sin(p.x * 2.15 + p.y * -1.85 + t * 2.40) * 0.16;
    float w3 = cos(p.x * -3.10 + p.y * -2.65 - t * 3.10) * 0.09;
    return w0 + w1 + w2 + w3;
}

float3 EvaluateWaterNormal(float2 xz, float scale, float speed, float strength, float t)
{
    float2 p = xz * max(scale, 0.01);
    float eps = 0.08;
    float hC = WaterWaveHeight(p, t * speed);
    float hX = WaterWaveHeight(p + float2(eps, 0.0), t * speed);
    float hZ = WaterWaveHeight(p + float2(0.0, eps), t * speed);
    float2 grad = float2(hX - hC, hZ - hC) / eps;
    return normalize(float3(-grad.x * strength, 1.0, -grad.y * strength));
}

float2 WaterEnvUv(float3 d)
{
    return float2(atan2(d.z, d.x) / (2.0 * 3.14159265) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / 3.14159265);
}

float4 FSMain(WaterVarying input) : SV_Target
{
    float t = gGlobal.frameTime.x;
    float3 N = EvaluateWaterNormal(input.worldPosition.xz, gWaterMaterial.waveParams.x, gWaterMaterial.waveParams.y,
                                   gWaterMaterial.waveParams.z, t);
    float3 toEye = gOpaquePass.cameraPosition.xyz - input.worldPosition;
    float dist = max(length(toEye), 0.0001);
    float3 eye = toEye / dist;
    float NoV = saturate(dot(N, eye));

    // Schlick Fresnel for dielectric water (IOR 1.333 -> F0 = 0.02).
    float fresnel = saturate(gWaterMaterial.surfaceParams.y + (1.0 - gWaterMaterial.surfaceParams.y) * pow(1.0 - NoV, 5.0));
    float roughness = clamp(gWaterMaterial.surfaceParams.x, SURFACE_MIN_ROUGHNESS, 1.0);

    // Beer-Lambert depth tint approximation driven by viewing angle & optical depth scale.
    float opticalDepth = max(gWaterMaterial.shallowColor.w, 0.1) / max(NoV, 0.15);
    float depthFactor = 1.0 - exp(-opticalDepth * max(gWaterMaterial.deepColor.w, 0.1));
    float3 waterBody = lerp(gWaterMaterial.shallowColor.rgb, gWaterMaterial.deepColor.rgb, saturate(depthFactor));

    MediumParameters medium = DecodeMediumParameters(gSceneEnvironment.medium);
    uint width, height, levels;
    gSpecularEnvironment.GetDimensions(0, width, height, levels);
    bool dynamicEnvironment = gSceneEnvironment.environment.y > 0.5;
    float envIntensity = dynamicEnvironment ? 1.0 : gSceneEnvironment.environment.x;
    float3 reflDir = reflect(-eye, N);
    reflDir.y = max(reflDir.y, 0.02);
    float3 envRefl = gSpecularEnvironment.SampleLevel(gEnvironmentSampler, WaterEnvUv(normalize(reflDir)), roughness * (levels - 1)).rgb * envIntensity;

    float3 directSpec = float3(0.0, 0.0, 0.0);
    float3 directSunIrradiance = float3(0.0, 0.0, 0.0);
    float  sunShadow  = 1.0;
    float3 geoNormal  = normalize(input.worldNormal);
    float3 diffuseEnv = gDiffuseIrradiance.SampleLevel(gEnvironmentSampler, WaterEnvUv(geoNormal), 0).rgb * envIntensity;
    uint dirCount = gSceneLighting.lightCount.y > 0.5 ? (uint)gSceneLighting.clusterGrid.w : (uint)gSceneLighting.lightCount.x;
    for (uint i = 0; i < min(dirCount, 4u); ++i) {
        float4 dirKind = gSceneLighting.lightCount.y > 0.5 ? gSceneLights[i * 4 + 1] : gSceneLighting.directions[i];
        if (dirKind.w != 1.0)
            continue;
        float4 colInt = gSceneLighting.lightCount.y > 0.5 ? gSceneLights[i * 4 + 2] : gSceneLighting.colors[i];
        float4 coneFl = gSceneLighting.lightCount.y > 0.5 ? gSceneLights[i * 4 + 3] : gSceneLighting.cones[i];
        float3 toLight = -dirKind.xyz;
        float lightScale = coneFl.z > 0.5 ? coneFl.w : SURFACE_PI;
        float shadow = gSceneLighting.shadowControl.x == float(i + 1u)
            ? SampleDirectionalShadow(input.worldPosition, geoNormal, toLight, input.position.xy, gSceneSurface.surface.x)
            : 1.0;
        if (gSceneLighting.shadowControl.x == float(i + 1u))
            sunShadow = shadow;
        float3 transmission = MediumSurfaceTransmittance(medium, input.worldPosition, toLight);
        float3 incoming = colInt.rgb * (colInt.w * lightScale) * transmission;
        directSunIrradiance += incoming * saturate(dot(geoNormal, toLight)) * shadow;
        directSpec += SurfaceDirectBrdf(N, eye, toLight, float3(0.0, 0.0, 0.0), roughness, 0.0)
            * incoming * saturate(dot(N, toLight)) * max(gWaterMaterial.surfaceParams.z, 1.0) * shadow;
    }

    float3 waterIrradiance = dynamicEnvironment
        ? (diffuseEnv * 0.85 + directSunIrradiance * (1.0 / SURFACE_PI))
        : lerp(float3(0.45, 0.45, 0.45), float3(1.0, 1.0, 1.0), sunShadow);
    float3 shadedBody = waterBody * waterIrradiance;
    // Tall urban structures casting shadows onto water also occlude part of the reflected sky dome.
    float3 shadedRefl = envRefl * lerp(0.55, 1.0, sunShadow);
    float3 color = lerp(shadedBody, shadedRefl, fresnel) + directSpec;
    float alpha = saturate(lerp(0.68, 0.98, max(fresnel, depthFactor * 0.75)));
    return float4(color, alpha);
}
