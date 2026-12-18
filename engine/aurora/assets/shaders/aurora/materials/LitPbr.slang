#include <aurora/pipeline/GlobalBlock.slangh>
#include <aurora/pipeline/OpaquePass.slangh>
#include <aurora/pipeline/SceneBatch.slangh>
#include <aurora/pipeline/PbrMaterialBlock.slangh>
#include <aurora/pipeline/SceneLightingPass.slangh>
#include <aurora/pipeline/SceneSurfaceBatch.slangh>
#include <aurora/pipeline/SceneEnvironmentPass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE gMediumTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE gCloudOpticalDepth
#include <aurora/MediumTransport.slang>
#include <aurora/materials/SurfaceLighting.slang>
#include <aurora/materials/ShadowSampling.slang>
#include <aurora/pipeline/SceneGiCommon.slang>
#if SKINNED
#include <aurora/materials/Skinning.slangh>
#endif
#if INSTANCED
#include <aurora/materials/Instancing.slangh>
#endif

struct PbrVarying
{
    float4 position      : SV_Position;
    float3 worldPosition : TEXCOORD0;
    float3 worldNormal   : TEXCOORD1;
    float4 worldTangent  : TEXCOORD2;
    float2 uv            : TEXCOORD3;
};

#if SKINNED
PbrVarying VSMain(float3 position : POSITION, float3 normal : NORMAL, float4 tangent : TANGENT, float2 uv : TEXCOORD0, uint4 joints : JOINTS, float4 weights : WEIGHTS)
#elif INSTANCED
PbrVarying VSMain(float3 position : POSITION, float3 normal : NORMAL, float4 tangent : TANGENT, float2 uv : TEXCOORD0, uint instanceId : SV_InstanceID)
#else
PbrVarying VSMain(float3 position : POSITION, float3 normal : NORMAL, float4 tangent : TANGENT, float2 uv : TEXCOORD0)
#endif
{
    PbrVarying result;
#if INSTANCED
    float4x4 drawWorld = mul(gSceneBatch.world, InstanceMatrix(instanceId));
#else
    float4x4 drawWorld = gSceneBatch.world;
#endif
    float3 localPos = position;
    float3 localNormal = normal;
    float3 localTangent = tangent.xyz;
#if SKINNED
    localPos = SkinPosition(position, joints, weights);
    localNormal = SkinNormal(normal, joints, weights);
    localTangent = SkinNormal(tangent.xyz, joints, weights);
#endif
    float3x3 linearWorld = (float3x3)drawWorld;
    float3x3 cofactor = float3x3(
        cross(linearWorld[1], linearWorld[2]),
        cross(linearWorld[2], linearWorld[0]),
        cross(linearWorld[0], linearWorld[1]));
    float detSign = determinant(linearWorld) < 0.0 ? -1.0 : 1.0;
    float3 wNormal = mul(cofactor, localNormal) * detSign;
    float nLen = length(wNormal);
    result.worldNormal = nLen > 1e-5 ? (wNormal / nLen) : float3(0.0, 1.0, 0.0);

    float3 wTangent = mul(linearWorld, localTangent);
    float tLen = length(wTangent);
    result.worldTangent = float4(tLen > 1e-5 ? (wTangent / tLen) : float3(1.0, 0.0, 0.0), tangent.w < 0.0 ? -1.0 : 1.0);

    float4 world = mul(drawWorld, float4(localPos, 1.0));
    result.position = mul(gOpaquePass.viewProjection, world);
    result.worldPosition = world.xyz;
    result.uv = uv * max(gPbrMaterial.uvAndDetail.xy, float2(1e-4, 1e-4));
    return result;
}

