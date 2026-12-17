#include <particle/ParticleCommon.slangh>

[AuroraResource(0, 0, "particle/ribbon")]
[[vk::binding(0, 0)]] ConstantBuffer<BatchDispatchParams> gBatch
#if !AURORA_TARGET_MSL
    : register(b0, space0)
#endif
;

[AuroraResource(0, 1, "particle/ribbon")]
[[vk::binding(1, 0)]] StructuredBuffer<float4> gRibbons
#if !AURORA_TARGET_MSL
    : register(t1, space0)
#endif
;

[AuroraResource(0, 2, "particle/ribbon")]
[[vk::binding(2, 0)]] StructuredBuffer<float4> gStates
#if !AURORA_TARGET_MSL
    : register(t2, space0)
#endif
;

[AuroraResource(0, 3, "particle/ribbon")]
[[vk::binding(3, 0)]] StructuredBuffer<uint> gAlive0
#if !AURORA_TARGET_MSL
    : register(t3, space0)
#endif
;

[AuroraResource(0, 4, "particle/ribbon")]
[[vk::binding(4, 0)]] StructuredBuffer<uint> gAlive1
#if !AURORA_TARGET_MSL
    : register(t4, space0)
#endif
;

[AuroraResource(0, 5, "particle/ribbon")]
[[vk::binding(5, 0)]] StructuredBuffer<uint> gCounters
#if !AURORA_TARGET_MSL
    : register(t5, space0)
#endif
;

[AuroraResource(0, 6, "particle/ribbon")]
[[vk::binding(6, 0)]] RWStructuredBuffer<uint4> gTrailMeta
#if !AURORA_TARGET_MSL
    : register(u6, space0)
#endif
;

[AuroraResource(0, 7, "particle/ribbon")]
[[vk::binding(7, 0)]] RWStructuredBuffer<float4> gTrailPoints
#if !AURORA_TARGET_MSL
    : register(u7, space0)
#endif
;

[AuroraResource(0, 8, "particle/ribbon")]
[[vk::binding(8, 0)]] RWStructuredBuffer<float4> gRibbonSegments
#if !AURORA_TARGET_MSL
    : register(u8, space0)
#endif
;

[AuroraResource(0, 9, "particle/ribbon")]
[[vk::binding(9, 0)]] RWStructuredBuffer<uint> gRibbonDrawArgs
#if !AURORA_TARGET_MSL
    : register(u9, space0)
#endif
;

[AuroraResource(0, 10, "particle/ribbon")]
[[vk::binding(10, 0)]] RWStructuredBuffer<uint> gRibbonDispatchArgs
#if !AURORA_TARGET_MSL
    : register(u10, space0)
#endif
;

[AuroraResource(0, 11, "particle/ribbon")]
[[vk::binding(11, 0)]] RWStructuredBuffer<uint4> gGroupMap
#if !AURORA_TARGET_MSL
    : register(u11, space0)
#endif
;

[AuroraResource(0, 12, "particle/ribbon")]
[[vk::binding(12, 0)]] StructuredBuffer<uint4> gGroupMapRead
#if !AURORA_TARGET_MSL
    : register(t12, space0)
#endif
;

[numthreads(64, 1, 1)]
void CSClearTrails(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    if (groupId.x >= gBatch.count)
        return;
    uint4 task = gGroupMapRead[groupId.x];
    if (task.x == PARTICLE_INVALID_SLOT)
        return;

    BatchRibbonDesc rb = LoadBatchRibbon(gRibbons, task.x);
    uint idx           = task.y + localId.x;
    uint cap           = rb.counts.x;
    uint maxPoints     = clamp(rb.counts.y, 2u, 32u);
    uint metaBase      = rb.ribbonPool.x;
    uint pointsBase    = rb.ribbonPool.y;
    uint drawSlot      = rb.ribbonPool.w;

    if (idx < cap) {
        gTrailMeta[metaBase + idx]                 = uint4(0u, 0u, 0u, 0u);
        uint ptBase                                = pointsBase + idx * maxPoints;
        gTrailPoints[(ptBase + 0u) * 2u + 0u]      = float4(0, 0, 0, 0);
        gTrailPoints[(ptBase + 0u) * 2u + 1u]      = float4(0, 0, 0, 0);
    }
    if (idx == 0u) {
        uint db = drawSlot * 4u;
        gRibbonDrawArgs[db + 0u] = 6u;
        gRibbonDrawArgs[db + 1u] = 0u;
        gRibbonDrawArgs[db + 2u] = 0u;
        gRibbonDrawArgs[db + 3u] = 0u;
    }
}

