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
[[vk::binding(2, 0)]] StructuredBuffer<uint4> gGroupMap
#if !AURORA_TARGET_MSL
    : register(t2, space0)
#endif
;

[AuroraResource(0, 3, "particle/sim")]
[[vk::binding(3, 0)]] RWStructuredBuffer<float4> gStates
#if !AURORA_TARGET_MSL
    : register(u3, space0)
#endif
;

[AuroraResource(0, 4, "particle/sim")]
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> gFreeList
#if !AURORA_TARGET_MSL
    : register(u4, space0)
#endif
;

[AuroraResource(0, 5, "particle/sim")]
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> gAlive0
#if !AURORA_TARGET_MSL
    : register(u5, space0)
#endif
;

[AuroraResource(0, 6, "particle/sim")]
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> gAlive1
#if !AURORA_TARGET_MSL
    : register(u6, space0)
#endif
;

[AuroraResource(0, 7, "particle/sim")]
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> gCounters
#if !AURORA_TARGET_MSL
    : register(u7, space0)
#endif
;

[AuroraResource(0, 8, "particle/sim")]
[[vk::binding(8, 0)]] RWStructuredBuffer<uint> gIndirectArgs
#if !AURORA_TARGET_MSL
    : register(u8, space0)
#endif
;

[AuroraResource(0, 9, "particle/sim")]
[[vk::binding(9, 0)]] RWStructuredBuffer<uint> gZeroTarget
#if !AURORA_TARGET_MSL
    : register(u9, space0)
#endif
;

[numthreads(1, 1, 1)]
void CSZeroBuffer(uint3 id : SV_DispatchThreadID)
{
    gZeroTarget[0] = 0u;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    if (groupId.x >= gBatch.count)
        return;
    uint4 task = gGroupMap[groupId.x];
    if (task.x == PARTICLE_INVALID_SLOT)
        return;

    BatchEmitterDesc em = LoadBatchEmitter(gEmitters, task.x);
    uint idx            = task.y + localId.x;
    uint cap            = em.frame.capacity;
    uint stateBase      = em.pool0.x;
    uint indexBase      = em.pool0.y;
    uint counterBase    = em.pool0.z;
    uint indirectBase   = em.pool0.w;

    if (idx < cap) {
        gFreeList[indexBase + idx] = cap - 1u - idx;
        gAlive0[indexBase + idx]   = 0u;
        gAlive1[indexBase + idx]   = 0u;
        uint b                     = (stateBase + idx) * 6u;
        gStates[b + 0u]            = float4(0, 0, 0, 0);
        gStates[b + 1u]            = float4(0, 0, 0, 1);
        gStates[b + 2u]            = float4(0, 0, 0, 0);
        gStates[b + 3u]            = float4(0, 0, 0, 0);
        gStates[b + 4u]            = float4(1, 1, 1, 0);
        gStates[b + 5u]            = float4(0, 0, 0, 0);
    }
    if (idx == 0u) {
        gCounters[counterBase + 0u]      = cap;
        gCounters[counterBase + 1u]      = 0u;
        gCounters[counterBase + 2u]      = 0u;
        gCounters[counterBase + 3u]      = 0u;
        gIndirectArgs[indirectBase + 0u] = 1u;
        gIndirectArgs[indirectBase + 1u] = 1u;
        gIndirectArgs[indirectBase + 2u] = 1u;
        gIndirectArgs[indirectBase + 3u] = 0u;
        gIndirectArgs[indirectBase + 4u] = 6u;
        gIndirectArgs[indirectBase + 5u] = 0u;
        gIndirectArgs[indirectBase + 6u] = 0u;
        gIndirectArgs[indirectBase + 7u] = 0u;
        gIndirectArgs[indirectBase + 8u]  = 0u;
        gIndirectArgs[indirectBase + 9u]  = 0u;
        gIndirectArgs[indirectBase + 10u] = 0u;
        gIndirectArgs[indirectBase + 11u] = 0u;
    }
}
