#include <aurora/materials/Lit.slang>

float4 FSTransparent(SceneVarying input) : SV_Target
{
    float3 toEye = gOpaquePass.cameraPosition.xyz - input.worldPosition;
    float3 eye = toEye / max(length(toEye), 0.0001);
#if SKINNED
    float3 normal = SkinSafeDirection(input.worldNormal, float3(0, 1, 0));
#else
    float3 normal = normalize(cross(ddx(input.worldPosition), ddy(input.worldPosition)));
#endif
    if (dot(normal, eye) < 0)
        normal = -normal;

    float4 shaded = ShadeLitSurfaceWithScreen(input.worldPosition, normal, input.position.xy, gMaterial.tint, gMaterial.surface.x, gMaterial.surface.y, gMaterial.surface.z);
    // Physically motivated Schlick Fresnel boost for glass/water grazing angles.
    float NoV = saturate(dot(normal, eye));
    float fresnel = pow(1.0 - NoV, 5.0);
    float roughness = clamp(gMaterial.surface.x, SURFACE_MIN_ROUGHNESS, 1.0);
    float alpha = clamp(shaded.a + fresnel * (1.0 - shaded.a) * (1.0 - roughness), 0.0, 1.0);
    return float4(shaded.rgb, alpha);
}
