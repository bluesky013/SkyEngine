#include <aurora/pipeline/SceneGiPass.slangh>

static const float GI_PI = 3.14159265359;
static const uint GI_TILE = 8;
static const uint GI_INTERIOR = 6;

float2 GiSign(float2 v) { return float2(v.x >= 0 ? 1 : -1, v.y >= 0 ? 1 : -1); }
float2 GiOctEncode(float3 v)
{
    v /= max(abs(v.x) + abs(v.y) + abs(v.z), 1e-8);
    return v.z >= 0 ? v.xy : (1 - abs(v.yx)) * GiSign(v.xy);
}
float3 GiOctDecode(float2 p)
{
    float3 v = float3(p, 1 - abs(p.x) - abs(p.y));
    if (v.z < 0) v.xy = (1 - abs(v.yx)) * GiSign(v.xy);
    return normalize(v);
}
uint3 GiCounts() { return (uint3)gSceneGi.countsDistance.xyz; }
uint GiCount() { uint3 c = GiCounts(); return c.x * c.y * c.z; }
uint3 GiCoordinates(uint index)
{
    uint3 c = GiCounts();
    return uint3(index % c.x, (index / c.x) % c.y, index / (c.x * c.y));
}
uint GiIndex(uint3 p) { uint3 c = GiCounts(); return p.x + c.x * (p.y + c.y * p.z); }
float3 GiPosition(uint index) { return gSceneGi.originSpacing.xyz + float3(GiCoordinates(index)) * gSceneGi.originSpacing.w; }
float2 GiUv(uint index, float3 direction)
{
    uint3 c = GiCounts();
    float2 tile = float2(index % c.x, index / c.x);
    return (tile * GI_TILE + 1 + (GiOctEncode(direction) * 0.5 + 0.5) * GI_INTERIOR) / float2(c.x * GI_TILE, c.y * c.z * GI_TILE);
}
float3 GiRayDirection(uint ray)
{
    float z = 1 - 2 * (ray + 0.5) / gSceneGi.trace.x;
    float angle = 2.39996322973 * ray + gSceneGi.trace.y;
    float r = sqrt(max(0, 1 - z * z));
    return float3(r * cos(angle), r * sin(angle), z);
}
#include <aurora/pipeline/SceneVctCommon.slang>
float3 SampleSceneGi(float3 position, float3 normal)
{
    if (gSceneGi.controls.x <= 0) return 0;
    if (gSceneGi.vct.x > 0.5) return SampleSceneVct(position, normal) * gSceneGi.controls.x;
    uint3 counts = GiCounts();
    float3 grid = (position - gSceneGi.originSpacing.xyz) / gSceneGi.originSpacing.w;
    if (any(grid < 0) || any(grid > float3(counts - 1))) return 0;
    uint3 base = min((uint3)floor(grid), counts - 2);
    float3 fraction = saturate(grid - base);
    float3 biased = position + normal * gSceneGi.controls.y;
    float3 sum = 0;
    float total = 0;
    for (uint corner = 0; corner < 8; ++corner) {
        uint3 offset = uint3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
        uint probe = GiIndex(base + offset);
        float3 delta = biased - GiPosition(probe);
        float distance = length(delta);
        float3 direction = distance > 1e-5 ? delta / distance : normal;
        float4 irradiance = gGiIrradiance.SampleLevel(gGiSampler, GiUv(probe, normal), 0);
        float2 moments = gGiDistance.SampleLevel(gGiSampler, GiUv(probe, direction), 0).xy;
        float variance = max(moments.y - moments.x * moments.x, 1e-4);
        float difference = max(0, distance - moments.x);
        float visibility = difference == 0 ? 1 : pow(variance / (variance + difference * difference), 3);
        float facing = pow(saturate(dot(-direction, normal) * 0.5 + 0.5), 2) + 0.05;
        float3 tri = lerp(1 - fraction, fraction, float3(offset));
        float weight = tri.x * tri.y * tri.z * facing * max(visibility, 1e-5) * irradiance.a;
        sum += irradiance.rgb * weight;
        total += weight;
    }
    return total > 1e-6 ? max(sum / total, 0) * gSceneGi.controls.x : float3(0);
}
