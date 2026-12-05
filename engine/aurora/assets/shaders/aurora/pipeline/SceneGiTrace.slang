static const float GI_FLOAT_ERROR = 4.76837158203125e-7;

bool GiBox(float3 origin, float3 direction, float3 low, float3 high, float maximum)
{
    float near = 0, far = maximum;
    for (uint axis = 0; axis < 3; ++axis) {
        if (direction[axis] == 0) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) return false;
        } else {
            float a = (low[axis] - origin[axis]) / direction[axis];
            float b = (high[axis] - origin[axis]) / direction[axis];
            near = max(near, min(a, b)); far = min(far, max(a, b));
            if (near > far) return false;
        }
    }
    return true;
}
bool GiTraceMesh(uint instance, float3 origin, float3 direction, float minimum, bool anyHit, inout float distance, out uint hit, out bool front)
{
    hit = 0xffffffff; front = true;
    float4 r0 = gGiInstances[instance * 5], r1 = gGiInstances[instance * 5 + 1], r2 = gGiInstances[instance * 5 + 2];
    origin = float3(dot(r0, float4(origin, 1)), dot(r1, float4(origin, 1)), dot(r2, float4(origin, 1)));
    // Keep the transformed direction unnormalized so t remains a world-space distance under scale.
    direction = float3(dot(r0.xyz, direction), dot(r1.xyz, direction), dot(r2.xyz, direction));
    uint nodeBase = (uint)gGiInstances[instance * 5 + 3].w;
    uint triangleBase = (uint)gGiInstances[instance * 5 + 4].x;
    // Core BVH construction caps depth at 48, below this traversal stack capacity.
    uint stack[64]; uint size = 1; stack[0] = 0;
    while (size != 0) {
        uint node = nodeBase + stack[--size];
        float4 low = gGiNodes[node * 3], high = gGiNodes[node * 3 + 1];
        uint count = (uint)gGiNodes[node * 3 + 2].x;
        if (!GiBox(origin, direction, low.xyz, high.xyz, distance)) continue;
        if (count == 0) {
            stack[size++] = (uint)high.w;
            stack[size++] = (uint)low.w;
        } else {
            for (uint index = (uint)low.w; index < (uint)low.w + count; ++index) {
                uint triangle = triangleBase + index;
                float3 a = gGiTriangles[triangle * 3].xyz;
                float3 e1 = gGiTriangles[triangle * 3 + 1].xyz - a;
                float3 e2 = gGiTriangles[triangle * 3 + 2].xyz - a;
                float3 p = cross(direction, e2);
                float determinant = dot(e1, p);
                // Relative roundoff bound: local directions retain the world-distance parameter.
                if (abs(determinant) <= GI_FLOAT_ERROR * dot(abs(e1), abs(p))) continue;
                float3 delta = origin - a;
                float u = dot(delta, p) / determinant;
                float3 q = cross(delta, e1);
                float v = dot(direction, q) / determinant;
                float t = dot(e2, q) / determinant;
                // Dimensionless edge tolerance keeps shared-edge shadow rays from falling through both triangles.
                if (u >= -GI_FLOAT_ERROR && v >= -GI_FLOAT_ERROR && u + v <= 1 + GI_FLOAT_ERROR && t >= minimum && t < distance) {
                    distance = t; hit = triangle; front = determinant > 0;
                    if (anyHit) return true;
                }
            }
        }
    }
    return hit != 0xffffffff;
}
bool GiTrace(float3 origin, float3 direction, float minimum, bool anyHit, inout float distance, out uint hit, out uint instance, out bool front)
{
    hit = 0xffffffff; instance = 0xffffffff; front = true;
    if (gSceneGi.trace.z == 0) return false;
    // TLAS and BLAS use separate stacks; each Core BVH is bounded to depth 48.
    uint stack[64]; uint size = 1; stack[0] = 0;
    while (size != 0) {
        uint node = stack[--size];
        float4 low = gGiNodes[node * 3], high = gGiNodes[node * 3 + 1];
        uint count = (uint)gGiNodes[node * 3 + 2].x;
        if (!GiBox(origin, direction, low.xyz, high.xyz, distance)) continue;
        if (count == 0) {
            stack[size++] = (uint)high.w;
            stack[size++] = (uint)low.w;
        } else {
            for (uint index = (uint)low.w; index < (uint)low.w + count; ++index) {
                uint localHit; bool localFront;
                if (GiTraceMesh(index, origin, direction, minimum, anyHit, distance, localHit, localFront)) {
                    hit = localHit; instance = index; front = localFront;
                    if (anyHit) return true;
                }
            }
        }
    }
    return hit != 0xffffffff;
}

float3 GiWorldNormal(float3 a, float3 b, float3 c, float3 inverse0, float3 inverse1, float3 inverse2)
{
    float3 normal = cross(b - a, c - a);
    float scale = max(abs(normal.x), max(abs(normal.y), abs(normal.z)));
    if (scale == 0) return 0;
    normal /= scale;
    normal = inverse0 * normal.x + inverse1 * normal.y + inverse2 * normal.z;
    // Rescale before squaring so asset units cannot underflow/overflow normal length.
    scale = max(abs(normal.x), max(abs(normal.y), abs(normal.z)));
    return scale > 0 ? normalize(normal / scale) : float3(0);
}

float3 GiSurfaceRadiance(float3 point, float3 normal, float3 albedo, float outgoingTransmission)
{
    float3 radiance = 0;
    for (uint i = 0; i < (uint)gSceneGi.lightCount.x; ++i) {
        float kind = gSceneGi.directions[i].w;
        float3 delta = gSceneGi.positions[i].xyz - point;
        float d2 = dot(delta, delta), d = sqrt(d2);
        float3 light = kind == 1 ? -gSceneGi.directions[i].xyz : delta / max(d, 1e-5);
        float cosine = saturate(dot(normal, light));
        if (cosine <= 0) continue;
        bool physical = gSceneGi.cones[i].z > 0.5;
        float attenuation = kind == 1 ? 1 : physical ? SurfacePunctualAttenuation(d2, gSceneGi.positions[i].w)
            : pow(saturate(1 - d / max(gSceneGi.positions[i].w, 1e-5)), 2);
        if (kind == 2) attenuation *= saturate((dot(-light, gSceneGi.directions[i].xyz) - gSceneGi.cones[i].y) /
                                             max(gSceneGi.cones[i].x - gSceneGi.cones[i].y, 1e-5));
        if (attenuation <= 0) continue;
        float shadowDistance = kind == 1 ? gSceneGi.countsDistance.w : max(0, d - 0.002);
        uint blocker, blockerInstance; bool shadowFront;
        if (GiTrace(point + normal * 0.002, light, 0.001, true, shadowDistance, blocker, blockerInstance, shadowFront)) continue;
        float scale = physical ? gSceneGi.cones[i].w : GI_PI;
        radiance += albedo * gSceneGi.colors[i].rgb * (gSceneGi.colors[i].w * scale * cosine * attenuation / GI_PI)
            * SurfaceDiffuseTransmission(cosine) * outgoingTransmission;
    }
    return radiance;
}
