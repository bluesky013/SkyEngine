uint VctColumns(uint n) { return 1u << ((firstbithigh(n) + 1u) / 2u); }
uint2 VctPixel(uint3 p, uint n)
{
    uint columns = VctColumns(n);
    return p.xy + uint2(p.z % columns, p.z / columns) * n;
}
uint3 VctCell(uint2 p, uint n)
{
    return uint3(p % n, (p.x / n) + (p.y / n) * VctColumns(n));
}
float4 VctFetchPair(Texture2D<float4> image, float2 uv0, float2 uv1, float blend)
{
    return lerp(image.SampleLevel(gGiSampler, uv0, 0), image.SampleLevel(gGiSampler, uv1, 0), blend);
}
float4 VctSampleLevel(float3 uvw, uint level)
{
    uint n = max(1u, (uint)gSceneGi.vct.y >> level), columns = VctColumns(n);
    float3 p = clamp(uvw * n - 0.5, 0, float(n - 1));
    uint z = (uint)p.z, next = min(z + 1, n - 1);
    float2 extent = float2(n * columns, n * ((n + columns - 1) / columns));
    float2 uv0 = (p.xy + 0.5 + float2(z % columns, z / columns) * n) / extent;
    float2 uv1 = (p.xy + 0.5 + float2(next % columns, next / columns) * n) / extent;
    float blend = frac(p.z);
    switch (level) {
    case 0: return VctFetchPair(gVct0, uv0, uv1, blend);
    case 1: return VctFetchPair(gVct1, uv0, uv1, blend);
    case 2: return VctFetchPair(gVct2, uv0, uv1, blend);
    case 3: return VctFetchPair(gVct3, uv0, uv1, blend);
    case 4: return VctFetchPair(gVct4, uv0, uv1, blend);
    case 5: return VctFetchPair(gVct5, uv0, uv1, blend);
    default: return VctFetchPair(gVct6, uv0, uv1, blend);
    }
}
float3 VctCone(float3 origin, float3 direction)
{
    float cell = gSceneGi.vctExtent.w, distance = 1;
    float3 start = (origin - gSceneGi.originSpacing.xyz) / gSceneGi.vctExtent.xyz;
    float3 delta = direction * cell / gSceneGi.vctExtent.xyz;
    float maxDistance = gSceneGi.countsDistance.w / cell;
    float4 accumulated = 0;
    for (uint step = 0; step < 32 && distance < maxDistance && accumulated.a < 0.98; ++step) {
        float3 uvw = start + delta * distance;
        if (any(uvw < 0) || any(uvw > 1)) break;
        float diameter = max(1.0, distance * 0.8);
        float lod = min(log2(diameter), gSceneGi.vctTracing.y);
        uint level = (uint)lod;
        float4 value = VctSampleLevel(uvw, level);
        // The first step has exact integer LOD and needs only one hierarchy level.
        if (frac(lod) > 0)
            value = lerp(value, VctSampleLevel(uvw, min(level + 1, 6u)), frac(lod));
        accumulated += (1 - accumulated.a) * value;
        distance += max(1.0, diameter * 0.5);
    }
    return accumulated.rgb;
}
float3 SampleSceneVct(float3 position, float3 normal)
{
    float3 uvw = (position - gSceneGi.originSpacing.xyz) / gSceneGi.vctExtent.xyz;
    if (any(uvw < 0) || any(uvw > 1)) return 0;
    float3 tangent = normalize(cross(abs(normal.z) < 0.9 ? float3(0, 0, 1) : float3(0, 1, 0), normal));
    float3 bitangent = cross(normal, tangent);
    float3 origin = position + normal * max(gSceneGi.controls.y, 1.5 * gSceneGi.vctExtent.w);
    float3 sum = VctCone(origin, normal) * 0.25;
    float3 ring0 = tangent * 0.81649658;
    float3 ring1 = (tangent * -0.5 + bitangent * 0.86602540) * 0.81649658;
    float3 ring2 = (tangent * -0.5 - bitangent * 0.86602540) * 0.81649658;
    float3 axis = normal * 0.57735027;
    float weight = gSceneGi.vctTracing.x < 5 ? 0.25 : 0.125;
    sum += (VctCone(origin, axis + ring0) + VctCone(origin, axis + ring1) + VctCone(origin, axis + ring2)) * weight;
    if (gSceneGi.vctTracing.x > 5)
        sum += (VctCone(origin, axis - ring0) + VctCone(origin, axis - ring1) + VctCone(origin, axis - ring2)) * 0.125;
    return max(sum, 0);
}