[numthreads(1, 1, 1)]
void CSPrepareRibbon(uint3 id : SV_DispatchThreadID)
{
    uint totalGroups = 0u;
    uint maxGroups   = max(1u, gBatch.maxGroups);
    for (uint r = 0u; r < gBatch.count; ++r) {
        BatchRibbonDesc rb = LoadBatchRibbon(gRibbons, r);
        uint cap           = rb.counts.x;
        uint cBase         = rb.pool.z;
        uint drawSlot      = rb.ribbonPool.w;
        uint db            = drawSlot * 4u;
        gRibbonDrawArgs[db + 0u] = 6u;
        gRibbonDrawArgs[db + 1u] = 0u;
        gRibbonDrawArgs[db + 2u] = 0u;
        gRibbonDrawArgs[db + 3u] = 0u;

        uint alive  = min(gCounters[cBase + 1u], cap);
        uint groups = (alive + 63u) / 64u;
        for (uint g = 0u; g < groups && totalGroups < maxGroups; ++g) {
            gGroupMap[totalGroups] = uint4(r, g * 64u, alive, 0u);
            ++totalGroups;
        }
    }
    if (totalGroups == 0u)
        gGroupMap[0] = uint4(PARTICLE_INVALID_SLOT, 0u, 0u, 0u);
    gRibbonDispatchArgs[0] = max(1u, totalGroups);
    gRibbonDispatchArgs[1] = 1u;
    gRibbonDispatchArgs[2] = 1u;
    gRibbonDispatchArgs[3] = totalGroups;
}

