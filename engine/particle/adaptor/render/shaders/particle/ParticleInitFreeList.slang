#include <particle/ParticleCommon.slangh>

[AuroraResource(0, 0, "particle/sim")]
[[vk::binding(0, 0)]] ConstantBuffer<ParticleFrameHeader> gFrame
#if !AURORA_TARGET_MSL
    : register(b0, space0)
#endif
;

[AuroraResource(0, 1, "particle/sim")]
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> gStates
#if !AURORA_TARGET_MSL
    : register(u1, space0)
#endif
;

[AuroraResource(0, 2, "particle/sim")]
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> gFreeList
#if !AURORA_TARGET_MSL
    : register(u2, space0)
#endif
;

[AuroraResource(0, 3, "particle/sim")]
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> gAliveIn
#if !AURORA_TARGET_MSL
    : register(u3, space0)
#endif
;

[AuroraResource(0, 4, "particle/sim")]
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> gAliveOut
#if !AURORA_TARGET_MSL
    : register(u4, space0)
#endif
;

[AuroraResource(0, 5, "particle/sim")]
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> gCounters
#if !AURORA_TARGET_MSL
    : register(u5, space0)
#endif
;

[AuroraResource(0, 6, "particle/sim")]
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> gIndirectArgs
#if !AURORA_TARGET_MSL
    : register(u6, space0)
#endif
;

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    uint idx = id.x;
    if (idx < gFrame.capacity) {
        gFreeList[idx] = gFrame.capacity - 1u - idx;
        gAliveIn[idx]  = 0u;
        gAliveOut[idx] = 0u;
        uint b = idx * 6u;
        gStates[b + 0u] = float4(0, 0, 0, 0);
        gStates[b + 1u] = float4(0, 0, 0, 1);
        gStates[b + 2u] = float4(0, 0, 0, 0);
        gStates[b + 3u] = float4(0, 0, 0, 0);
        gStates[b + 4u] = float4(1, 1, 1, 0);
        gStates[b + 5u] = float4(0, 0, 0, 0);
    }
    if (idx == 0u) {
        gCounters[0]     = gFrame.capacity; // freeCount
        gCounters[1]     = 0u;              // aliveCountIn
        gCounters[2]     = 0u;              // aliveCountOut
        gCounters[3]     = 0u;              // totalSpawned
        gIndirectArgs[0] = 1u;              // dispatchX
        gIndirectArgs[1] = 1u;              // dispatchY
        gIndirectArgs[2] = 1u;              // dispatchZ
        gIndirectArgs[3] = 0u;
        gIndirectArgs[4] = 6u;              // vertexCount
        gIndirectArgs[5] = 0u;              // instanceCount
        gIndirectArgs[6] = 0u;              // firstVertex
        gIndirectArgs[7] = 0u;              // firstInstance
    }
}
