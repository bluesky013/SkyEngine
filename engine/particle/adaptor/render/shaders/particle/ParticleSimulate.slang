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
[[vk::binding(3, 0)]] StructuredBuffer<uint> gAliveIn
#if !AURORA_TARGET_MSL
    : register(t3, space0)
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

float3 ToOpPos(float3 pos, bool opIsWorld)
{
    bool simWorld = (gFrame.simSpace == 0u);
    if (simWorld == opIsWorld) return pos;
    return opIsWorld ? mul(gFrame.emitterToWorld, float4(pos, 1.0)).xyz : mul(gFrame.worldToEmitter, float4(pos, 1.0)).xyz;
}

float3 ToSimPos(float3 pos, bool opIsWorld)
{
    bool simWorld = (gFrame.simSpace == 0u);
    if (simWorld == opIsWorld) return pos;
    return simWorld ? mul(gFrame.emitterToWorld, float4(pos, 1.0)).xyz : mul(gFrame.worldToEmitter, float4(pos, 1.0)).xyz;
}

float3 ToOpDir(float3 d, bool opIsWorld)
{
    bool simWorld = (gFrame.simSpace == 0u);
    if (simWorld == opIsWorld) return d;
    return opIsWorld ? mul(gFrame.emitterToWorld, float4(d, 0.0)).xyz : mul(gFrame.worldToEmitter, float4(d, 0.0)).xyz;
}