float PbrHash21(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float PbrValueNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    float a = PbrHash21(i);
    float b = PbrHash21(i + float2(1.0, 0.0));
    float c = PbrHash21(i + float2(0.0, 1.0));
    float d = PbrHash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float2 PbrEnvironmentUv(float3 direction)
{
    return float2(atan2(direction.z, direction.x) / (2.0 * 3.14159265) + 0.5, acos(clamp(direction.y, -1.0, 1.0)) / 3.14159265);
}

float3 EvaluatePbrLight(uint lightIndex, float4 posRange, float4 dirKind, float4 colorIntensity, float4 coneFlags,
                        float3 worldPosition, float3 normal, float3 geoNormal, float3 eye, float2 screenPos,
                        float3 baseColor, float roughness, float metallic, MediumParameters medium)
{
    float kind = dirKind.w;
    float3 delta = posRange.xyz - worldPosition;
    float distanceSquared = dot(delta, delta);
    float distance = sqrt(distanceSquared);
    float3 toLight = kind == 1.0 ? -dirKind.xyz : delta / max(distance, 0.0001);
    bool physical = coneFlags.z > 0.5;
    float attenuation = kind == 1.0 ? 1.0 : physical ? SurfacePunctualAttenuation(distanceSquared, posRange.w)
        : pow(saturate(1.0 - distance / max(posRange.w, 0.0001)), 2.0);
    if (kind == 2.0) {
        float cone = dot(-toLight, dirKind.xyz);
        attenuation *= saturate((cone - coneFlags.y) / max(coneFlags.x - coneFlags.y, 0.0001));
    }
    float shadow = gSceneLighting.shadowControl.x == float(lightIndex + 1)
        ? SampleDirectionalShadow(worldPosition, geoNormal, toLight, screenPos, gSceneSurface.surface.x)
        : 1.0;
    float3 transmission = kind == 1.0 ? MediumSurfaceTransmittance(medium, worldPosition, toLight) : float3(1.0, 1.0, 1.0);
    float lightScale = physical ? coneFlags.w : SURFACE_PI;
    float3 incoming = colorIntensity.rgb * (colorIntensity.w * lightScale);
    return SurfaceDirectBrdf(normal, eye, toLight, baseColor, roughness, metallic) * incoming
        * saturate(dot(normal, toLight)) * attenuation * shadow * transmission;
}

float4 FSMain(PbrVarying input) : SV_Target
{
    float4 albedoSample = gPbrMaterial.mapFlags.x > 0.5 ? gBaseColorMap.Sample(gPbrSampler, input.uv) : float4(1.0, 1.0, 1.0, 1.0);
    float4 ormSample    = gPbrMaterial.mapFlags.z > 0.5 ? gOrmMap.Sample(gPbrSampler, input.uv) : float4(1.0, 1.0, 1.0, 1.0);
    float3 emissiveSample = gPbrMaterial.mapFlags.w > 0.5 ? gEmissiveMap.Sample(gPbrSampler, input.uv).rgb : float3(1.0, 1.0, 1.0);

    float3 baseColor = saturate(albedoSample.rgb * gPbrMaterial.baseColorFactor.rgb);
    float alpha = saturate(albedoSample.a * gPbrMaterial.baseColorFactor.a);
    float ao = lerp(1.0, saturate(ormSample.r), saturate(gPbrMaterial.surfaceFactors.z));
    float roughness = clamp(ormSample.g * gPbrMaterial.surfaceFactors.x, SURFACE_MIN_ROUGHNESS, 1.0);
    float metallic = saturate(ormSample.b * gPbrMaterial.surfaceFactors.y);

    // World-space macro variation breaks up large-scale urban concrete/asphalt tiling.
    float macroStrength = saturate(gPbrMaterial.uvAndDetail.w);
    if (macroStrength > 0.001) {
        float2 macroCoord = input.worldPosition.xz * 0.035 + input.worldPosition.y * 0.02;
        float n0 = PbrValueNoise(macroCoord);
        float n1 = PbrValueNoise(macroCoord * 3.1 + 17.3);
        float macro = (n0 * 0.65 + n1 * 0.35) * 2.0 - 1.0;
        baseColor = saturate(baseColor * (1.0 + macro * 0.14 * macroStrength));
        roughness = clamp(roughness + macro * 0.12 * macroStrength, SURFACE_MIN_ROUGHNESS, 1.0);
    }

    float3 geoNormal = normalize(input.worldNormal);
    float3 N = geoNormal;
    if (gPbrMaterial.mapFlags.y > 0.5) {
        float3 T = input.worldTangent.xyz - N * dot(N, input.worldTangent.xyz);
        float tLen = length(T);
        T = tLen > 1e-5 ? (T / tLen) : normalize(abs(N.y) < 0.99 ? cross(float3(0.0, 1.0, 0.0), N) : cross(float3(1.0, 0.0, 0.0), N));
        float3 B = cross(N, T) * input.worldTangent.w;
        float2 nmXY = (gNormalMap.Sample(gPbrSampler, input.uv).xy * 2.0 - 1.0) * gPbrMaterial.surfaceFactors.w;
        float nmZ = sqrt(saturate(1.0 - dot(nmXY, nmXY)));
        N = normalize(T * nmXY.x + B * nmXY.y + N * nmZ);
    }

    float3 toEye = gOpaquePass.cameraPosition.xyz - input.worldPosition;
    float3 eye = toEye / max(length(toEye), 0.0001);
    if (dot(geoNormal, eye) < 0.0)
        geoNormal = -geoNormal;
    if (dot(N, eye) < 0.0)
        N = -N;

    MediumParameters medium = DecodeMediumParameters(gSceneEnvironment.medium);
    float3 f0 = lerp(float3(0.04), baseColor, metallic);
    float NoV = saturate(dot(N, eye));
    bool dynamicEnvironment = gSceneEnvironment.environment.y > 0.5;
    float environmentIntensity = dynamicEnvironment ? 1.0 : gSceneEnvironment.environment.x;
    float3 diffuseEnv = gDiffuseIrradiance.SampleLevel(gEnvironmentSampler, PbrEnvironmentUv(N), 0).rgb * environmentIntensity;
    float incidentDiffuseTransmission = dynamicEnvironment ? 1.0 : SURFACE_DIFFUSE_AVERAGE_TRANSMISSION;
    float3 radiance = diffuseEnv * baseColor * (1.0 - metallic) * SurfaceDiffuseTransmission(NoV) * incidentDiffuseTransmission * ao;
    float3 indirect = SampleSceneGi(input.worldPosition, N) * baseColor * (1.0 - metallic) * SurfaceDiffuseTransmission(NoV)
        * SURFACE_DIFFUSE_AVERAGE_TRANSMISSION * ao;
    if (gSceneGi.controls.w > 0.5)
        return float4(indirect, alpha);
    radiance += indirect;

    if (gSceneLighting.lightCount.y > 0.5) {
        uint dirCount = (uint)gSceneLighting.clusterGrid.w;
        for (uint i = 0; i < dirCount; ++i) {
            uint baseIdx = i * 4;
            radiance += EvaluatePbrLight(i, gSceneLights[baseIdx], gSceneLights[baseIdx + 1], gSceneLights[baseIdx + 2], gSceneLights[baseIdx + 3],
                                         input.worldPosition, N, geoNormal, eye, input.position.xy, baseColor, roughness, metallic, medium);
        }
        float4 clipPos = mul(gOpaquePass.viewProjection, float4(input.worldPosition, 1.0));
        float3 viewPos = mul(gSceneLighting.clusterView, float4(input.worldPosition, 1.0)).xyz;
        float depth = max(abs(viewPos.z), gSceneLighting.clusterProjection.x);
        float2 uv = saturate((clipPos.xy / max(abs(clipPos.w), 0.0001)) * 0.5 + 0.5);
        uint gx = max((uint)gSceneLighting.clusterGrid.x, 1u);
        uint gy = max((uint)gSceneLighting.clusterGrid.y, 1u);
        uint gz = max((uint)gSceneLighting.clusterGrid.z, 1u);
        uint cx = min((uint)(uv.x * float(gx)), gx - 1);
        uint cy = min((uint)(uv.y * float(gy)), gy - 1);
        float zf = floor(log(depth) * gSceneLighting.clusterProjection.z + gSceneLighting.clusterProjection.w);
        uint cz = (uint)clamp(zf, 0.0, float(gz - 1));
        uint clusterIdx = (cz * gy + cy) * gx + cx;
        float4 clusterMeta = gLightClusters[clusterIdx];
        uint listOffset = (uint)clusterMeta.x;
        uint listCount = (uint)clusterMeta.y;
        for (uint k = 0; k < listCount; ++k) {
            float4 quad = gLightClusters[listOffset + (k >> 2)];
            uint lane = k & 3u;
            uint li = (uint)(lane == 0 ? quad.x : (lane == 1 ? quad.y : (lane == 2 ? quad.z : quad.w)));
            uint baseIdx = li * 4;
            radiance += EvaluatePbrLight(li, gSceneLights[baseIdx], gSceneLights[baseIdx + 1], gSceneLights[baseIdx + 2], gSceneLights[baseIdx + 3],
                                         input.worldPosition, N, geoNormal, eye, input.position.xy, baseColor, roughness, metallic, medium);
        }
    } else {
        for (uint i = 0; i < (uint)gSceneLighting.lightCount.x; ++i) {
            radiance += EvaluatePbrLight(i, gSceneLighting.positions[i], gSceneLighting.directions[i], gSceneLighting.colors[i],
                                         gSceneLighting.cones[i], input.worldPosition, N, geoNormal, eye, input.position.xy, baseColor, roughness, metallic, medium);
        }
    }

    radiance += emissiveSample * gPbrMaterial.emissiveFactor.rgb * max(gPbrMaterial.emissiveFactor.w, 0.0);

    uint width, height, levels;
    gSpecularEnvironment.GetDimensions(0, width, height, levels);
    float3 prefiltered = gSpecularEnvironment.SampleLevel(gEnvironmentSampler, PbrEnvironmentUv(reflect(-eye, N)), roughness * (levels - 1)).rgb;
    float2 brdf = gBrdfIntegration.SampleLevel(gBrdfSampler, float2(NoV, roughness), 0).rg;
    float3 specular = prefiltered * (f0 * brdf.x + brdf.y) * environmentIntensity * lerp(0.5, 1.0, ao);
    return float4(radiance + specular, alpha);
}
