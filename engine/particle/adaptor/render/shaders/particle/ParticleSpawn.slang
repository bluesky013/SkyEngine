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
[[vk::binding(8, 0)]] StructuredBuffer<uint4> gOpStream
#if !AURORA_TARGET_MSL
    : register(t8, space0)
#endif
;

[AuroraResource(0, 9, "particle/sim")]
[[vk::binding(9, 0)]] StructuredBuffer<float4> gParamArena
#if !AURORA_TARGET_MSL
    : register(t9, space0)
#endif
;

[AuroraResource(0, 10, "particle/sim")]
[[vk::binding(10, 0)]] StructuredBuffer<float4> gDynamicArena
#if !AURORA_TARGET_MSL
    : register(t10, space0)
#endif
;

[AuroraResource(0, 11, "particle/sim")]
[[vk::binding(11, 0)]] StructuredBuffer<float4> gLutAtlas
#if !AURORA_TARGET_MSL
    : register(t11, space0)
#endif
;

[AuroraResource(0, 12, "particle/sim")]
[[vk::binding(12, 0)]] RWStructuredBuffer<float4> gEventsOut
#if !AURORA_TARGET_MSL
    : register(u12, space0)
#endif
;

#include <particle/ParticleSpawnOps.slangh>

[numthreads(64, 1, 1)]
void CSMain(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    if (groupId.x >= gBatch.count)
        return;
    uint4 task = gGroupMap[groupId.x];
    if (task.x == PARTICLE_INVALID_SLOT)
        return;

    uint spawnIdx = task.y + localId.x;
    uint totalToSpawn = task.z;
    if (spawnIdx >= totalToSpawn)
        return;

    BatchEmitterDesc em = LoadBatchEmitter(gEmitters, task.x);
    uint stateBase      = em.pool0.x;
    uint indexBase      = em.pool0.y;
    uint cBase          = em.pool0.z;
    uint pingPong       = em.pool2.y;
    uint cap            = em.frame.capacity;

    uint origFree = 0u;
    InterlockedAdd(gCounters[cBase + 0u], 0xffffffffu, origFree);
    if (origFree == 0u || origFree > cap) {
        InterlockedAdd(gCounters[cBase + 0u], 1u);
        return;
    }
    uint slot = gFreeList[indexBase + origFree - 1u];

    ParticleStateGpu p;
    p.position           = float3(0, 0, 0);
    p.age                = 0.0;
    p.velocity           = float3(0, 0, 0);
    p.lifetime           = 1.0;
    p.color              = float4(1, 1, 1, 1);
    p.size               = 1.0;
    p.rotation           = 0.0;
    p.angularVelocity    = 0.0;
    p.subUv              = 0.0;
    p.initialSize        = float2(1, 1);
    p.invMass            = 1.0;
    p.custom0            = 0.0;
    p.seed               = PcgCombine(em.frame.frameSeed, spawnIdx, 0x517cc1b7u);
    p.initialColorPacked = 0xffffffffu;
    p.flags              = 0u;
    p.custom1            = 0.0;

    uint stream   = 1u;
    bool simWorld = (em.frame.simSpace == 0u);
    ExecuteSpawnOps(em, p, stream, spawnIdx, totalToSpawn, simWorld);

    if (simWorld) {
        p.position = mul(em.frame.emitterToWorld, float4(p.position, 1.0)).xyz;
        p.velocity = mul(em.frame.emitterToWorld, float4(p.velocity, 0.0)).xyz;
    }

    StoreParticleState(gStates, stateBase + slot, p);
    uint dst = 0u;
    InterlockedAdd(gCounters[cBase + 1u], 1u, dst);
    if (dst < cap) {
        if (pingPong == 0u)
            gAlive0[indexBase + dst] = slot;
        else
            gAlive1[indexBase + dst] = slot;
    }

    if ((em.frame.eventTriggerMask & PARTICLE_EVENT_BIT_BIRTH) != 0u) {
        float3 wPos = simWorld ? p.position : mul(em.frame.emitterToWorld, float4(p.position, 1.0)).xyz;
        float3 wVel = simWorld ? p.velocity : mul(em.frame.emitterToWorld, float4(p.velocity, 0.0)).xyz;
        EmitSpawnEvent(em, wPos, wVel, p.color, p.size, 0.0, 0u, p.seed);
    }
}