float3 ToSimDir(float3 d, bool opIsWorld)
{
    bool simWorld = (gFrame.simSpace == 0u);
    if (simWorld == opIsWorld) return d;
    return simWorld ? mul(gFrame.emitterToWorld, float4(d, 0.0)).xyz : mul(gFrame.worldToEmitter, float4(d, 0.0)).xyz;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    uint tid = id.x;
    uint aliveCount = gCounters[1];
    if (tid >= aliveCount)
        return;

    uint slot = gAliveIn[tid];
    ParticleStateGpu p = LoadParticleState(gStates, slot);
    float dt = gFrame.emitterVelocityDt.w;
    float elapsed = gFrame.spawnHalfExtentPad.w;
    float3 advection = gFrame.advectionEmitterAge.xyz;

    p.age += dt;
    bool killed = (p.age >= p.lifetime);
    float3 forceAccum = float3(0, 0, 0);

    if (!killed && dt > 0.0) {
        for (uint i = 0u; i < gFrame.solverOpCount; ++i) {
            if (killed) break;
            uint4 op      = gOpStream[gFrame.solverOpOffset + i];
            uint code     = op.x;
            uint flags    = op.y;
            uint pOff     = op.z;
            uint dynSlot  = op.w;
            bool opWorld  = (flags & GPU_OP_FLAG_WORLD_SPACE) != 0u;
            uint dynMask  = (flags >> GPU_OP_DYN_MASK_SHIFT) & 0xfu;

            if (code == OP_FORCE_GRAVITY || code == OP_FORCE_ACCELERATION) {
                float4 vs = gParamArena[pOff];
                float3 vec = vs.xyz;
                float str  = vs.w;
                if (dynSlot != PARTICLE_INVALID_SLOT) {
                    float4 d = gDynamicArena[dynSlot];
                    if ((dynMask & 1u) != 0u) vec = d.xyz;
                    if ((dynMask & 2u) != 0u) str = d.w;
                }
                float3 simAcc = ToSimDir(vec * str, opWorld);
                float mass    = p.invMass > 1e-6 ? (1.0 / p.invMass) : 1.0;
                forceAccum += simAcc * (code == OP_FORCE_GRAVITY ? mass : 1.0);
            } else if (code == OP_FORCE_WIND) {
                float4 vs = gParamArena[pOff];
                float3 w  = vs.xyz;
                float str = vs.w;
                if (dynSlot != PARTICLE_INVALID_SLOT) {
                    float4 d = gDynamicArena[dynSlot];
                    if ((dynMask & 1u) != 0u) w   = d.xyz;
                    if ((dynMask & 2u) != 0u) str = d.w;
                }
                float3 simWind = ToSimDir(w, opWorld);
                forceAccum += (simWind - p.velocity) * str;
            } else if (code == OP_FORCE_POINT_ATTRACTOR) {
                float4 cr = gParamArena[pOff + 0u];
                float4 fk = gParamArena[pOff + 1u];
                float str = fk.z;
                if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                    str = gDynamicArena[dynSlot].w;
                float3 pOp  = ToOpPos(p.position, opWorld);
                float3 diff = cr.xyz - pOp;
                float dist  = length(diff);
                if (fk.y > 0.0 && dist <= fk.y) {
                    killed = true;
                } else if (dist > 1e-4 && dist < cr.w) {
                    float att = pow(1.0 - dist / cr.w, fk.x);
                    forceAccum += ToSimDir(diff * (str * att / dist), opWorld);
                }
            } else if (code == OP_FORCE_VORTEX) {
                float4 orad = gParamArena[pOff + 0u];
                float4 axT  = gParamArena[pOff + 1u];
                float4 pull = gParamArena[pOff + 2u];
                float tang  = axT.w;
                float rPull = pull.x;
                if (dynSlot != PARTICLE_INVALID_SLOT) {
                    float4 d = gDynamicArena[dynSlot];
                    if ((dynMask & 1u) != 0u) tang  = d.x;
                    if ((dynMask & 2u) != 0u) rPull = d.y;
                }
                float3 pOp    = ToOpPos(p.position, opWorld);
                float3 rel    = pOp - orad.xyz;
                float3 radial = rel - axT.xyz * dot(rel, axT.xyz);
                float dist    = length(radial);
                if (dist > 1e-4 && dist < orad.w) {
                    float att = 1.0 - dist / orad.w;
                    float3 rDir = radial / dist;
                    float3 tDir = cross(axT.xyz, rDir);
                    forceAccum += ToSimDir((tDir * tang - rDir * rPull) * att, opWorld);
                }
            } else if (code == OP_FORCE_CURL_NOISE) {
                float4 fao = gParamArena[pOff + 0u];
                float4 scr = gParamArena[pOff + 1u];
                float amp  = fao.y;
                if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                    amp = gDynamicArena[dynSlot].w;
                float3 pOp = ToOpPos(p.position, opWorld);
                float3 c   = EvaluateCurlNoise(pOp, fao.x, amp, scr.xyz, elapsed, max(1u, uint(fao.z)));
                forceAccum += ToSimDir(c, opWorld);
            } else if (code == OP_SOLVE_FORCES_AND_VELOCITY) {
                float4 dl = gParamArena[pOff];
                float linDrag = dl.x;
                if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                    linDrag = max(0.0, gDynamicArena[dynSlot].w);
                p.velocity += forceAccum * (p.invMass * dt);
                if (linDrag > 0.0)
                    p.velocity *= exp(-linDrag * dt);
                if (dl.z > 0.0) {
                    float spd2 = dot(p.velocity, p.velocity);
                    if (spd2 > dl.z * dl.z)
                        p.velocity *= (dl.z * rsqrt(spd2));
                }
                float3 moveVel = p.velocity + (((flags & GPU_OP_FLAG_APPLY_ADVECTION) != 0u) ? advection : float3(0, 0, 0));
                p.position += moveVel * dt;
                if (dl.y > 0.0)
                    p.angularVelocity *= exp(-dl.y * dt);
                p.rotation += p.angularVelocity * dt;
                forceAccum = float3(0, 0, 0);
            } else if (code == OP_MOD_SIZE_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                float val = SampleLutChannel(gLutAtlas, gFrame.lutWidth, gFrame.lutRows, cfg.x, cfg.y, t);
                if (cfg.z == 0u)      p.size = max(0.0, p.initialSize.x * val);
                else if (cfg.z == 2u) p.size = max(0.0, p.size + val * dt);
                else                  p.size = max(0.0, val);
            } else if (code == OP_MOD_COLOR_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                float4 c  = SampleLutRow(gLutAtlas, gFrame.lutWidth, gFrame.lutRows, cfg.x, t);
                if (cfg.z == 0u)      p.color = UnpackRgba8(p.initialColorPacked) * c;
                else if (cfg.z == 2u) p.color = p.color + c;
                else                  p.color = c;
            } else if (code == OP_MOD_ROTATION_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                float val = SampleLutChannel(gLutAtlas, gFrame.lutWidth, gFrame.lutRows, cfg.x, cfg.y, t);
                if (cfg.z == 2u) p.rotation += val * dt;
                else             p.rotation = val;
            } else if (code == OP_MOD_VELOCITY_SCALE_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                p.velocity *= SampleLutChannel(gLutAtlas, gFrame.lutWidth, gFrame.lutRows, cfg.x, cfg.y, t);
            } else if (code == OP_MOD_COLOR_BY_SPEED) {
                float4 raw = gParamArena[pOff];
                uint lutRow = asuint(raw.x);
                uint mode   = asuint(raw.y);
                float spd   = length(p.velocity);
                float t     = clamp((spd - raw.z) * raw.w, 0.0, 1.0);
                float4 c    = SampleLutRow(gLutAtlas, gFrame.lutWidth, gFrame.lutRows, lutRow, t);
                p.color     = (mode == 0u) ? (UnpackRgba8(p.initialColorPacked) * c) : c;
            } else if (code == OP_MOD_SUB_UV) {
                float4 gf = gParamArena[pOff + 0u];
                uint4  lc = asuint(gParamArena[pOff + 1u]);
                float total = max(1.0, gf.x * gf.y);
                uint mode   = uint(gf.w);
                float t     = clamp(p.age / p.lifetime, 0.0, 1.0);
                if (mode == 0u) p.subUv = min(total - 1.0, t * total);
                else if (mode == 1u && lc.x != PARTICLE_INVALID_SLOT)
                    p.subUv = max(0.0, SampleLutChannel(gLutAtlas, gFrame.lutWidth, gFrame.lutRows, lc.x, lc.y, t));
                else if (mode == 2u) p.subUv = fmod(p.age * gf.z, total);
            } else if (code == OP_CONSTRAINT_KILL_BOX) {
                float3 bMin = gParamArena[pOff + 0u].xyz;
                float3 bMax = gParamArena[pOff + 1u].xyz;
                bool invert = (flags & GPU_OP_FLAG_INVERT_VOLUME) != 0u;
                float3 pOp  = ToOpPos(p.position, opWorld);
                bool inside = all(pOp >= bMin) && all(pOp <= bMax);
                if (inside != invert) killed = true;
            } else if (code == OP_CONSTRAINT_KILL_SPHERE) {
                float4 cr   = gParamArena[pOff];
                bool invert = (flags & GPU_OP_FLAG_INVERT_VOLUME) != 0u;
                float3 d    = ToOpPos(p.position, opWorld) - cr.xyz;
                bool inside = dot(d, d) <= (cr.w * cr.w);
                if (inside != invert) killed = true;
            } else if (code == OP_CONSTRAINT_PLANAR_COLLISION) {
                float4 pl   = gParamArena[pOff + 0u];
                float4 resp = gParamArena[pOff + 1u];
                bool killH  = (flags & GPU_OP_FLAG_KILL_ON_COLLIDE) != 0u;
                float3 pOp  = ToOpPos(p.position, opWorld);
                float dist  = dot(pOp, pl.xyz) - pl.w - resp.z;
                if (dist < 0.0) {
                    if (killH) {
                        killed = true;
                    } else {
                        pOp -= pl.xyz * dist;
                        p.position = ToSimPos(pOp, opWorld);
                        float3 vOp = ToOpDir(p.velocity, opWorld);
                        float vn   = dot(vOp, pl.xyz);
                        if (vn < 0.0) {
                            float3 vNorm = pl.xyz * vn;
                            float3 vTang = vOp - vNorm;
                            vOp = vTang * (1.0 - resp.y) - vNorm * resp.x;
                            p.velocity = ToSimDir(vOp, opWorld);
                        }
                    }
                }
            }
        }
    }

    if (!killed) {
        StoreParticleState(gStates, slot, p);
        uint outIdx = 0u;
        InterlockedAdd(gCounters[2], 1u, outIdx);
        if (outIdx < gFrame.capacity)
            gAliveOut[outIdx] = slot;
    } else {
        uint freeIdx = 0u;
        InterlockedAdd(gCounters[0], 1u, freeIdx);
        if (freeIdx < gFrame.capacity)
            gFreeList[freeIdx] = slot;
    }
}
