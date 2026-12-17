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

float3 ToOpPos(BatchEmitterDesc em, float3 pos, bool opIsWorld)
{
    bool simWorld = (em.frame.simSpace == 0u);
    if (simWorld == opIsWorld) return pos;
    return opIsWorld ? mul(em.frame.emitterToWorld, float4(pos, 1.0)).xyz : mul(em.frame.worldToEmitter, float4(pos, 1.0)).xyz;
}

float3 ToSimPos(BatchEmitterDesc em, float3 pos, bool opIsWorld)
{
    bool simWorld = (em.frame.simSpace == 0u);
    if (simWorld == opIsWorld) return pos;
    return simWorld ? mul(em.frame.emitterToWorld, float4(pos, 1.0)).xyz : mul(em.frame.worldToEmitter, float4(pos, 1.0)).xyz;
}

float3 ToOpDir(BatchEmitterDesc em, float3 d, bool opIsWorld)
{
    bool simWorld = (em.frame.simSpace == 0u);
    if (simWorld == opIsWorld) return d;
    return opIsWorld ? mul(em.frame.emitterToWorld, float4(d, 0.0)).xyz : mul(em.frame.worldToEmitter, float4(d, 0.0)).xyz;
}

float3 ToSimDir(BatchEmitterDesc em, float3 d, bool opIsWorld)
{
    bool simWorld = (em.frame.simSpace == 0u);
    if (simWorld == opIsWorld) return d;
    return simWorld ? mul(em.frame.emitterToWorld, float4(d, 0.0)).xyz : mul(em.frame.worldToEmitter, float4(d, 0.0)).xyz;
}

void EmitSimEvent(BatchEmitterDesc em, float3 posSim, float3 velSim, float4 col, float size, float age, uint triggerType, uint seed)
{
    uint eventBase = em.pool2.x;
    if (em.frame.maxEventsOut == 0u || eventBase == PARTICLE_INVALID_SLOT)
        return;
    bool simWorld = (em.frame.simSpace == 0u);
    float3 wPos   = simWorld ? posSim : mul(em.frame.emitterToWorld, float4(posSim, 1.0)).xyz;
    float3 wVel   = simWorld ? velSim : mul(em.frame.emitterToWorld, float4(velSim, 0.0)).xyz;
    uint cBase    = em.pool0.z;
    uint idx      = 0u;
    InterlockedAdd(gCounters[cBase + 3u], 1u, idx);
    if (idx < em.frame.maxEventsOut) {
        uint b = (eventBase + idx) * 4u;
        gEventsOut[b + 0u] = float4(wPos, size);
        gEventsOut[b + 1u] = float4(wVel, age);
        gEventsOut[b + 2u] = col;
        gEventsOut[b + 3u] = float4(asfloat(seed), asfloat(triggerType), 0.0, 0.0);
    }
}

