#include <aurora/pipeline/GlobalBlock.slangh>
#include <aurora/pipeline/OpaquePass.slangh>
#include <aurora/pipeline/SceneBatch.slangh>
#include <aurora/pipeline/FacadeMaterialBlock.slangh>
#include <aurora/pipeline/SceneLightingPass.slangh>
#include <aurora/pipeline/SceneSurfaceBatch.slangh>
#include <aurora/pipeline/SceneEnvironmentPass.slangh>
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE gMediumTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE gCloudOpticalDepth
#include <aurora/MediumTransport.slang>
#include <aurora/materials/SurfaceLighting.slang>
#include <aurora/materials/ShadowSampling.slang>
#include <aurora/pipeline/SceneGiCommon.slang>
#if INSTANCED
#include <aurora/materials/Instancing.slangh>
#endif

struct FacadeVarying
{
    float4 position      : SV_Position;
    float3 worldPosition : TEXCOORD0;
    float3 worldNormal   : TEXCOORD1;
};

#if INSTANCED
FacadeVarying VSMain(float3 position : POSITION, float3 normal : NORMAL, uint instanceId : SV_InstanceID)
#else
FacadeVarying VSMain(float3 position : POSITION, float3 normal : NORMAL)
#endif
{
    FacadeVarying result;
#if INSTANCED
    float4x4 drawWorld = mul(gSceneBatch.world, InstanceMatrix(instanceId));
#else
    float4x4 drawWorld = gSceneBatch.world;
#endif
    float3x3 linearWorld = (float3x3)drawWorld;
    float3 wNormal = mul(linearWorld, normal);
    float nLen = length(wNormal);
    result.worldNormal = nLen > 1e-5 ? (wNormal / nLen) : float3(0.0, 1.0, 0.0);
    float4 world = mul(drawWorld, float4(position, 1.0));
    result.position = mul(gOpaquePass.viewProjection, world);
    result.worldPosition = world.xyz;
    return result;
}

float FacadeHash31(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return frac((p.x + p.y) * p.z);
}

float2 FacadeEnvUv(float3 d)
{
    return float2(atan2(d.z, d.x) / (2.0 * 3.14159265) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / 3.14159265);
}

// Single-step Ray-Box Interior Mapping into virtual office/residential rooms.
float3 EvaluateInteriorRoom(float2 cellUv, float3 localViewDir, float roomDepth, float roomSeed, float nightFactor, float litChance, float emissivePower)
{
    // Ray starts at the window plane (z = 0) and travels into the room (z in [0, roomDepth]).
    float3 dir = float3(localViewDir.x, localViewDir.y, max(abs(localViewDir.z), 0.05));
    float2 tWall = (step(0.0, dir.xy) - cellUv) / (dir.xy + sign(dir.xy + 1e-6) * 1e-5);
    float tBack = roomDepth / dir.z;
    float tHit = min(min(tWall.x, tWall.y), tBack);

    float3 hitPos = float3(cellUv, 0.0) + dir * tHit;
    bool hitBack = abs(tHit - tBack) < 1e-4;
    bool hitFloorOrCeil = !hitBack && abs(tHit - tWall.y) < 1e-4;

    // Procedural interior palette: ceiling tiles, desk/floor warmth, subtle blinds.
    float3 ceilColor  = float3(0.76, 0.78, 0.80);
    float3 floorColor = float3(0.24, 0.22, 0.20);
    float3 wallColor  = lerp(float3(0.58, 0.56, 0.52), float3(0.42, 0.48, 0.55), frac(roomSeed * 7.31));
    float3 surfaceCol = wallColor;
    if (hitFloorOrCeil) {
        surfaceCol = dir.y > 0.0 ? ceilColor : floorColor;
    } else if (hitBack) {
        float panel = step(0.12, frac(hitPos.x * 3.0)) * step(0.15, frac(hitPos.y * 2.0));
        surfaceCol = wallColor * lerp(0.75, 1.0, panel);
    }

    // Subtle horizontal Venetian blinds at the top of some windows.
    float blindDrop = frac(roomSeed * 13.7) * 0.45;
    if (cellUv.y > 1.0 - blindDrop) {
        float slat = 0.85 + 0.15 * sin(cellUv.y * 85.0);
        return float3(0.68, 0.66, 0.62) * slat * (0.25 + 0.75 * (1.0 - nightFactor * 0.5));
    }

    float depthShade = saturate(1.0 - (hitPos.z / max(roomDepth, 0.1)) * 0.55);
    bool roomLit = frac(roomSeed * 29.1) < litChance;
    float3 warmLight = lerp(float3(1.0, 0.84, 0.62), float3(0.82, 0.91, 1.0), frac(roomSeed * 5.7));
    float ambientDay = 0.32 * (1.0 - nightFactor * 0.75);
    float interiorLight = ambientDay + (roomLit ? emissivePower * lerp(0.35, 1.0, nightFactor) : 0.0);
    return surfaceCol * depthShade * warmLight * interiorLight;
}

