#include <particle/ParticleCommon.slangh>

[AuroraResource(0, 0, "particle/sim")]
[[vk::binding(0, 0)]] ConstantBuffer<ParticleFrameHeader> gFrame
#if !AURORA_TARGET_MSL
    : register(b0, space0)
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

[numthreads(1, 1, 1)]
void CSPrepareSim(uint3 id : SV_DispatchThreadID)
{
    uint alive       = min(gCounters[1], gFrame.capacity);
    gCounters[0]     = min(gCounters[0], gFrame.capacity);
    gCounters[1]     = alive;
    gCounters[2]     = 0u;
    gIndirectArgs[0] = max(1u, (alive + 63u) / 64u);
    gIndirectArgs[1] = 1u;
    gIndirectArgs[2] = 1u;
    gIndirectArgs[3] = 0u;
}

[numthreads(1, 1, 1)]
void CSBuildDraw(uint3 id : SV_DispatchThreadID)
{
    uint aliveOut    = min(gCounters[2], gFrame.capacity);
    gCounters[0]     = min(gCounters[0], gFrame.capacity);
    gCounters[1]     = aliveOut;
    gCounters[2]     = 0u;
    gIndirectArgs[4] = 6u;
    gIndirectArgs[5] = aliveOut;
    gIndirectArgs[6] = 0u;
    gIndirectArgs[7] = 0u;
}