[numthreads(64, 1, 1)]
void CSMain(uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID)
{
    if (groupId.x >= gBatch.maxGroups)
        return;
    uint4 task = gGroupMap[groupId.x];
    if (task.x == PARTICLE_INVALID_SLOT)
        return;

    uint tid        = task.y + localId.x;
    uint aliveCount = task.z;
    if (tid >= aliveCount)
        return;

    BatchEmitterDesc em = LoadBatchEmitter(gEmitters, task.x);
    uint stateBase      = em.pool0.x;
    uint indexBase      = em.pool0.y;
    uint cBase          = em.pool0.z;
    uint opBase         = em.pool1.x;
    uint paramBase      = em.pool1.y;
    uint lutRowBase     = em.pool1.z;
    uint dynBase        = em.pool1.w;
    uint pingPong       = em.pool2.y;
    uint cap            = em.frame.capacity;

    uint slot = (pingPong == 0u) ? gAlive0[indexBase + tid] : gAlive1[indexBase + tid];
    if (slot >= cap)
        return;
    ParticleStateGpu p = LoadParticleState(gStates, stateBase + slot);
    float dt           = em.frame.emitterVelocityDt.w;
    float elapsed      = em.frame.timing.y;

    p.age += dt;
    bool killed       = (p.age >= p.lifetime);
    float3 forceAccum = float3(0, 0, 0);

    if (!killed && dt > 0.0) {
        for (uint i = 0u; i < em.frame.solverOpCount; ++i) {
            if (killed) break;
            uint4 op     = gOpStream[opBase + em.frame.solverOpOffset + i];
            uint code    = op.x;
            uint flags   = op.y;
            uint pOff    = paramBase + op.z;
            uint dynSlot = op.w;
            bool opWorld = (flags & GPU_OP_FLAG_WORLD_SPACE) != 0u;
            uint dynMask = (flags >> GPU_OP_DYN_MASK_SHIFT) & 0xfu;

            if (code == OP_FORCE_GRAVITY || code == OP_FORCE_ACCELERATION) {
                float4 vs  = gParamArena[pOff];
                float3 vec = vs.xyz;
                float str  = vs.w;
                if (dynSlot != PARTICLE_INVALID_SLOT) {
                    float4 d = gDynamicArena[dynBase + dynSlot];
                    if ((dynMask & 1u) != 0u) vec = d.xyz;
                    if ((dynMask & 2u) != 0u) str = d.w;
                }
                float3 simAcc = ToSimDir(em, vec * str, opWorld);
                float mass    = p.invMass > 1e-6 ? (1.0 / p.invMass) : 1.0;
                forceAccum += simAcc * (code == OP_FORCE_GRAVITY ? mass : 1.0);
            } else if (code == OP_FORCE_WIND) {
                float4 vs  = gParamArena[pOff];
                float3 w   = vs.xyz;
                float str  = vs.w;
                if (dynSlot != PARTICLE_INVALID_SLOT) {
                    float4 d = gDynamicArena[dynBase + dynSlot];
                    if ((dynMask & 1u) != 0u) w   = d.xyz;
                    if ((dynMask & 2u) != 0u) str = d.w;
                }
                float3 simWind = ToSimDir(em, w, opWorld);
                forceAccum += (simWind - p.velocity) * str;
            } else if (code == OP_FORCE_POINT_ATTRACTOR) {
                float4 cr = gParamArena[pOff + 0u];
                float4 fk = gParamArena[pOff + 1u];
                float str = fk.z;
                if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                    str = gDynamicArena[dynBase + dynSlot].w;
                float3 pOp  = ToOpPos(em, p.position, opWorld);
                float3 diff = cr.xyz - pOp;
                float dist  = length(diff);
                if (fk.y > 0.0 && dist <= fk.y) {
                    killed = true;
                } else if (dist > 1e-4 && dist < cr.w) {
                    float attBase = max(0.0, 1.0 - dist / cr.w);
                    float att     = (attBase > 0.0) ? pow(attBase, fk.x) : 0.0;
                    forceAccum += ToSimDir(em, diff * (str * att / dist), opWorld);
                }
            } else if (code == OP_FORCE_VORTEX) {
                float4 orad = gParamArena[pOff + 0u];
                float4 axT  = gParamArena[pOff + 1u];
                float4 pull = gParamArena[pOff + 2u];
                float tang  = axT.w;
                float rPull = pull.x;
                if (dynSlot != PARTICLE_INVALID_SLOT) {
                    float4 d = gDynamicArena[dynBase + dynSlot];
                    if ((dynMask & 1u) != 0u) tang  = d.x;
                    if ((dynMask & 2u) != 0u) rPull = d.y;
                }
                float3 pOp    = ToOpPos(em, p.position, opWorld);
                float3 rel    = pOp - orad.xyz;
                float3 radial = rel - axT.xyz * dot(rel, axT.xyz);
                float dist    = length(radial);
                if (dist > 1e-4 && dist < orad.w) {
                    float att   = 1.0 - dist / orad.w;
                    float3 rDir = radial / dist;
                    float3 tDir = cross(axT.xyz, rDir);
                    forceAccum += ToSimDir(em, (tDir * tang - rDir * rPull) * att, opWorld);
                }
            } else if (code == OP_FORCE_CURL_NOISE) {
                float4 fao = gParamArena[pOff + 0u];
                float4 scr = gParamArena[pOff + 1u];
                float amp  = fao.y;
                if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                    amp = gDynamicArena[dynBase + dynSlot].w;
                float3 pOp = ToOpPos(em, p.position, opWorld);
                float3 c   = EvaluateCurlNoise(pOp, fao.x, amp, scr.xyz, elapsed, max(1u, uint(fao.z)));
                forceAccum += ToSimDir(em, c, opWorld);
            } else if (code == OP_FORCE_RADIAL_SPRING) {
                float4 oc     = gParamArena[pOff + 0u];
                float4 axS    = gParamArena[pOff + 1u];
                float4 damp   = gParamArena[pOff + 2u];
                float targetR = oc.w;
                float stiff   = axS.w;
                if (dynSlot != PARTICLE_INVALID_SLOT) {
                    float4 d = gDynamicArena[dynBase + dynSlot];
                    if ((dynMask & 1u) != 0u) targetR = max(0.0, d.x);
                    if ((dynMask & 2u) != 0u) stiff   = max(0.0, d.y);
                }
                float3 pOp = ToOpPos(em, p.position, opWorld);
                float3 vOp = ToOpDir(em, p.velocity, opWorld);
                float3 rel = pOp - oc.xyz;
                bool cyl   = (flags & GPU_OP_FLAG_CYLINDRICAL) != 0u;
                float3 fOp = float3(0, 0, 0);
                if (cyl) {
                    float3 fbT, fbB;
                    BuildOrthonormalBasis(axS.xyz, fbT, fbB);
                    float axDist  = dot(rel, axS.xyz);
                    float3 radial = rel - axS.xyz * axDist;
                    float rLen    = length(radial);
                    float3 rDir   = SafeNorm(radial, fbT);
                    float vRad    = dot(vOp, rDir);
                    float vAx     = dot(vOp, axS.xyz);
                    fOp           = rDir * (-(rLen - targetR) * stiff - vRad * damp.x) + axS.xyz * (-axDist * damp.y - vAx * damp.x);
                } else {
                    float rLen  = length(rel);
                    float3 rDir = SafeNorm(rel, float3(0, 1, 0));
                    float vRad  = dot(vOp, rDir);
                    fOp         = rDir * (-(rLen - targetR) * stiff - vRad * damp.x);
                }
                forceAccum += ToSimDir(em, fOp, opWorld);
            } else if (code == OP_SOLVE_FORCES_AND_VELOCITY) {
                float4 dl     = gParamArena[pOff];
                float linDrag = dl.x;
                if ((dynMask & 2u) != 0u && dynSlot != PARTICLE_INVALID_SLOT)
                    linDrag = max(0.0, gDynamicArena[dynBase + dynSlot].w);
                p.velocity += forceAccum * (p.invMass * dt);
                if (linDrag > 0.0)
                    p.velocity *= exp(-linDrag * dt);
                if (dl.w > 0.0) {
                    float spd = length(p.velocity);
                    if (spd > 1e-5)
                        p.velocity *= (1.0 / (1.0 + dl.w * spd * dt));
                }
                if (dl.z > 0.0) {
                    float spd2 = dot(p.velocity, p.velocity);
                    if (spd2 > dl.z * dl.z)
                        p.velocity *= (dl.z * rsqrt(spd2));
                }
                p.position += p.velocity * dt;
                if (dl.y > 0.0)
                    p.angularVelocity *= exp(-dl.y * dt);
                p.rotation += p.angularVelocity * dt;
                forceAccum = float3(0, 0, 0);
            } else if (code == OP_MOD_SIZE_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                float val = SampleLutChannel(gLutAtlas, lutRowBase, em.frame.lutWidth, em.frame.lutRows, cfg.x, cfg.y, t);
                if (cfg.z == 0u)      p.size = max(0.0, p.initialSize.x * val);
                else if (cfg.z == 2u) p.size = max(0.0, p.size + val * dt);
                else if (cfg.z == 3u) p.size = max(0.0, p.size * val);
                else                  p.size = max(0.0, val);
            } else if (code == OP_MOD_COLOR_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                float4 c  = SampleLutRow(gLutAtlas, lutRowBase, em.frame.lutWidth, em.frame.lutRows, cfg.x, t);
                if (cfg.z == 0u)      p.color = UnpackRgba8(p.initialColorPacked) * c;
                else if (cfg.z == 2u) p.color = float4(p.color.rgb + c.rgb, clamp(p.color.a + c.a, 0.0, 1.0));
                else if (cfg.z == 3u) p.color = p.color * c;
                else                  p.color = c;
            } else if (code == OP_MOD_ROTATION_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                float val = SampleLutChannel(gLutAtlas, lutRowBase, em.frame.lutWidth, em.frame.lutRows, cfg.x, cfg.y, t);
                if (cfg.z == 2u)      p.rotation += val * dt;
                else if (cfg.z == 3u) p.rotation *= val;
                else                  p.rotation = val;
            } else if (code == OP_MOD_VELOCITY_SCALE_OVER_LIFE) {
                uint4 cfg = asuint(gParamArena[pOff]);
                float t   = clamp(p.age / p.lifetime, 0.0, 1.0);
                p.velocity *= SampleLutChannel(gLutAtlas, lutRowBase, em.frame.lutWidth, em.frame.lutRows, cfg.x, cfg.y, t);
            } else if (code == OP_MOD_COLOR_BY_SPEED) {
                float4 raw  = gParamArena[pOff];
                uint lutRow = asuint(raw.x);
                uint mode   = asuint(raw.y);
                float spd   = length(p.velocity);
                float t     = clamp((spd - raw.z) * raw.w, 0.0, 1.0);
                float4 c    = SampleLutRow(gLutAtlas, lutRowBase, em.frame.lutWidth, em.frame.lutRows, lutRow, t);
                if (mode == 0u)      p.color = UnpackRgba8(p.initialColorPacked) * c;
                else if (mode == 2u) p.color = float4(p.color.rgb + c.rgb, clamp(p.color.a + c.a, 0.0, 1.0));
                else if (mode == 3u) p.color = p.color * c;
                else                 p.color = c;
            } else if (code == OP_MOD_SUB_UV) {
                float4 gf   = gParamArena[pOff + 0u];
                uint4  lc   = asuint(gParamArena[pOff + 1u]);
                float total = max(1.0, gf.x * gf.y);
                uint mode   = uint(gf.w);
                float t     = clamp(p.age / p.lifetime, 0.0, 1.0);
                if (mode == 0u) p.subUv = min(total - 1.0, t * total);
                else if (mode == 1u)
                    p.subUv = max(0.0, SampleLutChannel(gLutAtlas, lutRowBase, em.frame.lutWidth, em.frame.lutRows, lc.x, lc.y, t));
                else if (mode == 2u) p.subUv = fmod(p.age * gf.z, total);
            } else if (code == OP_MOD_FLICKER) {
                float4 fp        = gParamArena[pOff];
                uint flickerMode = (flags >> GPU_OP_MODE_SHIFT) & 0xfu;
                float phase      = PcgUnitFloat(PcgHash(p.seed ^ 0x6c8e9cf5u)) * fp.z * PARTICLE_TWO_PI;
                float wave       = 0.5 + 0.5 * sin(p.age * fp.x * PARTICLE_TWO_PI + phase);
                float mod        = max(0.0, 1.0 - fp.y * wave);
                if ((flags & GPU_OP_FLAG_AFFECT_ALPHA) != 0u) {
                    if ((flickerMode & 1u) != 0u)
                        p.color.a = UnpackRgba8(p.initialColorPacked).a * mod;
                    else
                        p.color.a *= mod;
                }
                if ((flags & GPU_OP_FLAG_AFFECT_SIZE) != 0u) {
                    if ((flickerMode & 2u) != 0u)
                        p.size = max(0.0, p.initialSize.x * mod);
                    else
                        p.size *= mod;
                }
            } else if (code == OP_CONSTRAINT_KILL_BOX) {
                float3 bMin = gParamArena[pOff + 0u].xyz;
                float3 bMax = gParamArena[pOff + 1u].xyz;
                bool invert = (flags & GPU_OP_FLAG_INVERT_VOLUME) != 0u;
                float3 pOp  = ToOpPos(em, p.position, opWorld);
                bool inside = all(pOp >= bMin) && all(pOp <= bMax);
                if (inside != invert) killed = true;
            } else if (code == OP_CONSTRAINT_KILL_SPHERE) {
                float4 cr   = gParamArena[pOff];
                bool invert = (flags & GPU_OP_FLAG_INVERT_VOLUME) != 0u;
                float3 d    = ToOpPos(em, p.position, opWorld) - cr.xyz;
                bool inside = dot(d, d) <= (cr.w * cr.w);
                if (inside != invert) killed = true;
            } else if (code == OP_CONSTRAINT_PLANAR_COLLISION) {
                float4 pl   = gParamArena[pOff + 0u];
                float4 resp = gParamArena[pOff + 1u];
                bool killH  = (flags & GPU_OP_FLAG_KILL_ON_COLLIDE) != 0u;
                float3 pOp  = ToOpPos(em, p.position, opWorld);
                float dist  = dot(pOp, pl.xyz) - pl.w - resp.z;
                if (dist < 0.0) {
                    // Project onto the plane before kill/event emission so ON_COLLIDE and ON_DEATH fire at the contact point.
                    pOp -= pl.xyz * dist;
                    p.position = ToSimPos(em, pOp, opWorld);
                    if (killH) {
                        killed = true;
                    } else {
                        float3 vOp = ToOpDir(em, p.velocity, opWorld);
                        float vn   = dot(vOp, pl.xyz);
                        if (vn < 0.0) {
                            float3 vNorm = pl.xyz * vn;
                            float3 vTang = vOp - vNorm;
                            vOp = vTang * (1.0 - resp.y) - vNorm * resp.x;
                            p.velocity = ToSimDir(em, vOp, opWorld);
                        }
                    }
                    if ((em.frame.eventTriggerMask & PARTICLE_EVENT_BIT_COLLIDE) != 0u)
                        EmitSimEvent(em, p.position, p.velocity, p.color, p.size, p.age, 2u, p.seed);
                }
            } else if (code == OP_CONSTRAINT_SPHERE_COLLISION) {
                float4 cr   = gParamArena[pOff + 0u];
                float4 resp = gParamArena[pOff + 1u];
                bool killH  = (flags & GPU_OP_FLAG_KILL_ON_COLLIDE) != 0u;
                bool inside = (flags & GPU_OP_FLAG_COLLIDE_INSIDE) != 0u;
                float3 pOp  = ToOpPos(em, p.position, opWorld);
                float3 rel  = pOp - cr.xyz;
                float dist  = length(rel);
                float pRad  = resp.z;
                bool hit    = inside ? (dist > max(0.0, cr.w - pRad)) : (dist < cr.w + pRad);
                if (hit) {
                    float3 outN   = (dist > 1e-5) ? (rel / dist) : float3(0, 1, 0);
                    float3 colN   = inside ? -outN : outN;
                    float targetR = inside ? max(0.0, cr.w - pRad) : (cr.w + pRad);
                    pOp           = cr.xyz + outN * targetR;
                    p.position    = ToSimPos(em, pOp, opWorld);
                    if (killH) {
                        killed = true;
                    } else {
                        float3 vOp = ToOpDir(em, p.velocity, opWorld);
                        float vn   = dot(vOp, colN);
                        if (vn < 0.0) {
                            float3 vNorm = colN * vn;
                            float3 vTang = vOp - vNorm;
                            vOp          = vTang * (1.0 - resp.y) - vNorm * resp.x;
                            p.velocity   = ToSimDir(em, vOp, opWorld);
                        }
                    }
                    if ((em.frame.eventTriggerMask & PARTICLE_EVENT_BIT_COLLIDE) != 0u)
                        EmitSimEvent(em, p.position, p.velocity, p.color, p.size, p.age, 2u, p.seed);
                }
            }
        }
    }

    if (!killed) {
        StoreParticleState(gStates, stateBase + slot, p);
        uint outIdx = 0u;
        InterlockedAdd(gCounters[cBase + 2u], 1u, outIdx);
        if (outIdx < cap) {
            if (pingPong == 0u)
                gAlive1[indexBase + outIdx] = slot;
            else
                gAlive0[indexBase + outIdx] = slot;
        }
    } else {
        if ((em.frame.eventTriggerMask & PARTICLE_EVENT_BIT_DEATH) != 0u)
            EmitSimEvent(em, p.position, p.velocity, p.color, p.size, p.age, 1u, p.seed);
        uint freeIdx = 0u;
        InterlockedAdd(gCounters[cBase + 0u], 1u, freeIdx);
        if (freeIdx < cap)
            gFreeList[indexBase + freeIdx] = slot;
    }
}
