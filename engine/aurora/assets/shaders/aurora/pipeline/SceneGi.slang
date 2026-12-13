#include <aurora/pipeline/SceneGiCommon.slang>
#include <aurora/materials/SurfaceLighting.slang>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
}
#include <aurora/pipeline/SceneGiTrace.slang>
float4 FSTrace(float4 position : SV_Position) : SV_Target
{
    uint ray = (uint)position.x, row = (uint)position.y;
    uint probe = ((uint)gSceneGi.update.x + row) % GiCount();
    float3 origin = GiPosition(probe), direction = GiRayDirection(ray);
    float distance = gSceneGi.countsDistance.w;
    uint hit, instance; bool front;
    if (!GiTrace(origin, direction, 0.001, false, distance, hit, instance, front)) return float4(0, 0, 0, distance);
    if (!front) return float4(0, 0, 0, -distance);
    float3 a = gGiTriangles[hit * 3].xyz, b = gGiTriangles[hit * 3 + 1].xyz, c = gGiTriangles[hit * 3 + 2].xyz;
    float3 normal = GiWorldNormal(a, b, c, gGiInstances[instance * 5].xyz,
        gGiInstances[instance * 5 + 1].xyz, gGiInstances[instance * 5 + 2].xyz);
    if (!any(normal)) return float4(0, 0, 0, -distance);
    float3 point = origin + direction * distance;
    float3 albedo = gGiInstances[instance * 5 + 3].rgb;
    float3 radiance = GiSurfaceRadiance(point, normal, albedo, SurfaceDiffuseTransmission(saturate(dot(normal, -direction))));
    return float4(radiance, distance);
}
float4 FSVctVisibility(float4 position : SV_Position) : SV_Target
{
    uint probe = ((uint)gSceneGi.update.x + (uint)position.y) % GiCount();
    float distance = gSceneGi.countsDistance.w;
    uint hit, instance; bool front;
    bool found = GiTrace(GiPosition(probe), GiRayDirection((uint)position.x), 0.001, false, distance, hit, instance, front);
    return float4(0, 0, 0, found && !front ? -distance : distance);
}
float4 FSVctTrace(float4 position : SV_Position) : SV_Target
{
    uint probe = ((uint)gSceneGi.update.x + (uint)position.y) % GiCount();
    float distance = gGiRays.Load(int3((uint2)position.xy, 0)).a;
    float3 radiance = distance < 0 ? float3(0) : VctCone(GiPosition(probe), GiRayDirection((uint)position.x));
    return float4(radiance, distance);
}
struct FSIntegrateOut {
    float4 irradiance : SV_Target0;
    float4 distance   : SV_Target1;
};
FSIntegrateOut FSIntegrate(float4 position : SV_Position)
{
    uint2 pixel = (uint2)position.xy;
    uint3 counts = GiCounts();
    uint probe = pixel.x / GI_TILE + counts.x * (pixel.y / GI_TILE);
    uint relative = (probe + GiCount() - (uint)gSceneGi.update.x) % GiCount();
    float2 uv = position.xy / float2(counts.x * GI_TILE, counts.y * counts.z * GI_TILE);
    float4 prevIrr = 0, prevDist = 0;
    if (gSceneGi.update.z > 0.5) {
        prevIrr = gGiIrradiance.SampleLevel(gGiSampler, uv, 0);
        prevDist = gGiDistance.SampleLevel(gGiSampler, uv, 0);
    }
    FSIntegrateOut result;
    if (relative >= (uint)gSceneGi.update.y) {
        result.irradiance = prevIrr;
        result.distance = prevDist;
        return result;
    }
    int2 local = int2(pixel % GI_TILE) - 1;
    // Mirrored edge texels make hardware bilinear filtering continuous across octahedral seams.
    if (local.x < 0 || local.x >= (int)GI_INTERIOR) { local.x = clamp(local.x, 0, (int)GI_INTERIOR - 1); local.y = (int)GI_INTERIOR - 1 - local.y; }
    if (local.y < 0 || local.y >= (int)GI_INTERIOR) { local.y = clamp(local.y, 0, (int)GI_INTERIOR - 1); local.x = (int)GI_INTERIOR - 1 - local.x; }
    float3 direction = GiOctDecode((float2(local) + 0.5) / GI_INTERIOR * 2 - 1);
    float3 sumIrr = 0, sumDist = 0;
    float weightIrr = 0, weightDist = 0;
    uint backfaces = 0;
    for (uint ray = 0; ray < (uint)gSceneGi.trace.x; ++ray) {
        float4 sample = gGiRays.Load(int3(ray, relative, 0));
        backfaces += sample.a < 0 ? 1 : 0;
        float wIrr = max(0, dot(direction, GiRayDirection(ray)));
        float wDist = pow(wIrr, 16);
        float distance = abs(sample.a);
        sumIrr += sample.rgb * wIrr;
        weightIrr += wIrr;
        sumDist += float3(distance, distance * distance, 0) * wDist;
        weightDist += wDist;
    }
    float valid = backfaces * 4 < (uint)gSceneGi.trace.x ? 1 : 0;
    float4 curIrr = float4(sumIrr / max(weightIrr, 1e-6), valid);
    float4 curDist = float4(sumDist / max(weightDist, 1e-6), valid);
    float histIrr = gSceneGi.update.z > 0.5 && gSceneGi.update.w < 0.5 && curIrr.a == prevIrr.a ? gSceneGi.controls.z : 0;
    float histDist = gSceneGi.update.z > 0.5 && gSceneGi.update.w < 0.5 && curDist.a == prevDist.a ? gSceneGi.controls.z : 0;
    result.irradiance = lerp(curIrr, prevIrr, histIrr);
    result.distance = lerp(curDist, prevDist, histDist);
    return result;
}
