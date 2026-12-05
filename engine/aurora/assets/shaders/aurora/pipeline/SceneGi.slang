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
float4 GiIntegrate(float4 position, bool moments)
{
    uint2 pixel = (uint2)position.xy;
    uint3 counts = GiCounts();
    uint probe = pixel.x / GI_TILE + counts.x * (pixel.y / GI_TILE);
    uint relative = (probe + GiCount() - (uint)gSceneGi.update.x) % GiCount();
    float2 uv = position.xy / float2(counts.x * GI_TILE, counts.y * counts.z * GI_TILE);
    float4 previous = 0;
    if (gSceneGi.update.z > 0.5)
        previous = moments ? gGiDistance.SampleLevel(gGiSampler, uv, 0) : gGiIrradiance.SampleLevel(gGiSampler, uv, 0);
    if (relative >= (uint)gSceneGi.update.y) return previous;
    int2 local = int2(pixel % GI_TILE) - 1;
    // Mirrored edge texels make hardware bilinear filtering continuous across octahedral seams.
    if (local.x < 0 || local.x >= (int)GI_INTERIOR) { local.x = clamp(local.x, 0, (int)GI_INTERIOR - 1); local.y = (int)GI_INTERIOR - 1 - local.y; }
    if (local.y < 0 || local.y >= (int)GI_INTERIOR) { local.y = clamp(local.y, 0, (int)GI_INTERIOR - 1); local.x = (int)GI_INTERIOR - 1 - local.x; }
    float3 direction = GiOctDecode((float2(local) + 0.5) / GI_INTERIOR * 2 - 1);
    float3 sum = 0; float weight = 0; uint backfaces = 0;
    for (uint ray = 0; ray < (uint)gSceneGi.trace.x; ++ray) {
        float4 sample = gGiRays.Load(int3(ray, relative, 0));
        backfaces += sample.a < 0 ? 1 : 0;
        float w = max(0, dot(direction, GiRayDirection(ray)));
        if (moments) w = pow(w, 16);
        float distance = abs(sample.a);
        sum += (moments ? float3(distance, distance * distance, 0) : sample.rgb) * w;
        weight += w;
    }
    float4 current = float4(sum / max(weight, 1e-6), backfaces * 4 < (uint)gSceneGi.trace.x ? 1 : 0);
    float history = gSceneGi.update.z > 0.5 && gSceneGi.update.w < 0.5 && current.a == previous.a ? gSceneGi.controls.z : 0;
    return lerp(current, previous, history);
}
float4 FSIrradiance(float4 position : SV_Position) : SV_Target { return GiIntegrate(position, false); }
float4 FSDistance(float4 position : SV_Position) : SV_Target { return GiIntegrate(position, true); }