[numthreads(64, 1, 1)]
void CSUpdateAndBuildRibbon(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    if (groupId.x >= gBatch.maxGroups)
        return;
    uint4 task = gGroupMapRead[groupId.x];
    if (task.x == PARTICLE_INVALID_SLOT)
        return;

    uint tid        = task.y + localId.x;
    uint aliveCount = task.z;
    if (tid >= aliveCount)
        return;

    BatchRibbonDesc rb = LoadBatchRibbon(gRibbons, task.x);
    uint capacity      = rb.counts.x;
    uint maxPoints     = clamp(rb.counts.y, 2u, 32u);
    bool isLocal       = (rb.counts.z != 0u);
    bool doUpdate      = (rb.counts.w != 0u);
    uint stateBase     = rb.pool.x;
    uint indexBase     = rb.pool.y;
    uint pingPong      = rb.pool.w;
    uint metaBase      = rb.ribbonPool.x;
    uint pointsBase    = rb.ribbonPool.y;
    uint segmentsBase  = rb.ribbonPool.z;
    uint drawSlot      = rb.ribbonPool.w;

    uint slot = (pingPong == 0u) ? gAlive0[indexBase + tid] : gAlive1[indexBase + tid];
    if (slot >= capacity)
        return;

    ParticleStateGpu p = LoadParticleStateRO(gStates, stateBase + slot);
    float3 worldPos    = isLocal ? mul(rb.emitterToWorld, float4(p.position, 1.0)).xyz : p.position;
    float3 worldVel    = isLocal ? mul(rb.emitterToWorld, float4(p.velocity, 0.0)).xyz : p.velocity;

    uint4 meta     = gTrailMeta[metaBase + slot];
    uint  lastSeed = meta.x;
    float lastAge  = asfloat(meta.y);
    uint  headIdx  = meta.z % maxPoints;
    uint  count    = min(meta.w, maxPoints);
    uint  ptBase   = pointsBase + slot * maxPoints;

    if (doUpdate) {
        bool reset = (count == 0u) || (p.seed != lastSeed) || (p.age + 1e-4 < lastAge);
        if (reset) {
            float speed2 = dot(worldVel, worldVel);
            if (speed2 > 1e-4) {
                float3 backPos = worldPos - worldVel * 0.025;
                gTrailPoints[(ptBase + 0u) * 2u + 0u] = float4(backPos, p.size);
                gTrailPoints[(ptBase + 0u) * 2u + 1u] = p.color;
                gTrailPoints[(ptBase + 1u) * 2u + 0u] = float4(worldPos, p.size);
                gTrailPoints[(ptBase + 1u) * 2u + 1u] = p.color;
                headIdx = 1u;
                count   = 2u;
            } else {
                gTrailPoints[(ptBase + 0u) * 2u + 0u] = float4(worldPos, p.size);
                gTrailPoints[(ptBase + 0u) * 2u + 1u] = p.color;
                headIdx = 0u;
                count   = 1u;
            }
        } else {
            float3 lastPos = gTrailPoints[(ptBase + headIdx) * 2u + 0u].xyz;
            float3 diff    = worldPos - lastPos;
            float  d2      = dot(diff, diff);
            if (d2 >= rb.cfg0.y || count < 2u) {
                headIdx = (headIdx + 1u) % maxPoints;
                count   = min(count + 1u, maxPoints);
            }
            gTrailPoints[(ptBase + headIdx) * 2u + 0u] = float4(worldPos, p.size);
            gTrailPoints[(ptBase + headIdx) * 2u + 1u] = p.color;
        }
        gTrailMeta[metaBase + slot] = uint4(p.seed, asuint(p.age), headIdx, count);
    }

    if (count < 2u)
        return;

    uint oldest = (headIdx + maxPoints + 1u - count) % maxPoints;
    float3 ptsPos[32];
    float  arcDist[32];
    for (uint i = 0u; i < count; ++i) {
        uint ringIdx = (oldest + i) % maxPoints;
        ptsPos[i]    = gTrailPoints[(ptBase + ringIdx) * 2u + 0u].xyz;
    }

    arcDist[count - 1u] = 0.0;
    for (int k = int(count) - 2; k >= 0; --k)
        arcDist[k] = arcDist[k + 1] + length(ptsPos[k + 1] - ptsPos[k]);

    uint segCount = count - 1u;
    uint maxSegs  = capacity * (maxPoints - 1u);
    uint baseSeg  = 0u;
    InterlockedAdd(gRibbonDrawArgs[drawSlot * 4u + 1u], segCount, baseSeg);
    if (baseSeg >= maxSegs)
        return;

    float baseHalfW     = max(0.002, rb.cfg0.x);
    float widthTaper    = rb.cfg0.z;
    float alphaTaper    = rb.cfg0.w;
    uint  uvMode        = uint(rb.cfg1.x + 0.5);
    float invTileLen    = 1.0 / max(0.01, rb.cfg1.y);
    float uvScroll      = rb.cfg1.z;
    float emissiveScale = rb.cfg1.w;
    float invDenom      = 1.0 / float(segCount);

    for (uint i = 0u; i < segCount; ++i) {
        uint segIdx = baseSeg + i;
        if (segIdx >= maxSegs)
            break;

        uint rA = (oldest + i) % maxPoints;
        uint rB = (oldest + i + 1u) % maxPoints;
        float4 colA = gTrailPoints[(ptBase + rA) * 2u + 1u];
        float4 colB = gTrailPoints[(ptBase + rB) * 2u + 1u];

        float3 prevA = ptsPos[i > 0u ? i - 1u : 0u];
        float3 nextA = ptsPos[i + 1u];
        float3 prevB = ptsPos[i];
        float3 nextB = ptsPos[i + 2u < count ? i + 2u : count - 1u];
        float3 tanA  = SafeNorm(nextA - prevA, float3(0, 1, 0));
        float3 tanB  = SafeNorm(nextB - prevB, float3(0, 1, 0));

        float fracA      = 1.0 - float(i) * invDenom;
        float fracB      = 1.0 - float(i + 1u) * invDenom;
        float lifeRatioA = saturate(1.0 - fracA);
        float lifeRatioB = saturate(1.0 - fracB);

        float wPowA = (lifeRatioA > 0.0) ? pow(lifeRatioA, widthTaper) : 0.0;
        float wPowB = (lifeRatioB > 0.0) ? pow(lifeRatioB, widthTaper) : 0.0;
        float hwA   = (widthTaper <= 0.001) ? baseHalfW : baseHalfW * (0.04 + 0.96 * wPowA);
        float hwB   = (widthTaper <= 0.001) ? baseHalfW : baseHalfW * (0.04 + 0.96 * wPowB);
        float fadeA = (alphaTaper <= 0.001) ? 1.0 : ((lifeRatioA > 0.0) ? pow(lifeRatioA, alphaTaper) : 0.0);
        float fadeB = (alphaTaper <= 0.001) ? 1.0 : ((lifeRatioB > 0.0) ? pow(lifeRatioB, alphaTaper) : 0.0);

        float uA = fracA + uvScroll;
        float uB = fracB + uvScroll;
        if (uvMode == 1u) {
            uA = arcDist[i] * invTileLen + uvScroll;
            uB = arcDist[i + 1u] * invTileLen + uvScroll;
        } else if (uvMode == 2u) {
            uA = float(segCount - i) + uvScroll;
            uB = float(segCount - (i + 1u)) + uvScroll;
        }

        uint sb = (segmentsBase + segIdx) * 6u;
        gRibbonSegments[sb + 0u] = float4(ptsPos[i], hwA);
        gRibbonSegments[sb + 1u] = float4(ptsPos[i + 1u], hwB);
        gRibbonSegments[sb + 2u] = float4(tanA, uA);
        gRibbonSegments[sb + 3u] = float4(tanB, uB);
        gRibbonSegments[sb + 4u] = float4(colA.rgb * (fadeA * emissiveScale), colA.a * fadeA);
        gRibbonSegments[sb + 5u] = float4(colB.rgb * (fadeB * emissiveScale), colB.a * fadeB);
    }
}
