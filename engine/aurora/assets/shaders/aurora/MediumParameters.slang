#ifndef AURORA_MEDIUM_PARAMETERS
#define AURORA_MEDIUM_PARAMETERS
#include <aurora/HeightFog.slang>
#include <aurora/shader/SceneMediumLayout.slangh>

// Local shader view only; SceneMediumLayout owns the packed uniform slots.
// Lengths are world meters. Decode copies packed values without conversion or normalization.
struct MediumParameters {
    float3              rayleighScattering;
    float               rayleighScaleHeight;
    float               mieScattering;
    float               mieAbsorption;
    float               mieScaleHeight;
    float               mieAnisotropy;
    float               planetRadius;
    float               atmosphereHeight;
    float               viewSteps;
    float               lightSteps;
    float               fogAlbedo;
    float               fogAnisotropy;
    float               fogNoise;
    float               inverseFogNoiseScale;
    float               cloudBase;
    float               cloudThickness;
    float               inverseCloudScale;
    float               cloudCoverage;
    float               cloudExtinction;
    float               cloudAlbedo;
    float               cloudAnisotropy;
    float               cloudEdge;
    float2              cloudOffset;
    float               ambientRadiance;
    float               cloudMultipleScattering;
    float3              sunDirection;
    float3              sunRadiance;
    float3              moonDirection;
    float3              moonRadiance;
    float3              groundAlbedo;
    float               volumetricFog;
    HeightFogParameters heightFog;
    float3              fogColor;
    float               directionalFogExponent;
    float3              cloudColor;
    float               directionalFogStartDistance;
    float3              skyRadiance;
    float               atmosphereMultipleScattering;
    float               cachedLighting;
    float3              lightingCacheOrigin;
};

MediumParameters DecodeMediumParameters(float4 packed[SCENE_MEDIUM_VECTOR_COUNT])
{
    MediumParameters result;
    result.rayleighScattering           = packed[SCENE_MEDIUM_RAYLEIGH_SLOT].xyz;
    result.rayleighScaleHeight          = packed[SCENE_MEDIUM_RAYLEIGH_SLOT].w;
    result.mieScattering                = packed[SCENE_MEDIUM_MIE_SLOT].x;
    result.mieAbsorption                = packed[SCENE_MEDIUM_MIE_SLOT].y;
    result.mieScaleHeight               = packed[SCENE_MEDIUM_MIE_SLOT].z;
    result.mieAnisotropy                = packed[SCENE_MEDIUM_MIE_SLOT].w;
    result.planetRadius                 = packed[SCENE_MEDIUM_ATMOSPHERE_SLOT].x;
    result.atmosphereHeight             = packed[SCENE_MEDIUM_ATMOSPHERE_SLOT].y;
    result.viewSteps                    = packed[SCENE_MEDIUM_ATMOSPHERE_SLOT].z;
    result.lightSteps                   = packed[SCENE_MEDIUM_ATMOSPHERE_SLOT].w;
    result.fogAlbedo                    = packed[SCENE_MEDIUM_FOG_SCATTERING_SLOT].x;
    result.fogAnisotropy                = packed[SCENE_MEDIUM_FOG_SCATTERING_SLOT].y;
    result.fogNoise                     = packed[SCENE_MEDIUM_FOG_SCATTERING_SLOT].z;
    result.inverseFogNoiseScale         = packed[SCENE_MEDIUM_FOG_SCATTERING_SLOT].w;
    result.cloudBase                    = packed[SCENE_MEDIUM_CLOUD_LAYER_SLOT].x;
    result.cloudThickness               = packed[SCENE_MEDIUM_CLOUD_LAYER_SLOT].y;
    result.inverseCloudScale            = packed[SCENE_MEDIUM_CLOUD_LAYER_SLOT].z;
    result.cloudCoverage                = packed[SCENE_MEDIUM_CLOUD_LAYER_SLOT].w;
    result.cloudExtinction              = packed[SCENE_MEDIUM_CLOUD_SCATTERING_SLOT].x;
    result.cloudAlbedo                  = packed[SCENE_MEDIUM_CLOUD_SCATTERING_SLOT].y;
    result.cloudAnisotropy              = packed[SCENE_MEDIUM_CLOUD_SCATTERING_SLOT].z;
    result.cloudEdge                    = packed[SCENE_MEDIUM_CLOUD_SCATTERING_SLOT].w;
    result.cloudOffset                  = packed[SCENE_MEDIUM_CLOUD_MOTION_SLOT].xy;
    result.ambientRadiance              = packed[SCENE_MEDIUM_CLOUD_MOTION_SLOT].z;
    result.cloudMultipleScattering      = packed[SCENE_MEDIUM_CLOUD_MOTION_SLOT].w;
    result.sunDirection                 = packed[SCENE_MEDIUM_SUN_DIRECTION_SLOT].xyz;
    result.sunRadiance                  = packed[SCENE_MEDIUM_SUN_RADIANCE_SLOT].xyz;
    result.moonDirection                = packed[SCENE_MEDIUM_MOON_DIRECTION_SLOT].xyz;
    result.moonRadiance                 = packed[SCENE_MEDIUM_MOON_RADIANCE_SLOT].xyz;
    result.groundAlbedo =
        float3(packed[SCENE_MEDIUM_SUN_DIRECTION_SLOT].w, packed[SCENE_MEDIUM_SUN_RADIANCE_SLOT].w, packed[SCENE_MEDIUM_MOON_DIRECTION_SLOT].w);
    result.volumetricFog                = packed[SCENE_MEDIUM_MOON_RADIANCE_SLOT].w;
    result.heightFog                    = DecodeHeightFogParameters(packed[SCENE_MEDIUM_HEIGHT_FOG_SLOT]);
    result.fogColor                     = packed[SCENE_MEDIUM_FOG_COLOR_SLOT].xyz;
    result.directionalFogExponent       = packed[SCENE_MEDIUM_FOG_COLOR_SLOT].w;
    result.cloudColor                   = packed[SCENE_MEDIUM_CLOUD_COLOR_SLOT].xyz;
    result.directionalFogStartDistance  = packed[SCENE_MEDIUM_CLOUD_COLOR_SLOT].w;
    result.skyRadiance                  = packed[SCENE_MEDIUM_SKY_RADIANCE_SLOT].xyz;
    result.atmosphereMultipleScattering = packed[SCENE_MEDIUM_SKY_RADIANCE_SLOT].w;
    result.cachedLighting               = packed[SCENE_MEDIUM_LIGHTING_CACHE_SLOT].x;
    result.lightingCacheOrigin          = packed[SCENE_MEDIUM_LIGHTING_CACHE_SLOT].yzw;
    return result;
}
#endif
