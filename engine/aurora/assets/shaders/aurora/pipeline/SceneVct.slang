#include <aurora/pipeline/SceneGiCommon.slang>
#include <aurora/materials/SurfaceLighting.slang>
#include <aurora/pipeline/SceneGiTrace.slang>

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
}
bool VctBox(float3 center, float3 halfSize, float3 low, float3 high)
{
    return all(center + halfSize >= low) && all(center - halfSize <= high);
}
bool VctAxis(float3 axis, float3 a, float3 b, float3 c, float3 halfSize)
{
    float radius = dot(abs(axis), halfSize);
    float3 p = float3(dot(axis, a), dot(axis, b), dot(axis, c));
    return min(p.x, min(p.y, p.z)) <= radius && max(p.x, max(p.y, p.z)) >= -radius;
}
bool VctTriangle(float3 a, float3 b, float3 c, float3 halfSize)
{
    if (!VctBox(0, halfSize, min(a, min(b, c)), max(a, max(b, c)))) return false;
    float3 edges[3] = {b - a, c - b, a - c};
    if (!VctAxis(cross(edges[0], edges[1]), a, b, c, halfSize)) return false;
    for (uint i = 0; i < 3; ++i) {
        float3 e = edges[i];
        if (!VctAxis(float3(0, -e.z, e.y), a, b, c, halfSize) ||
            !VctAxis(float3(e.z, 0, -e.x), a, b, c, halfSize) ||
            !VctAxis(float3(-e.y, e.x, 0), a, b, c, halfSize)) return false;
    }
    return true;
}
float3 VctWorld(uint instance, float3 point)
{
    return float3(dot(gVctTransforms[instance * 3], float4(point, 1)),
                  dot(gVctTransforms[instance * 3 + 1], float4(point, 1)),
                  dot(gVctTransforms[instance * 3 + 2], float4(point, 1)));
}
void VctMesh(uint instance, float3 center, float3 halfSize, inout float closest, inout float4 surface)
{
    float4 r0 = gGiInstances[instance * 5], r1 = gGiInstances[instance * 5 + 1], r2 = gGiInstances[instance * 5 + 2];
    float3 local = float3(dot(r0, float4(center, 1)), dot(r1, float4(center, 1)), dot(r2, float4(center, 1)));
    float3 localHalf = float3(dot(abs(r0.xyz), halfSize), dot(abs(r1.xyz), halfSize), dot(abs(r2.xyz), halfSize));
    uint nodeBase = (uint)gGiInstances[instance * 5 + 3].w;
    uint triangleBase = (uint)gGiInstances[instance * 5 + 4].x;
    uint stack[64]; uint size = 1; stack[0] = 0;
    while (size != 0) {
        uint node = nodeBase + stack[--size];
        float4 low = gGiNodes[node * 3], high = gGiNodes[node * 3 + 1];
        if (!VctBox(local, localHalf, low.xyz, high.xyz)) continue;
        uint count = (uint)gGiNodes[node * 3 + 2].x;
        if (count == 0) {
            stack[size++] = (uint)high.w; stack[size++] = (uint)low.w;
        } else {
            for (uint t = (uint)low.w; t < (uint)low.w + count; ++t) {
                uint triangle = triangleBase + t;
                float3 a = VctWorld(instance, gGiTriangles[triangle * 3].xyz) - center;
                float3 b = VctWorld(instance, gGiTriangles[triangle * 3 + 1].xyz) - center;
                float3 c = VctWorld(instance, gGiTriangles[triangle * 3 + 2].xyz) - center;
                if (!VctTriangle(a, b, c, halfSize)) continue;
                float3 normal = GiWorldNormal(gGiTriangles[triangle * 3].xyz, gGiTriangles[triangle * 3 + 1].xyz,
                    gGiTriangles[triangle * 3 + 2].xyz, r0.xyz, r1.xyz, r2.xyz);
                if (!any(normal)) continue;
                float offset = dot(a, normal);
                [branch]
                if (abs(offset) > closest) continue;
                uint3 rgb = (uint3)round(saturate(gGiInstances[instance * 5 + 3].rgb) * 255);
                float4 candidate = float4(GiOctEncode(normal), float(rgb.x | (rgb.y << 8) | (rgb.z << 16)), offset / gSceneGi.vctExtent.w + 2);
                // Coplanar ties must not depend on TLAS traversal or transient instance packing order.
                bool earlier = candidate.z < surface.z || (candidate.z == surface.z &&
                    (candidate.x < surface.x || (candidate.x == surface.x &&
                    (candidate.y < surface.y || (candidate.y == surface.y && candidate.w < surface.w)))));
                if (abs(offset) == closest && !earlier) continue;
                closest = abs(offset);
                surface = candidate;
            }
        }
    }
}
float4 FSVoxelize(float4 position : SV_Position) : SV_Target
{
    uint n = (uint)gSceneGi.vct.z;
    uint3 cell = VctCell((uint2)position.xy, n);
    float3 center = gSceneGi.originSpacing.xyz + (float3(cell) + 0.5) * gSceneGi.vctExtent.xyz / n;
    float3 halfSize = gSceneGi.vctExtent.xyz / (2 * n);
    float4 surface = 0;
    if (gSceneGi.trace.z == 0) return surface;
    float closest = 1e30;
    uint stack[64]; uint size = 1; stack[0] = 0;
    while (size != 0) {
        uint node = stack[--size];
        float4 low = gGiNodes[node * 3], high = gGiNodes[node * 3 + 1];
        if (!VctBox(center, halfSize, low.xyz, high.xyz)) continue;
        uint count = (uint)gGiNodes[node * 3 + 2].x;
        if (count == 0) {
            stack[size++] = (uint)high.w; stack[size++] = (uint)low.w;
        } else {
            for (uint i = (uint)low.w; i < (uint)low.w + count; ++i) VctMesh(i, center, halfSize, closest, surface);
        }
    }
    return surface;
}
float4 FSRelight(float4 position : SV_Position) : SV_Target
{
    float4 surface = gVctSource.Load(int3((int2)position.xy, 0));
    if (surface.w == 0) return 0;
    uint n = (uint)gSceneGi.vct.z;
    float3 normal = GiOctDecode(surface.xy);
    float3 point = gSceneGi.originSpacing.xyz + (float3(VctCell((uint2)position.xy, n)) + 0.5) * gSceneGi.vctExtent.xyz / n;
    point += normal * ((surface.w - 2) * gSceneGi.vctExtent.w);
    uint packed = (uint)surface.z;
    float3 albedo = float3(packed & 255, (packed >> 8) & 255, (packed >> 16) & 255) / 255;
    float3 radiance = GiSurfaceRadiance(point, normal, albedo, SURFACE_DIFFUSE_AVERAGE_TRANSMISSION);
    return float4(radiance, 1);
}
float4 FSFilter(float4 position : SV_Position) : SV_Target
{
    uint n = (uint)gSceneGi.vct.z, source = (uint)gSceneGi.vct.w;
    uint3 cell = VctCell((uint2)position.xy, n);
    if (source == 1) return gVctSource.Load(int3(0, 0, 0));
    float4 sum = 0;
    for (uint i = 0; i < 8; ++i) {
        uint3 offset = uint3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        sum += gVctSource.Load(int3(VctPixel(cell * 2 + offset, source), 0));
    }
    return sum / 8;
}