float4 FSMain(FacadeVarying input) : SV_Target
{
    float3 N = normalize(input.worldNormal);
    float3 toEye = gOpaquePass.cameraPosition.xyz - input.worldPosition;
    float3 eye = toEye / max(length(toEye), 0.0001);
    if (dot(N, eye) < 0.0)
        N = -N;

    float floorH = max(gFacadeMaterial.layout.x, 1.5);
    float bayW   = max(gFacadeMaterial.layout.y, 1.0);
    float mullW  = clamp(gFacadeMaterial.layout.z, 0.02, 0.45);
    float spandrelH = clamp(gFacadeMaterial.layout.w, 0.05, 0.6);

    float3 f0;
    float roughness;
    float metallic;
    float3 baseColor;
    float3 interiorEmission = float3(0.0, 0.0, 0.0);
    bool isRoof = abs(N.y) > 0.75;
    bool isMullion = true;

    if (isRoof) {
        // Roof/horizontal faces render as architectural metal/concrete and receive full sun + CSM shadows.
        baseColor = saturate(gFacadeMaterial.mullionColor.rgb * 0.85);
        roughness = clamp(max(gFacadeMaterial.mullionColor.w, 0.75), SURFACE_MIN_ROUGHNESS, 1.0);
        metallic  = 0.05;
        f0 = lerp(float3(0.04), baseColor, metallic);
    } else {
        // Build orthonormal horizontal wall frame (T = horizontal along facade, B = +Y).
        float3 B = float3(0.0, 1.0, 0.0);
        float3 T = normalize(cross(B, N));
        float wallX = dot(input.worldPosition, T);
        float wallY = input.worldPosition.y;

        float bayIdx   = floor(wallX / bayW);
        float floorIdx = floor(wallY / floorH);
        float2 cellUv  = float2(frac(wallX / bayW), frac(wallY / floorH));

        isMullion = (cellUv.x < mullW * 0.5) || (cellUv.x > 1.0 - mullW * 0.5) ||
                    (cellUv.y < spandrelH) || (cellUv.y > 1.0 - mullW * 0.35);

        if (isMullion) {
            baseColor = saturate(gFacadeMaterial.mullionColor.rgb);
            roughness = clamp(gFacadeMaterial.mullionColor.w, SURFACE_MIN_ROUGHNESS, 1.0);
            metallic  = saturate(gFacadeMaterial.surface.y);
            f0 = lerp(float3(0.04), baseColor, metallic);
        } else {
            float2 winUv = float2(
                saturate((cellUv.x - mullW * 0.5) / max(1.0 - mullW, 0.05)),
                saturate((cellUv.y - spandrelH) / max(1.0 - spandrelH - mullW * 0.35, 0.05)));
            float3 localView = float3(dot(-eye, T), dot(-eye, B), dot(-eye, N));
            float roomSeed = FacadeHash31(float3(bayIdx, floorIdx, gFacadeMaterial.interior.w + dot(floor(abs(N) + 0.5), float3(1.0, 7.0, 19.0))));
            interiorEmission = EvaluateInteriorRoom(winUv, localView, max(gFacadeMaterial.interior.x, 0.4), roomSeed,
                                                    saturate(gFacadeMaterial.surface.w), saturate(gFacadeMaterial.interior.y),
                                                    max(gFacadeMaterial.interior.z, 0.0));
            baseColor = saturate(gFacadeMaterial.glassTint.rgb);
            roughness = clamp(gFacadeMaterial.surface.x, SURFACE_MIN_ROUGHNESS, 1.0);
            metallic  = 0.0;
            f0 = float3(0.06, 0.07, 0.08);
        }
    }

    MediumParameters medium = DecodeMediumParameters(gSceneEnvironment.medium);
    float NoV = saturate(dot(N, eye));
    bool dynamicEnvironment = gSceneEnvironment.environment.y > 0.5;
    float envIntensity = dynamicEnvironment ? 1.0 : gSceneEnvironment.environment.x;

    uint width, height, levels;
    gSpecularEnvironment.GetDimensions(0, width, height, levels);
    float3 prefiltered = gSpecularEnvironment.SampleLevel(gEnvironmentSampler, FacadeEnvUv(reflect(-eye, N)), roughness * (levels - 1)).rgb;
    float2 brdf = gBrdfIntegration.SampleLevel(gBrdfSampler, float2(NoV, roughness), 0).rg;
    float3 envSpec = prefiltered * (f0 * brdf.x + brdf.y) * envIntensity;

    float3 diffuseEnv = gDiffuseIrradiance.SampleLevel(gEnvironmentSampler, FacadeEnvUv(N), 0).rgb * envIntensity;
    float incidentDiffuseTransmission = dynamicEnvironment ? 1.0 : SURFACE_DIFFUSE_AVERAGE_TRANSMISSION;
    float3 interiorScale = dynamicEnvironment
        ? lerp(max(diffuseEnv * 1.15, float3(0.18, 0.20, 0.22)), float3(1.0, 1.0, 1.0), saturate(gFacadeMaterial.surface.w))
        : float3(1.0, 1.0, 1.0);
    float3 radiance = isMullion
        ? diffuseEnv * baseColor * (1.0 - metallic) * SurfaceDiffuseTransmission(NoV) * incidentDiffuseTransmission
        : interiorEmission * interiorScale * lerp(float3(1.0, 1.0, 1.0), baseColor, saturate(gFacadeMaterial.glassTint.a)) * (1.0 - SurfaceFresnel(NoV, f0));

    // Direct sun/directional lighting with full CSM shadow visibility and atmospheric transmittance on roofs, mullions, and glass.
    uint lightCount = gSceneLighting.lightCount.y > 0.5 ? (uint)gSceneLighting.clusterGrid.w : (uint)gSceneLighting.lightCount.x;
    for (uint i = 0; i < min(lightCount, 8u); ++i) {
        float4 posRange = gSceneLighting.lightCount.y > 0.5 ? gSceneLights[i * 4] : gSceneLighting.positions[i];
        float4 dirKind  = gSceneLighting.lightCount.y > 0.5 ? gSceneLights[i * 4 + 1] : gSceneLighting.directions[i];
        float4 colInt   = gSceneLighting.lightCount.y > 0.5 ? gSceneLights[i * 4 + 2] : gSceneLighting.colors[i];
        float4 coneFl   = gSceneLighting.lightCount.y > 0.5 ? gSceneLights[i * 4 + 3] : gSceneLighting.cones[i];
        float3 toLight  = dirKind.w == 1.0 ? -dirKind.xyz : normalize(posRange.xyz - input.worldPosition);
        float lightScale = coneFl.z > 0.5 ? coneFl.w : SURFACE_PI;
        float shadow = gSceneLighting.shadowControl.x == float(i + 1u)
            ? SampleDirectionalShadow(input.worldPosition, N, toLight, input.position.xy, gSceneSurface.surface.x)
            : 1.0;
        float3 transmission = dirKind.w == 1.0 ? MediumSurfaceTransmittance(medium, input.worldPosition, toLight) : float3(1.0, 1.0, 1.0);
        radiance += SurfaceDirectBrdf(N, eye, toLight, baseColor, roughness, metallic)
            * colInt.rgb * (colInt.w * lightScale) * saturate(dot(N, toLight)) * shadow * transmission;
    }

    return float4(radiance + envSpec, 1.0);
}
