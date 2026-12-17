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

[AuroraResource(0, 5, "particle/sim")]
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> gCounters
#if !AURORA_TARGET_MSL
    : register(u5, space0)
#endif
;

[AuroraResource(0, 6, "particle/sim")]
[[vk::binding(6, 0)]] StructuredBuffer<uint4> gOpStream
#if !AURORA_TARGET_MSL
    : register(t6, space0)
#endif
;

[AuroraResource(0, 7, "particle/sim")]
[[vk::binding(7, 0)]] StructuredBuffer<float4> gParamArena
#if !AURORA_TARGET_MSL
    : register(t7, space0)
#endif
;

[AuroraResource(0, 8, "particle/sim")]
[[vk::binding(8, 0)]] StructuredBuffer<float4> gDynamicArena
#if !AURORA_TARGET_MSL
    : register(t8, space0)
#endif
;

[AuroraResource(0, 9, "particle/sim")]
[[vk::binding(9, 0)]] StructuredBuffer<float4> gLutAtlas
#if !AURORA_TARGET_MSL
    : register(t9, space0)
#endif
;

uint NextRand(uint seed, inout uint stream)
{
    uint h = PcgCombine(seed, stream, 0x27d4eb2du);
    stream += 1u;
    return h;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    uint spawnIdx = id.x;
    if (spawnIdx >= gFrame.spawnCount)
        return;

    uint origFree = 0u;
    InterlockedAdd(gCounters[0], 0xffffffffu, origFree);
    if (origFree == 0u || origFree > gFrame.capacity) {
        InterlockedAdd(gCounters[0], 1u);
        return;
    }
    uint slot = gFreeList[origFree - 1u];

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
    p.seed               = PcgCombine(gFrame.frameSeed, spawnIdx, 0x517cc1b7u);
    p.initialColorPacked = 0xffffffffu;
    p.flags              = 0u;
    p.custom1            = 0.0;

    uint stream = 1u;
    float3 shapeNormal = float3(0, 1, 0);
    bool simWorld = (gFrame.simSpace == 0u);

    for (uint i = 0u; i < gFrame.spawnOpCount; ++i) {
        uint4 op      = gOpStream[gFrame.spawnOpOffset + i];
        uint code     = op.x;
        uint flags    = op.y;
        uint pOff     = op.z;
        uint dynSlot  = op.w;
        uint dynMask  = (flags >> GPU_OP_DYN_MASK_SHIFT) & 0xfu;

        if (code == OP_INIT_ATTRIBUTES) {
            float4 lifeSize = gParamArena[pOff + 0u];
            float4 rotAng   = gParamArena[pOff + 1u];
            float4 massSub  = gParamArena[pOff + 2u];
            float4 scaleLut = gParamArena[pOff + 3u];
            float4 colMin   = gParamArena[pOff + 4u];
            float4 colMax   = gParamArena[pOff + 5u];

            float life = PcgRange(NextRand(p.seed, stream), lifeSize.x, lifeSize.y);
            float mass = PcgRange(NextRand(p.seed, stream), massSub.x, massSub.y);
            float sz   = PcgRange(NextRand(p.seed, stream), lifeSize.z, lifeSize.w);
            if (dynSlot != PARTICLE_INVALID_SLOT) {
                float4 d0 = gDynamicArena[dynSlot];
                if ((dynMask & 1u) != 0u) life = d0.x;
                if ((dynMask & 2u) != 0u) mass = d0.y;
                if ((dynMask & 4u) != 0u) sz   = d0.z;
            }
            p.lifetime        = max(life, 1e-4);
            p.invMass         = mass > 1e-5 ? (1.0 / mass) : 1.0;
            p.size            = max(sz, 0.0);
            p.initialSize     = float2(p.size * scaleLut.x, p.size * scaleLut.y);
            p.rotation        = PcgRange(NextRand(p.seed, stream), rotAng.x, rotAng.y);
            p.angularVelocity = PcgRange(NextRand(p.seed, stream), rotAng.z, rotAng.w);
            if ((flags & GPU_OP_FLAG_RANDOM_SUB_UV) != 0u) {
                uint totalCells = max(1u, gFrame.subUvCols * gFrame.subUvRows);
                p.subUv = float(NextRand(p.seed, stream) % totalCells);
            } else {
                p.subUv = PcgRange(NextRand(p.seed, stream), massSub.z, massSub.w);
            }
            uint colMode = uint(scaleLut.w);
            if (colMode == 1u) {
                float u = PcgUnitFloat(NextRand(p.seed, stream));
                p.color = lerp(colMin, colMax, u);
            } else if (colMode == 2u) {
                p.color = SampleLutRow(gLutAtlas, gFrame.lutWidth, gFrame.lutRows, uint(scaleLut.z), PcgUnitFloat(NextRand(p.seed, stream)));
            } else if ((dynMask & 8u) != 0u && dynSlot != PARTICLE_INVALID_SLOT) {
                p.color = gDynamicArena[dynSlot + 1u];
            } else {
                p.color = colMin;
            }
            p.initialColorPacked = PackRgba8(p.color);
        } else if (code == OP_SPAWN_SHAPE_POINT) {
            p.position += gParamArena[pOff].xyz;
        } else if (code == OP_SPAWN_SHAPE_BOX) {
            float3 he = gParamArena[pOff + 4u].xyz;
            float3 loc = float3(
                (PcgUnitFloat(NextRand(p.seed, stream)) * 2.0 - 1.0) * he.x,
                (PcgUnitFloat(NextRand(p.seed, stream)) * 2.0 - 1.0) * he.y,
                (PcgUnitFloat(NextRand(p.seed, stream)) * 2.0 - 1.0) * he.z);
            if ((flags & GPU_OP_FLAG_SURFACE_ONLY) != 0u) {
                uint face  = NextRand(p.seed, stream) % 6u;
                float sign = ((face & 1u) != 0u) ? 1.0 : -1.0;
                uint axis  = face >> 1u;
                float3 n   = float3(0, 0, 0);
                if (axis == 0u) { loc.x = sign * he.x; n.x = sign; }
                else if (axis == 1u) { loc.y = sign * he.y; n.y = sign; }
                else { loc.z = sign * he.z; n.z = sign; }
                shapeNormal = SafeNorm(MulArenaMatDir(gParamArena, pOff, n), float3(0, 1, 0));
            }
            p.position += MulArenaMatPoint(gParamArena, pOff, loc);
        } else if (code == OP_SPAWN_SHAPE_SPHERE) {
            float4 offRad = gParamArena[pOff + 0u];
            float4 shellF = gParamArena[pOff + 1u];
            float z = PcgUnitFloat(NextRand(p.seed, stream)) * 2.0 - 1.0;
            if ((flags & GPU_OP_FLAG_HEMISPHERE) != 0u)
                z = abs(z);
            float phi = PcgUnitFloat(NextRand(p.seed, stream)) * PARTICLE_TWO_PI;
            float rxy = sqrt(max(0.0, 1.0 - z * z));
            float3 dir = float3(rxy * cos(phi), z, rxy * sin(phi));
            float r = offRad.w;
            if ((flags & GPU_OP_FLAG_SURFACE_ONLY) == 0u) {
                float minR = r * (1.0 - clamp(shellF.x, 0.0, 1.0));
                float u = PcgUnitFloat(NextRand(p.seed, stream));
                float r3 = lerp(minR * minR * minR, r * r * r, u);
                r = pow(max(r3, 0.0), 1.0 / 3.0);
            }
            p.position += offRad.xyz + dir * r;
            shapeNormal = dir;
        } else if (code == OP_SPAWN_SHAPE_CONE) {
            float4 geom = gParamArena[pOff + 4u];
            float angle = PcgUnitFloat(NextRand(p.seed, stream)) * PARTICLE_TWO_PI;
            float radU  = ((flags & GPU_OP_FLAG_SURFACE_ONLY) != 0u) ? 1.0 : sqrt(PcgUnitFloat(NextRand(p.seed, stream)));
            float h     = PcgUnitFloat(NextRand(p.seed, stream)) * geom.z;
            float rAtH  = (geom.x + h * tan(geom.y)) * radU;
            float3 loc  = float3(cos(angle) * rAtH, h, sin(angle) * rAtH);
            float sAng  = sin(geom.y * radU);
            float cAng  = cos(geom.y * radU);
            float3 nLoc = float3(cos(angle) * sAng, cAng, sin(angle) * sAng);
            p.position += MulArenaMatPoint(gParamArena, pOff, loc);
            shapeNormal = SafeNorm(MulArenaMatDir(gParamArena, pOff, nLoc), float3(0, 1, 0));
        } else if (code == OP_SPAWN_SHAPE_CYLINDER) {
            float4 geom = gParamArena[pOff + 4u];
            float angle = PcgUnitFloat(NextRand(p.seed, stream)) * PARTICLE_TWO_PI;
            float r     = geom.x * (((flags & GPU_OP_FLAG_SURFACE_ONLY) != 0u) ? 1.0 : sqrt(PcgUnitFloat(NextRand(p.seed, stream))));
            float y     = (PcgUnitFloat(NextRand(p.seed, stream)) - 0.5) * geom.y;
            float3 loc  = float3(cos(angle) * r, y, sin(angle) * r);
            p.position += MulArenaMatPoint(gParamArena, pOff, loc);
            shapeNormal = SafeNorm(MulArenaMatDir(gParamArena, pOff, float3(cos(angle), 0, sin(angle))), float3(0, 1, 0));
        } else if (code == OP_SPAWN_SHAPE_RING) {
            float4 geom = gParamArena[pOff + 4u];
            float angle = PcgUnitFloat(NextRand(p.seed, stream)) * PARTICLE_TWO_PI;
            float r     = sqrt(lerp(geom.x * geom.x, geom.y * geom.y, PcgUnitFloat(NextRand(p.seed, stream))));
            p.position += MulArenaMatPoint(gParamArena, pOff, float3(cos(angle) * r, 0, sin(angle) * r));
            shapeNormal = SafeNorm(MulArenaMatDir(gParamArena, pOff, float3(cos(angle), 0, sin(angle))), float3(0, 1, 0));
        } else if (code == OP_SPAWN_SHAPE_LINE) {
            float3 a = gParamArena[pOff + 0u].xyz;
            float3 b = gParamArena[pOff + 1u].xyz;
            p.position += lerp(a, b, PcgUnitFloat(NextRand(p.seed, stream)));
        } else if (code == OP_INIT_VELOCITY_LINEAR) {
            float4 vMin = gParamArena[pOff + 0u];
            float4 vMax = gParamArena[pOff + 1u];
            if ((dynMask & 1u) != 0u && dynSlot != PARTICLE_INVALID_SLOT) {
                p.velocity += gDynamicArena[dynSlot].xyz;
            } else if (vMin.w > 0.5) {
                p.velocity += float3(
                    PcgRange(NextRand(p.seed, stream), vMin.x, vMax.x),
                    PcgRange(NextRand(p.seed, stream), vMin.y, vMax.y),
                    PcgRange(NextRand(p.seed, stream), vMin.z, vMax.z));
            } else {
                p.velocity += vMin.xyz;
            }
        } else if (code == OP_INIT_VELOCITY_RADIAL) {
            float4 oMin = gParamArena[pOff + 0u];
            float4 sMax = gParamArena[pOff + 1u];
            float spd = PcgRange(NextRand(p.seed, stream), oMin.w, sMax.x);
            if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                spd = gDynamicArena[dynSlot].w;
            float3 dir = SafeNorm(p.position - oMin.xyz, shapeNormal);
            p.velocity += dir * spd;
        } else if (code == OP_INIT_VELOCITY_CONE) {
            float4 axAng = gParamArena[pOff + 0u];
            float4 spRng = gParamArena[pOff + 1u];
            float spd = PcgRange(NextRand(p.seed, stream), spRng.x, spRng.y);
            if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                spd = gDynamicArena[dynSlot].w;
            float3 t, b;
            BuildOrthonormalBasis(axAng.xyz, t, b);
            float cosMax = cos(axAng.w);
            float cosA   = lerp(cosMax, 1.0, PcgUnitFloat(NextRand(p.seed, stream)));
            float sinA   = sqrt(max(0.0, 1.0 - cosA * cosA));
            float phi    = PcgUnitFloat(NextRand(p.seed, stream)) * PARTICLE_TWO_PI;
            float3 dir   = axAng.xyz * cosA + (t * cos(phi) + b * sin(phi)) * sinA;
            p.velocity += dir * spd;
        } else if (code == OP_INHERIT_EMITTER_VELOCITY) {
            float ratio = gParamArena[pOff].x;
            float3 emVel = gFrame.emitterVelocityDt.xyz;
            float3 localVel = simWorld ? mul(gFrame.worldToEmitter, float4(emVel, 0.0)).xyz : emVel;
            p.velocity += localVel * ratio;
        }
    }

    float3 halfExt = gFrame.spawnHalfExtentPad.xyz;
    if (halfExt.x > 0.0 || halfExt.y > 0.0 || halfExt.z > 0.0) {
        p.position += float3(
            (PcgUnitFloat(NextRand(p.seed, stream)) * 2.0 - 1.0) * halfExt.x,
            (PcgUnitFloat(NextRand(p.seed, stream)) * 2.0 - 1.0) * halfExt.y,
            (PcgUnitFloat(NextRand(p.seed, stream)) * 2.0 - 1.0) * halfExt.z);
    }

    if (simWorld) {
        p.position = mul(gFrame.emitterToWorld, float4(p.position, 1.0)).xyz;
        p.velocity = mul(gFrame.emitterToWorld, float4(p.velocity, 0.0)).xyz;
    }

    StoreParticleState(gStates, slot, p);
    uint dst = 0u;
    InterlockedAdd(gCounters[1], 1u, dst);
    if (dst < gFrame.capacity)
        gAliveIn[dst] = slot;
}
