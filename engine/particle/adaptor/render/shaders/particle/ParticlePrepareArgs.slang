#include <particle/ParticleCommon.slangh>

[AuroraResource(0, 0, "particle/sim")]
[[vk::binding(0, 0)]] ConstantBuffer<BatchDispatchParams> gBatch
#if !AURORA_TARGET_MSL
    : register(b0, space0)
#endif
;

[AuroraResource(0, 1, "particle/sim")]
[[vk::binding(1, 0)]] StructuredBuffer<float4> gEmitters
#if !AURORA_TARGET_MSL
    : register(t1, space0)
#endif
;

[AuroraResource(0, 2, "particle/sim")]
[[vk::binding(2, 0)]] StructuredBuffer<uint> gWaveIndices
#if !AURORA_TARGET_MSL
    : register(t2, space0)
#endif
;

[AuroraResource(0, 3, "particle/sim")]
[[vk::binding(3, 0)]] StructuredBuffer<float4> gSubLinks
#if !AURORA_TARGET_MSL
    : register(t3, space0)
#endif
;

[AuroraResource(0, 4, "particle/sim")]
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> gCounters
#if !AURORA_TARGET_MSL
    : register(u4, space0)
#endif
;

[AuroraResource(0, 5, "particle/sim")]
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> gIndirectArgs
#if !AURORA_TARGET_MSL
    : register(u5, space0)
#endif
;

[AuroraResource(0, 6, "particle/sim")]
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> gWaveDispatchArgs
#if !AURORA_TARGET_MSL
    : register(u6, space0)
#endif
;

[AuroraResource(0, 7, "particle/sim")]
[[vk::binding(7, 0)]] RWStructuredBuffer<uint4> gGroupMap
#if !AURORA_TARGET_MSL
    : register(u7, space0)
#endif
;

[AuroraResource(0, 8, "particle/sim")]
[[vk::binding(8, 0)]] StructuredBuffer<uint4> gMeshDrawTasks
#if !AURORA_TARGET_MSL
    : register(t8, space0)
#endif
;

[numthreads(64, 1, 1)]
void CSBeginStep(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gBatch.count)
        return;
    uint eIdx  = gWaveIndices[id.x];
    uint cBase = LoadBatchEmitter(gEmitters, eIdx).pool0.z;
    gCounters[cBase + 3u] = 0u;
}

[numthreads(1, 1, 1)]
void CSPrepareSim(uint3 id : SV_DispatchThreadID)
{
    uint totalGroups = 0u;
    uint maxGroups   = max(1u, gBatch.maxGroups);
    for (uint i = 0u; i < gBatch.count; ++i) {
        uint eIdx           = gWaveIndices[i];
        BatchEmitterDesc em = LoadBatchEmitter(gEmitters, eIdx);
        uint cBase          = em.pool0.z;
        uint cap            = em.frame.capacity;
        uint alive          = min(gCounters[cBase + 1u], cap);
        gCounters[cBase + 0u] = min(gCounters[cBase + 0u], cap);
        gCounters[cBase + 1u] = alive;
        gCounters[cBase + 2u] = 0u;

        uint groups = (alive + 63u) / 64u;
        for (uint g = 0u; g < groups && totalGroups < maxGroups; ++g) {
            gGroupMap[totalGroups] = uint4(eIdx, g * 64u, alive, 0u);
            ++totalGroups;
        }
    }
    if (totalGroups == 0u)
        gGroupMap[0] = uint4(PARTICLE_INVALID_SLOT, 0u, 0u, 0u);
    gWaveDispatchArgs[0] = max(1u, totalGroups);
    gWaveDispatchArgs[1] = 1u;
    gWaveDispatchArgs[2] = 1u;
    gWaveDispatchArgs[3] = totalGroups;
}

[numthreads(64, 1, 1)]
void CSBuildDraw(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gBatch.count)
        return;
    uint eIdx           = gWaveIndices[id.x];
    BatchEmitterDesc em = LoadBatchEmitter(gEmitters, eIdx);
    uint cBase          = em.pool0.z;
    uint iBase          = em.pool0.w;
    uint cap            = em.frame.capacity;
    uint aliveOut       = min(gCounters[cBase + 2u], cap);
    gCounters[cBase + 0u] = min(gCounters[cBase + 0u], cap);
    gCounters[cBase + 1u] = aliveOut;
    gCounters[cBase + 2u] = 0u;

    // Sprite indirect draw args at +4.
    gIndirectArgs[iBase + 4u] = 6u;
    gIndirectArgs[iBase + 5u] = aliveOut;
    gIndirectArgs[iBase + 6u] = 0u;
    gIndirectArgs[iBase + 7u] = 0u;
}

[numthreads(64, 1, 1)]
void CSBuildMeshDraw(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gBatch.count)
        return;
    uint4 task = gMeshDrawTasks[id.x]; // counterBase, drawSlot, vertexCount, capacity
    uint alive = min(gCounters[task.x + 1u], task.w);
    uint db    = task.y * 4u;
    gIndirectArgs[db + 0u] = task.z;
    gIndirectArgs[db + 1u] = alive;
    gIndirectArgs[db + 2u] = 0u;
    gIndirectArgs[db + 3u] = 0u;
}

[numthreads(1, 1, 1)]
void CSPrepareEventSpawn(uint3 id : SV_DispatchThreadID)
{
    uint totalGroups = 0u;
    uint maxGroups   = max(1u, gBatch.maxGroups);
    for (uint i = 0u; i < gBatch.count; ++i) {
        BatchSubEmitterLink link = LoadBatchSubLink(gSubLinks, i);
        uint maxEv               = link.rule.eventCount;
        uint srcEvents           = (link.routing.w != 0u) ? min(gCounters[link.routing.y + 3u], maxEv) : maxEv;
        uint perEvent            = max(1u, link.rule.spawnPerEvent);
        uint remGroups           = (totalGroups < maxGroups) ? (maxGroups - totalGroups) : 0u;
        uint maxWork             = min(remGroups, 0x03ffffffu) * 64u;
        if (link.extra.y > 0u)
            maxWork = min(maxWork, link.extra.y);
        uint totalWork = (srcEvents > (maxWork / perEvent)) ? maxWork : (srcEvents * perEvent);
        uint groups    = (totalWork + 63u) / 64u;
        for (uint g = 0u; g < groups && totalGroups < maxGroups; ++g) {
            gGroupMap[totalGroups] = uint4(i, g * 64u, srcEvents, totalWork);
            ++totalGroups;
        }
    }
    if (totalGroups == 0u)
        gGroupMap[0] = uint4(PARTICLE_INVALID_SLOT, 0u, 0u, 0u);
    gWaveDispatchArgs[0] = max(1u, totalGroups);
    gWaveDispatchArgs[1] = 1u;
    gWaveDispatchArgs[2] = 1u;
    gWaveDispatchArgs[3] = totalGroups;
}
