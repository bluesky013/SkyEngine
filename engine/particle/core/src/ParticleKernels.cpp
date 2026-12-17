#include <particle/ParticleKernels.h>

#include <core/async/Task.h>
#include <particle/ParticleOps.h>
#include <particle/ParticlePool.h>

#include <algorithm>
#include <cmath>
#include <span>

namespace sky::particle {
    namespace {
        constexpr float kPi    = 3.14159265358979323846f;
        constexpr float kTwoPi = 6.28318530717958647692f;

        Vector3 TransformPoint(const Matrix4 &m, const Vector3 &p) noexcept
        {
            const Vector4 r = m * Vector4{p.x, p.y, p.z, 1.f};
            return {r.x, r.y, r.z};
        }

        Vector3 TransformDir(const Matrix4 &m, const Vector3 &d) noexcept
        {
            const Vector4 r = m * Vector4{d.x, d.y, d.z, 0.f};
            return {r.x, r.y, r.z};
        }

        Vector3 SafeNorm(const Vector3 &v, const Vector3 &fallback) noexcept
        {
            const float l2 = v.x * v.x + v.y * v.y + v.z * v.z;
            if (!(l2 > 1e-12f))
                return fallback;
            const float inv = 1.f / std::sqrt(l2);
            return {v.x * inv, v.y * inv, v.z * inv};
        }

        void BuildOrthonormalBasis(const Vector3 &n, Vector3 &t, Vector3 &b) noexcept
        {
            const Vector3 ref = std::abs(n.y) < 0.99f ? Vector3{0.f, 1.f, 0.f} : Vector3{1.f, 0.f, 0.f};
            t                 = SafeNorm(ref.Cross(n), {1.f, 0.f, 0.f});
            b                 = n.Cross(t);
        }

        // Stateless hash-based 3D smooth value noise + curl (matches ParticleCommon.slangh identically).
        float Hash3ToFloat(int32_t ix, int32_t iy, int32_t iz, uint32_t seed) noexcept
        {
            const uint32_t h = PcgHash(static_cast<uint32_t>(ix) * 374761393u ^ static_cast<uint32_t>(iy) * 668265263u ^
                                       static_cast<uint32_t>(iz) * 2147483647u ^ seed);
            return PcgUnitFloat(h) * 2.f - 1.f;
        }

        float Fade5(float t) noexcept
        {
            return t * t * t * (t * (t * 6.f - 15.f) + 10.f);
        }

        float ValueNoise3D(const Vector3 &p, uint32_t seed) noexcept
        {
            const float   fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
            const int32_t ix = static_cast<int32_t>(fx), iy = static_cast<int32_t>(fy), iz = static_cast<int32_t>(fz);
            const float   tx = Fade5(p.x - fx), ty = Fade5(p.y - fy), tz = Fade5(p.z - fz);
            const auto    lerp = [](float a, float b, float u) { return a + (b - a) * u; };
            const float   n000 = Hash3ToFloat(ix, iy, iz, seed);
            const float   n100 = Hash3ToFloat(ix + 1, iy, iz, seed);
            const float   n010 = Hash3ToFloat(ix, iy + 1, iz, seed);
            const float   n110 = Hash3ToFloat(ix + 1, iy + 1, iz, seed);
            const float   n001 = Hash3ToFloat(ix, iy, iz + 1, seed);
            const float   n101 = Hash3ToFloat(ix + 1, iy, iz + 1, seed);
            const float   n011 = Hash3ToFloat(ix, iy + 1, iz + 1, seed);
            const float   n111 = Hash3ToFloat(ix + 1, iy + 1, iz + 1, seed);
            const float   nx00 = lerp(n000, n100, tx);
            const float   nx10 = lerp(n010, n110, tx);
            const float   nx01 = lerp(n001, n101, tx);
            const float   nx11 = lerp(n011, n111, tx);
            const float   nxy0 = lerp(nx00, nx10, ty);
            const float   nxy1 = lerp(nx01, nx11, ty);
            return lerp(nxy0, nxy1, tz);
        }

        Vector3 PotentialFbm(const Vector3 &p, uint32_t octaves) noexcept
        {
            Vector3 sum{0.f, 0.f, 0.f};
            float   amp  = 1.f;
            float   freq = 1.f;
            for (uint32_t o = 0; o < octaves; ++o) {
                const Vector3 q = p * freq;
                sum.x += ValueNoise3D(q, 101u + o * 97u) * amp;
                sum.y += ValueNoise3D(q, 313u + o * 97u) * amp;
                sum.z += ValueNoise3D(q, 617u + o * 97u) * amp;
                freq *= 2.f;
                amp *= 0.5f;
            }
            return sum;
        }

        Vector3 EvaluateCurlNoise(const Vector3 &pos, float freq, float amp, const Vector3 &scroll, float time, uint32_t octaves) noexcept
        {
            const Vector3 p   = pos * freq + scroll * time;
            constexpr float eps = 0.05f;
            const Vector3 dxp = PotentialFbm({p.x + eps, p.y, p.z}, octaves);
            const Vector3 dxn = PotentialFbm({p.x - eps, p.y, p.z}, octaves);
            const Vector3 dyp = PotentialFbm({p.x, p.y + eps, p.z}, octaves);
            const Vector3 dyn = PotentialFbm({p.x, p.y - eps, p.z}, octaves);
            const Vector3 dzp = PotentialFbm({p.x, p.y, p.z + eps}, octaves);
            const Vector3 dzn = PotentialFbm({p.x, p.y, p.z - eps}, octaves);
            const float   inv = 0.5f / eps;
            const float   cx  = (dyp.z - dyn.z) * inv - (dzp.y - dzn.y) * inv;
            const float   cy  = (dzp.x - dzn.x) * inv - (dxp.z - dxn.z) * inv;
            const float   cz  = (dxp.y - dxn.y) * inv - (dyp.x - dyn.x) * inv;
            return Vector3{cx, cy, cz} * amp;
        }

        float SanitizeFinite(float v, float fallback = 0.f) noexcept
        {
            return std::isfinite(v) ? v : fallback;
        }

        float ResolveUserFloat(std::span<const ParticleUserParamValue> params, uint32_t idx, float scale, float bias, float fallback) noexcept
        {
            if (idx == INVALID_PARTICLE_SLOT || idx >= params.size())
                return fallback;
            return SanitizeFinite(params[idx].floatValue * scale + bias, fallback);
        }

        void ResolveDynamicArena(const CompiledEmitterProgram &program,
                                 const EmitterFrameInput      &input,
                                 float                         emitterNormAge,
                                 std::vector<Vector4>         &outArena)
        {
            outArena.assign(program.dynamicFloat4Count, Vector4{0.f, 0.f, 0.f, 0.f});
            for (const auto &b : program.dynamicBindings) {
                if (b.dynamicFloat4Index >= outArena.size())
                    continue;
                if (b.kind == DynamicBindingKind::CURVE_SCALAR) {
                    if (b.channel < 4u && b.lutRow != INVALID_PARTICLE_SLOT)
                        outArena[b.dynamicFloat4Index].v[b.channel] =
                            SanitizeFinite(program.lutAtlas.SampleChannel(b.lutRow, b.lutChannel, emitterNormAge));
                    continue;
                }
                if (b.userParamIndex >= input.resolvedUserParams.size())
                    continue;
                const auto &val = input.resolvedUserParams[b.userParamIndex];
                switch (b.kind) {
                case DynamicBindingKind::FLOAT_SCALAR:
                    if (b.channel < 4u)
                        outArena[b.dynamicFloat4Index].v[b.channel] = SanitizeFinite(val.floatValue * b.scale + b.bias.x);
                    break;
                case DynamicBindingKind::VEC3_XYZ: {
                    const Vector3 v                  = val.vec3Value * b.scale + b.bias;
                    outArena[b.dynamicFloat4Index].x = SanitizeFinite(v.x);
                    outArena[b.dynamicFloat4Index].y = SanitizeFinite(v.y);
                    outArena[b.dynamicFloat4Index].z = SanitizeFinite(v.z);
                    break;
                }
                case DynamicBindingKind::COLOR_RGBA:
                    outArena[b.dynamicFloat4Index] = {SanitizeFinite(val.colorValue.r, 1.f), SanitizeFinite(val.colorValue.g, 1.f),
                                                      SanitizeFinite(val.colorValue.b, 1.f), SanitizeFinite(val.colorValue.a, 1.f)};
                    break;
                default: break;
                }
            }
        }

        Vector3 ToOpSpacePos(const Vector3 &pos, const GpuEmitterFrameHeader &h, bool opIsWorld) noexcept
        {
            const bool simIsWorld = (h.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));
            if (simIsWorld == opIsWorld)
                return pos;
            return opIsWorld ? TransformPoint(h.emitterToWorld, pos) : TransformPoint(h.worldToEmitter, pos);
        }

        Vector3 ToSimSpaceDir(const Vector3 &dir, const GpuEmitterFrameHeader &h, bool opIsWorld) noexcept
        {
            const bool simIsWorld = (h.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));
            if (simIsWorld == opIsWorld)
                return dir;
            return simIsWorld ? TransformDir(h.emitterToWorld, dir) : TransformDir(h.worldToEmitter, dir);
        }

        Vector3 ToOpSpaceDir(const Vector3 &dir, const GpuEmitterFrameHeader &h, bool opIsWorld) noexcept
        {
            const bool simIsWorld = (h.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));
            if (simIsWorld == opIsWorld)
                return dir;
            return opIsWorld ? TransformDir(h.emitterToWorld, dir) : TransformDir(h.worldToEmitter, dir);
        }

        Vector3 ToSimSpacePos(const Vector3 &pos, const GpuEmitterFrameHeader &h, bool opIsWorld) noexcept
        {
            const bool simIsWorld = (h.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));
            if (simIsWorld == opIsWorld)
                return pos;
            return simIsWorld ? TransformPoint(h.emitterToWorld, pos) : TransformPoint(h.worldToEmitter, pos);
        }

    } // namespace

    void ParticleKernels::ExecuteEmitterInit(const CompiledEmitterProgram &program, uint32_t instanceSeed, EmitterRuntimeState &state)
    {
        state                  = {};
        state.delayRemaining   = program.control.startDelay;
        state.lifecycleState   = program.control.startDelay > 0.f ? ParticleEmitterLifecycleState::DELAYED : ParticleEmitterLifecycleState::ACTIVE;
        state.rngState         = program.control.seedMode == ParticleSeedMode::FIXED ? (program.control.fixedSeed ? program.control.fixedSeed : 1u)
                                                                                     : (instanceSeed ? instanceSeed : 1u);
        state.burstNextTime.resize(program.control.bursts.size());
        state.burstFiredCycles.assign(program.control.bursts.size(), 0u);
        for (size_t i = 0; i < program.control.bursts.size(); ++i)
            state.burstNextTime[i] = program.control.bursts[i].time;
        state.resetRequested = true;
        state.initialized    = true;
    }

    void ParticleKernels::ExecuteEmitterUpdate(const CompiledEmitterProgram &program,
                                               const EmitterFrameInput      &input,
                                               uint32_t                      currentAliveCount,
                                               EmitterRuntimeState          &state,
                                               EmitterStepOutput            &output)
    {
        output = {};
        if (!state.initialized)
            ExecuteEmitterInit(program, 1u, state);

        const auto   &ctrl          = program.control;
        const Vector3 worldPos      = {input.emitterToWorld.v[12], input.emitterToWorld.v[13], input.emitterToWorld.v[14]};
        Vector3       emitterVel{0.f, 0.f, 0.f};
        float         movedDistance = 0.f;
        const float   dt            = (std::isfinite(input.deltaSeconds) && input.deltaSeconds > 0.f) ? input.deltaSeconds : 0.f;
        if (state.hasPrevWorldPos && dt > 0.f) {
            const Vector3 delta = worldPos - state.prevWorldPos;
            movedDistance       = delta.Length();
            emitterVel          = delta * (1.f / dt);
        }
        state.prevWorldPos    = worldPos;
        state.hasPrevWorldPos = true;

        const bool paused        = input.culled;
        const bool shouldAdvance = !paused && dt > 0.f && state.lifecycleState != ParticleEmitterLifecycleState::COMPLETE &&
                                   state.lifecycleState != ParticleEmitterLifecycleState::INACTIVE;

        uint32_t requestedSpawn = 0u;
        float    simDt          = 0.f;
        if (shouldAdvance) {
            float effectiveDt = dt;
            if (state.lifecycleState == ParticleEmitterLifecycleState::DELAYED) {
                if (effectiveDt < state.delayRemaining) {
                    state.delayRemaining -= effectiveDt;
                    effectiveDt = 0.f;
                } else {
                    effectiveDt -= state.delayRemaining;
                    state.delayRemaining = 0.f;
                    state.lifecycleState = ParticleEmitterLifecycleState::ACTIVE;
                }
            }
            simDt = effectiveDt;

            if (effectiveDt > 0.f && state.lifecycleState == ParticleEmitterLifecycleState::ACTIVE) {
                state.emitterAge += effectiveDt;
                const float normAge = ctrl.duration > 0.f ? std::clamp(state.emitterAge / ctrl.duration, 0.f, 1.f) : 0.f;

                // Resolve combined rate scale.
                float rateScale = ctrl.rateScaleConstant;
                if (ctrl.rateScaleUserParamIndex != INVALID_PARTICLE_SLOT)
                    rateScale *= std::max(
                        0.f, ResolveUserFloat(input.resolvedUserParams, ctrl.rateScaleUserParamIndex, ctrl.rateScaleScale, ctrl.rateScaleBias, 1.f));
                rateScale *= std::max(0.f, input.componentRateScale) * std::max(0.f, input.lodRateScale);

                const bool canSpawn = input.allowSpawn && rateScale > 0.f;
                double     totalReq = 0.0;
                if (canSpawn) {
                    float rate = ctrl.spawnRateConstant;
                    if (ctrl.spawnRateLutRow != INVALID_PARTICLE_SLOT)
                        rate += std::max(0.f, program.lutAtlas.SampleChannel(ctrl.spawnRateLutRow, ctrl.spawnRateLutChannel, normAge));
                    if (ctrl.spawnRateUserParamIndex != INVALID_PARTICLE_SLOT)
                        rate += std::max(0.f, ResolveUserFloat(input.resolvedUserParams, ctrl.spawnRateUserParamIndex, ctrl.spawnRateScale,
                                                               ctrl.spawnRateBias, 0.f));

                    const double acc   = static_cast<double>(state.spawnCarry) + static_cast<double>(rate) * rateScale * effectiveDt;
                    const double whole = std::floor(acc);
                    state.spawnCarry   = static_cast<float>(acc - whole);
                    totalReq           = whole;

                    // SpawnPerUnit (distance-based trail emission).
                    float perUnitRate = ctrl.spawnPerUnitRate;
                    if (ctrl.spawnPerUnitUserParamIndex != INVALID_PARTICLE_SLOT)
                        perUnitRate += std::max(0.f, ResolveUserFloat(input.resolvedUserParams, ctrl.spawnPerUnitUserParamIndex,
                                                                      ctrl.spawnPerUnitScale, ctrl.spawnPerUnitBias, 0.f));
                    if (perUnitRate > 0.f && (movedDistance / dt) >= ctrl.spawnPerUnitMinSpeed) {
                        const double activeDist = static_cast<double>(movedDistance) * (static_cast<double>(effectiveDt) / static_cast<double>(dt));
                        const double distAcc    = static_cast<double>(state.distanceCarry) + activeDist * perUnitRate * rateScale;
                        const double distWhole  = std::floor(distAcc);
                        state.distanceCarry     = static_cast<float>(distAcc - distWhole);
                        totalReq += distWhole;
                    }
                }

                // Multi-burst timeline schedule: always advance missed windows so bursts never stall after pauses.
                constexpr uint32_t kMaxBurstFiresPerStep = 256u;
                for (size_t i = 0; i < ctrl.bursts.size(); ++i) {
                    const auto &b = ctrl.bursts[i];
                    uint32_t    stepFires = 0u;
                    while (stepFires < kMaxBurstFiresPerStep && (b.cycles == 0u || state.burstFiredCycles[i] < b.cycles) &&
                           state.burstNextTime[i] <= state.emitterAge) {
                        if (canSpawn && b.countMax >= b.countMin) {
                            const uint32_t h = PcgCombine(state.rngState, state.frameCounter, static_cast<uint32_t>(i * 31u + state.burstFiredCycles[i]));
                            if (b.probability >= 1.f || PcgUnitFloat(h) <= b.probability) {
                                const uint32_t hCount = PcgHash(h ^ 0x9e3779b9u);
                                const uint32_t span   = b.countMax - b.countMin;
                                const uint32_t delta  = (span == 0u) ? 0u : (span == UINT32_MAX ? hCount : (hCount % (span + 1u)));
                                const uint32_t cnt    = b.countMin + delta;
                                totalReq += static_cast<double>(cnt) * rateScale;
                            }
                        }
                        ++state.burstFiredCycles[i];
                        ++stepFires;
                        if (b.interval > 0.f) {
                            const float nextTime = state.burstNextTime[i] + b.interval;
                            if (!(nextTime > state.burstNextTime[i])) {
                                state.burstNextTime[i] = ctrl.duration + 1.f;
                                break;
                            }
                            state.burstNextTime[i] = nextTime;
                        } else {
                            state.burstNextTime[i] = ctrl.duration + 1.f;
                            break;
                        }
                    }
                }

                if (canSpawn)
                    requestedSpawn = static_cast<uint32_t>(std::min(totalReq, static_cast<double>(std::min(program.capacity, input.maxSpawnBudget))));

                // Loop cycle wrap or completion transition.
                if (state.emitterAge >= ctrl.duration) {
                    const bool continueLoop =
                        (ctrl.loopMode == ParticleLoopMode::INFINITE) ||
                        (ctrl.loopMode == ParticleLoopMode::COUNT && (state.loopIndex + 1u) < ctrl.loopCount);
                    if (continueLoop) {
                        state.emitterAge = std::fmod(state.emitterAge, ctrl.duration);
                        ++state.loopIndex;
                        for (size_t i = 0; i < ctrl.bursts.size(); ++i) {
                            state.burstNextTime[i]    = ctrl.bursts[i].time;
                            state.burstFiredCycles[i] = 0u;
                        }
                    } else {
                        state.emitterAge = ctrl.duration;
                        if (ctrl.completionMode == ParticleCompletionMode::KILL_IMMEDIATELY) {
                            requestedSpawn       = 0u;
                            state.lifecycleState = ParticleEmitterLifecycleState::COMPLETE;
                        } else {
                            state.lifecycleState = (currentAliveCount == 0u && requestedSpawn == 0u) ? ParticleEmitterLifecycleState::COMPLETE
                                                                                                     : ParticleEmitterLifecycleState::COMPLETING;
                        }
                    }
                }
            } else if (state.lifecycleState == ParticleEmitterLifecycleState::COMPLETING && currentAliveCount == 0u) {
                state.lifecycleState = ParticleEmitterLifecycleState::COMPLETE;
            }
        }

        const float finalNormAge = ctrl.duration > 0.f ? std::clamp(state.emitterAge / ctrl.duration, 0.f, 1.f) : 0.f;
        ResolveDynamicArena(program, input, finalNormAge, output.dynamicArena);

        auto &h             = output.header;
        h.emitterToWorld    = input.emitterToWorld;
        h.worldToEmitter    = input.worldToEmitter;
        h.emitterVelocityDt = {emitterVel.x, emitterVel.y, emitterVel.z, shouldAdvance ? simDt : 0.f};
        h.timing            = {finalNormAge, state.emitterAge + static_cast<float>(state.loopIndex) * ctrl.duration, 0.f, 0.f};
        h.spawnOpOffset       = program.spawnOpOffset;
        h.spawnOpCount        = program.spawnOpCount;
        h.solverOpOffset      = program.solverOpOffset;
        h.solverOpCount       = program.solverOpCount;
        h.spawnCount          = requestedSpawn;
        h.frameSeed           = PcgCombine(state.rngState, ++state.frameCounter, static_cast<uint32_t>(state.totalSpawned));
        h.capacity            = program.capacity;
        h.simSpace            = static_cast<uint32_t>(program.simSpace);
        h.lutWidth            = program.lutAtlas.width;
        h.lutRows             = program.lutAtlas.rowCount;
        h.subUvCols           = program.subUvColumns;
        h.subUvRows           = program.subUvRows;
        h.eventTriggerMask    = program.eventTriggerMask;
        h.maxEventsOut        = program.eventTriggerMask != 0u ? MAX_PARTICLE_EVENTS_PER_FRAME : 0u;

        state.totalSpawned += requestedSpawn;
        output.shouldSimulate = shouldAdvance || requestedSpawn > 0u;
        output.resetRequested = state.resetRequested;
        if (state.resetRequested && ctrl.warmupSeconds > 0.f) {
            const uint32_t steps  = std::clamp(static_cast<uint32_t>(std::ceil(ctrl.warmupSeconds * 30.f)), 1u, 32u);
            output.warmupSubsteps = steps;
            output.warmupSubDt    = ctrl.warmupSeconds / static_cast<float>(steps);
        }
        state.resetRequested = false;
    }

    namespace {
        void RunSpawnOps(const CompiledEmitterProgram &program,
                         const GpuEmitterFrameHeader  &header,
                         std::span<const Vector4>      dynamicArena,
                         uint32_t                      spawnIdx,
                         uint32_t                      totalToSpawn,
                         ParticleState                &p)
        {
            const auto arena    = std::span<const Vector4>{program.paramArena};
            uint32_t   stream   = 1u;
            const auto nextRand = [&]() -> uint32_t { return PcgCombine(p.seed, stream++, 0x27d4eb2du); };
            const bool simWorld = (header.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));

            Vector3 shapeNormal{0.f, 1.f, 0.f};

            if (header.spawnOpOffset > program.opStream.size())
                return;
            const size_t spawnOpCount = std::min<size_t>(header.spawnOpCount, program.opStream.size() - header.spawnOpOffset);

            for (size_t i = 0u; i < spawnOpCount; ++i) {
                const auto &op = program.opStream[header.spawnOpOffset + i];
                if (op.opCode >= static_cast<uint32_t>(ParticleOpCode::END))
                    continue;
                const auto     code    = static_cast<ParticleOpCode>(op.opCode);
                const uint32_t dynMask = (op.flags >> GPU_OP_DYN_MASK_SHIFT) & 0xfu;

                switch (code) {
                case ParticleOpCode::INIT_ATTRIBUTES: {
                    GpuInitAttributesParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    float life = PcgRange(nextRand(), cfg.lifetimeSizeRange.x, cfg.lifetimeSizeRange.y);
                    float mass = PcgRange(nextRand(), cfg.massSubUvRange.x, cfg.massSubUvRange.y);
                    float size = PcgRange(nextRand(), cfg.lifetimeSizeRange.z, cfg.lifetimeSizeRange.w);
                    if (op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size()) {
                        const Vector4 &d0 = dynamicArena[op.dynamicSlot];
                        if (dynMask & 1u)
                            life = d0.x;
                        if (dynMask & 2u)
                            mass = d0.y;
                        if (dynMask & 4u)
                            size = d0.z;
                    }
                    p.lifetime        = std::max(1e-4f, SanitizeFinite(life, 1.f));
                    p.invMass         = (std::isfinite(mass) && mass > 1e-5f) ? (1.f / mass) : 1.f;
                    p.size            = std::max(0.f, SanitizeFinite(size, 0.f));
                    p.initialSize     = {p.size * cfg.sizeScale2DAndColorLut.x, p.size * cfg.sizeScale2DAndColorLut.y};
                    p.rotation        = PcgRange(nextRand(), cfg.rotAngVelRange.x, cfg.rotAngVelRange.y);
                    p.angularVelocity = PcgRange(nextRand(), cfg.rotAngVelRange.z, cfg.rotAngVelRange.w);
                    if (op.flags & GPU_OP_FLAG_RANDOM_SUB_UV) {
                        const uint32_t totalCells = std::max(1u, header.subUvCols * header.subUvRows);
                        p.subUv                   = static_cast<float>(nextRand() % totalCells);
                    } else {
                        p.subUv = PcgRange(nextRand(), cfg.massSubUvRange.z, cfg.massSubUvRange.w);
                    }

                    const uint32_t rawColorMode = static_cast<uint32_t>(std::max(0.f, cfg.sizeScale2DAndColorLut.w));
                    const auto     colorMode    = rawColorMode < static_cast<uint32_t>(ParticleColorParamMode::END)
                                                      ? static_cast<ParticleColorParamMode>(rawColorMode)
                                                      : ParticleColorParamMode::CONSTANT;
                    if (colorMode == ParticleColorParamMode::RANDOM_BETWEEN) {
                        const float u = PcgUnitFloat(nextRand());
                        p.color       = {cfg.colorMin.x + (cfg.colorMax.x - cfg.colorMin.x) * u,
                                         cfg.colorMin.y + (cfg.colorMax.y - cfg.colorMin.y) * u,
                                         cfg.colorMin.z + (cfg.colorMax.z - cfg.colorMin.z) * u,
                                         cfg.colorMin.w + (cfg.colorMax.w - cfg.colorMin.w) * u};
                    } else if (colorMode == ParticleColorParamMode::GRADIENT) {
                        const uint32_t lutRow = static_cast<uint32_t>(std::max(0.f, cfg.sizeScale2DAndColorLut.z));
                        const Vector4  c      = program.lutAtlas.Sample(lutRow, PcgUnitFloat(nextRand()));
                        p.color               = {c.x, c.y, c.z, c.w};
                    } else if ((dynMask & 8u) && op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot + 1u < dynamicArena.size()) {
                        const Vector4 &dc = dynamicArena[op.dynamicSlot + 1u];
                        p.color           = {dc.x, dc.y, dc.z, dc.w};
                    } else {
                        p.color = {cfg.colorMin.x, cfg.colorMin.y, cfg.colorMin.z, cfg.colorMin.w};
                    }
                    p.initialColorPacked = PackRgba8(p.color);
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_POINT: {
                    GpuShapePointParams cfg;
                    if (ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        p.position += Vector3{cfg.offset.x, cfg.offset.y, cfg.offset.z};
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_BOX: {
                    GpuShapeBoxParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    Vector3 local{(PcgUnitFloat(nextRand()) * 2.f - 1.f) * cfg.halfExtentPad.x,
                                  (PcgUnitFloat(nextRand()) * 2.f - 1.f) * cfg.halfExtentPad.y,
                                  (PcgUnitFloat(nextRand()) * 2.f - 1.f) * cfg.halfExtentPad.z};
                    if (op.flags & GPU_OP_FLAG_SURFACE_ONLY) {
                        const uint32_t face = nextRand() % 6u;
                        const float    sign = (face & 1u) ? 1.f : -1.f;
                        const uint32_t axis = face >> 1u;
                        local.v[axis]       = sign * cfg.halfExtentPad.v[axis];
                        shapeNormal         = {0.f, 0.f, 0.f};
                        shapeNormal.v[axis] = sign;
                        shapeNormal         = SafeNorm(TransformDir(cfg.localTransform, shapeNormal), {0.f, 1.f, 0.f});
                    }
                    p.position += TransformPoint(cfg.localTransform, local);
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_SPHERE: {
                    GpuShapeSphereParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    float z = PcgUnitFloat(nextRand()) * 2.f - 1.f;
                    if (op.flags & GPU_OP_FLAG_HEMISPHERE)
                        z = std::abs(z);
                    const float   phi = PcgUnitFloat(nextRand()) * kTwoPi;
                    const float   rxy = std::sqrt(std::max(0.f, 1.f - z * z));
                    const Vector3 dir{rxy * std::cos(phi), z, rxy * std::sin(phi)};
                    float         r = cfg.offsetRadius.w;
                    if (!(op.flags & GPU_OP_FLAG_SURFACE_ONLY)) {
                        const float minR = r * (1.f - std::clamp(cfg.shellAndFlags.x, 0.f, 1.f));
                        const float u    = PcgUnitFloat(nextRand());
                        const float min3 = minR * minR * minR;
                        const float max3 = r * r * r;
                        r                = std::cbrt(min3 + (max3 - min3) * u);
                    }
                    p.position += Vector3{cfg.offsetRadius.x, cfg.offsetRadius.y, cfg.offsetRadius.z} + dir * r;
                    shapeNormal = dir;
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_CONE: {
                    GpuShapeConeParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    const float   angle = PcgUnitFloat(nextRand()) * kTwoPi;
                    const float   radU  = (op.flags & GPU_OP_FLAG_SURFACE_ONLY) ? 1.f : std::sqrt(PcgUnitFloat(nextRand()));
                    const float   h     = PcgUnitFloat(nextRand()) * cfg.geom.z;
                    const float   rAtH  = (cfg.geom.x + h * std::tan(cfg.geom.y)) * radU;
                    const Vector3 loc{std::cos(angle) * rAtH, h, std::sin(angle) * rAtH};
                    const float   sAng = std::sin(cfg.geom.y * radU);
                    const float   cAng = std::cos(cfg.geom.y * radU);
                    const Vector3 nLoc{std::cos(angle) * sAng, cAng, std::sin(angle) * sAng};
                    p.position += TransformPoint(cfg.localTransform, loc);
                    shapeNormal = SafeNorm(TransformDir(cfg.localTransform, nLoc), {0.f, 1.f, 0.f});
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_CYLINDER: {
                    GpuShapeCylinderParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    const float   angle = PcgUnitFloat(nextRand()) * kTwoPi;
                    const float   r     = cfg.geom.x * ((op.flags & GPU_OP_FLAG_SURFACE_ONLY) ? 1.f : std::sqrt(PcgUnitFloat(nextRand())));
                    const float   y     = (PcgUnitFloat(nextRand()) - 0.5f) * cfg.geom.y;
                    const Vector3 loc{std::cos(angle) * r, y, std::sin(angle) * r};
                    p.position += TransformPoint(cfg.localTransform, loc);
                    shapeNormal = SafeNorm(TransformDir(cfg.localTransform, {std::cos(angle), 0.f, std::sin(angle)}), {0.f, 1.f, 0.f});
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_RING: {
                    GpuShapeRingParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    float rScale = cfg.extra.x;
                    if ((dynMask & 1u) && op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size())
                        rScale = std::max(0.f, dynamicArena[op.dynamicSlot].x);
                    const uint32_t distMode = static_cast<uint32_t>(std::max(0.f, cfg.extra.y) + 0.5f);
                    const float    startA   = cfg.geom.z;
                    const float    arcA     = cfg.geom.w > 0.f ? cfg.geom.w : kTwoPi;
                    float          angle    = 0.f;
                    if (distMode == static_cast<uint32_t>(ParticleRingDistribution::UNIFORM)) {
                        const float denom = static_cast<float>(std::max(1u, totalToSpawn));
                        angle             = startA + ((static_cast<float>(spawnIdx) + PcgUnitFloat(nextRand())) / denom) * arcA;
                    } else if (distMode == static_cast<uint32_t>(ParticleRingDistribution::SWEEP_OVER_LIFE)) {
                        const float denom  = static_cast<float>(std::max(1u, totalToSpawn));
                        const float jitter = (PcgUnitFloat(nextRand()) - 0.5f) * 0.04f;
                        const float sweepU = std::fmod(header.timing.x + (static_cast<float>(spawnIdx) / denom) * 0.02f + jitter + 1.f, 1.f);
                        angle              = startA + sweepU * arcA;
                    } else {
                        angle = startA + PcgUnitFloat(nextRand()) * arcA;
                    }
                    const float r0   = cfg.geom.x * rScale;
                    const float r1   = cfg.geom.y * rScale;
                    const float r    = std::sqrt(std::max(0.f, r0 * r0 + (r1 * r1 - r0 * r0) * PcgUnitFloat(nextRand())));
                    p.position += TransformPoint(cfg.localTransform, {std::cos(angle) * r, 0.f, std::sin(angle) * r});
                    shapeNormal = SafeNorm(TransformDir(cfg.localTransform, {std::cos(angle), 0.f, std::sin(angle)}), {0.f, 1.f, 0.f});
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_LINE: {
                    GpuShapeLineParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    const float   u = PcgUnitFloat(nextRand());
                    const Vector3 a{cfg.startPad.x, cfg.startPad.y, cfg.startPad.z};
                    const Vector3 b{cfg.endPad.x, cfg.endPad.y, cfg.endPad.z};
                    p.position += a + (b - a) * u;
                    break;
                }
                case ParticleOpCode::SPAWN_SHAPE_TORUS: {
                    GpuShapeTorusParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    const float   theta = PcgUnitFloat(nextRand()) * (cfg.geom.z > 0.f ? cfg.geom.z : kTwoPi);
                    const float   phi   = PcgUnitFloat(nextRand()) * kTwoPi;
                    const float   tubeR = cfg.geom.y * ((op.flags & GPU_OP_FLAG_SURFACE_ONLY) ? 1.f : std::sqrt(PcgUnitFloat(nextRand())));
                    const float   ringR = cfg.geom.x + tubeR * std::cos(phi);
                    const Vector3 loc{std::cos(theta) * ringR, std::sin(phi) * tubeR, std::sin(theta) * ringR};
                    const Vector3 nLoc{std::cos(theta) * std::cos(phi), std::sin(phi), std::sin(theta) * std::cos(phi)};
                    p.position += TransformPoint(cfg.localTransform, loc);
                    shapeNormal = SafeNorm(TransformDir(cfg.localTransform, nLoc), {0.f, 1.f, 0.f});
                    break;
                }
                case ParticleOpCode::INIT_VELOCITY_LINEAR: {
                    GpuVelocityLinearParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    if ((dynMask & 1u) && op.dynamicSlot < dynamicArena.size()) {
                        const Vector4 &dv = dynamicArena[op.dynamicSlot];
                        p.velocity += Vector3{dv.x, dv.y, dv.z};
                    } else if (cfg.velMin.w > 0.5f) {
                        p.velocity += Vector3{PcgRange(nextRand(), cfg.velMin.x, cfg.velMax.x),
                                              PcgRange(nextRand(), cfg.velMin.y, cfg.velMax.y),
                                              PcgRange(nextRand(), cfg.velMin.z, cfg.velMax.z)};
                    } else {
                        p.velocity += Vector3{cfg.velMin.x, cfg.velMin.y, cfg.velMin.z};
                    }
                    break;
                }
                case ParticleOpCode::INIT_VELOCITY_RADIAL: {
                    GpuVelocityRadialParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    float spd = PcgRange(nextRand(), cfg.originAndSpeedMin.w, cfg.speedMaxPad.x);
                    if ((dynMask & 2u) && op.dynamicSlot < dynamicArena.size())
                        spd = dynamicArena[op.dynamicSlot].w;
                    const Vector3 rel = p.position - Vector3{cfg.originAndSpeedMin.x, cfg.originAndSpeedMin.y, cfg.originAndSpeedMin.z};
                    const Vector3 dir = SafeNorm(rel, shapeNormal);
                    p.velocity += dir * spd;
                    break;
                }
                case ParticleOpCode::INIT_VELOCITY_CONE: {
                    GpuVelocityConeParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    float spd = PcgRange(nextRand(), cfg.speedRange.x, cfg.speedRange.y);
                    if ((dynMask & 2u) && op.dynamicSlot < dynamicArena.size())
                        spd = dynamicArena[op.dynamicSlot].w;
                    const Vector3 axis{cfg.axisAndAngle.x, cfg.axisAndAngle.y, cfg.axisAndAngle.z};
                    Vector3       t{}, b{};
                    BuildOrthonormalBasis(axis, t, b);
                    const float   cosMax = std::cos(cfg.axisAndAngle.w);
                    const float   cosA   = cosMax + (1.f - cosMax) * PcgUnitFloat(nextRand());
                    const float   sinA   = std::sqrt(std::max(0.f, 1.f - cosA * cosA));
                    const float   phi    = PcgUnitFloat(nextRand()) * kTwoPi;
                    const Vector3 dir    = axis * cosA + (t * std::cos(phi) + b * std::sin(phi)) * sinA;
                    p.velocity += dir * spd;
                    break;
                }
                case ParticleOpCode::INHERIT_EMITTER_VELOCITY: {
                    GpuInheritVelocityParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    const Vector3 emVel{header.emitterVelocityDt.x, header.emitterVelocityDt.y, header.emitterVelocityDt.z};
                    const Vector3 localEmVel = TransformDir(header.worldToEmitter, emVel);
                    p.velocity += localEmVel * cfg.ratioPad.x;
                    break;
                }
                case ParticleOpCode::INIT_VELOCITY_TANGENTIAL: {
                    GpuVelocityTangentialParams cfg;
                    if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                        break;
                    float tangSpd  = PcgRange(nextRand(), cfg.originAndTangMin.w, cfg.axisAndTangMax.w);
                    float radSpd   = PcgRange(nextRand(), cfg.radAxialRange.x, cfg.radAxialRange.y);
                    float axialSpd = PcgRange(nextRand(), cfg.radAxialRange.z, cfg.radAxialRange.w);
                    if (op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size()) {
                        const Vector4 &d = dynamicArena[op.dynamicSlot];
                        if (dynMask & 1u)
                            tangSpd = d.x;
                        if (dynMask & 2u)
                            radSpd = d.y;
                        if (dynMask & 4u)
                            axialSpd = d.z;
                    }
                    const Vector3 origin{cfg.originAndTangMin.x, cfg.originAndTangMin.y, cfg.originAndTangMin.z};
                    const Vector3 axis{cfg.axisAndTangMax.x, cfg.axisAndTangMax.y, cfg.axisAndTangMax.z};
                    Vector3       fbT{}, fbB{};
                    BuildOrthonormalBasis(axis, fbT, fbB);
                    const Vector3 rel       = p.position - origin;
                    const Vector3 radial    = rel - axis * rel.Dot(axis);
                    const Vector3 snProj    = shapeNormal - axis * shapeNormal.Dot(axis);
                    const Vector3 fallbackR = SafeNorm(snProj, fbT);
                    const Vector3 rDir      = SafeNorm(radial, fallbackR);
                    const Vector3 tangDir   = SafeNorm(axis.Cross(rDir), fbB);
                    p.velocity += tangDir * tangSpd + rDir * radSpd + axis * axialSpd;
                    break;
                }
                default: break;
                }
            }
        }

        void PushEvent(std::vector<GpuParticleEvent> *eventsOut,
                       const GpuEmitterFrameHeader   &header,
                       const Vector3                 &pos,
                       const Vector3                 &vel,
                       const Color                   &col,
                       float                          size,
                       float                          age,
                       uint32_t                       seed,
                       ParticleEventTrigger           trigger)
        {
            if (!eventsOut || eventsOut->size() >= header.maxEventsOut)
                return;
            const bool    simWorld = (header.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));
            const Vector3 wPos     = simWorld ? pos : TransformPoint(header.emitterToWorld, pos);
            const Vector3 wVel     = simWorld ? vel : TransformDir(header.emitterToWorld, vel);
            GpuParticleEvent evt;
            evt.positionSize = {wPos.x, wPos.y, wPos.z, size};
            evt.velocityAge  = {wVel.x, wVel.y, wVel.z, age};
            evt.color        = {col.r, col.g, col.b, col.a};
            evt.seed         = seed;
            evt.trigger      = static_cast<uint32_t>(trigger);
            eventsOut->push_back(evt);
        }

    } // namespace

    void ParticleKernels::ExecuteParticleSpawn(const CompiledEmitterProgram  &program,
                                               const GpuEmitterFrameHeader   &header,
                                               std::span<const Vector4>       dynamicArena,
                                               CpuParticlePool               &pool,
                                               std::vector<GpuParticleEvent> *eventsOut)
    {
        if (header.spawnCount == 0u || pool.freeList.empty())
            return;

        const uint32_t toSpawn  = std::min<uint32_t>(header.spawnCount, static_cast<uint32_t>(pool.freeList.size()));
        const bool     simWorld = (header.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));
        const bool     emitBirth =
            eventsOut != nullptr && (header.eventTriggerMask & (1u << static_cast<uint32_t>(ParticleEventTrigger::ON_BIRTH))) != 0u;

        for (uint32_t spawnIdx = 0u; spawnIdx < toSpawn; ++spawnIdx) {
            uint32_t slot = 0u;
            if (!pool.AllocateSlot(slot))
                break;

            ParticleState p;
            p.seed = PcgCombine(header.frameSeed, spawnIdx, 0x517cc1b7u);
            RunSpawnOps(program, header, dynamicArena, spawnIdx, toSpawn, p);

            if (simWorld) {
                p.position = TransformPoint(header.emitterToWorld, p.position);
                p.velocity = TransformDir(header.emitterToWorld, p.velocity);
            }

            pool.WriteSlot(slot, p);
            if (emitBirth)
                PushEvent(eventsOut, header, p.position, p.velocity, p.color, p.size, 0.f, p.seed, ParticleEventTrigger::ON_BIRTH);
        }
    }

    void ParticleKernels::ExecuteParticleSpawnFromEvents(const CompiledEmitterProgram     &program,
                                                         const GpuEmitterFrameHeader      &header,
                                                         std::span<const Vector4>          dynamicArena,
                                                         const GpuSubEmitterSpawnHeader   &rule,
                                                         std::span<const GpuParticleEvent> events,
                                                         CpuParticlePool                  &pool,
                                                         std::vector<GpuParticleEvent>    *eventsOut,
                                                         uint32_t                          maxSpawn)
    {
        if (events.empty() || rule.spawnPerEvent == 0u || maxSpawn == 0u || pool.freeList.empty())
            return;

        const bool simWorld = (header.simSpace == static_cast<uint32_t>(ParticleSimSpace::WORLD));
        const bool emitBirth =
            eventsOut != nullptr && (header.eventTriggerMask & (1u << static_cast<uint32_t>(ParticleEventTrigger::ON_BIRTH))) != 0u;
        const size_t evLimit   = (rule.eventCount > 0u) ? std::min<size_t>(events.size(), rule.eventCount) : events.size();
        uint32_t     globalIdx = 0u;

        for (size_t eIdx = 0; eIdx < evLimit; ++eIdx) {
            const auto &evt = events[eIdx];
            if (evt.trigger != rule.triggerFilter)
                continue;
            const uint32_t probHash = PcgCombine(evt.seed, rule.ruleSeed, static_cast<uint32_t>(eIdx));
            if (rule.probability < 1.f && PcgUnitFloat(probHash) > rule.probability)
                continue;

            const Vector3 parentWPos{evt.positionSize.x, evt.positionSize.y, evt.positionSize.z};
            const Vector3 parentWVel{evt.velocityAge.x, evt.velocityAge.y, evt.velocityAge.z};
            const Vector3 basePos = simWorld ? parentWPos : TransformPoint(header.worldToEmitter, parentWPos);
            const Vector3 baseVel = simWorld ? parentWVel : TransformDir(header.worldToEmitter, parentWVel);

            for (uint32_t k = 0u; k < rule.spawnPerEvent; ++k) {
                if (globalIdx >= maxSpawn)
                    return;
                uint32_t slot = 0u;
                if (!pool.AllocateSlot(slot))
                    return;

                ParticleState p;
                p.seed = PcgCombine(evt.seed, header.frameSeed ^ rule.ruleSeed, globalIdx++);
                RunSpawnOps(program, header, dynamicArena, k, rule.spawnPerEvent, p);

                if (simWorld) {
                    p.position = basePos + TransformDir(header.emitterToWorld, p.position);
                    p.velocity = baseVel * rule.inheritVel + TransformDir(header.emitterToWorld, p.velocity);
                } else {
                    p.position = basePos + p.position;
                    p.velocity = baseVel * rule.inheritVel + p.velocity;
                }
                if (rule.inheritColor != 0u) {
                    p.color = {p.color.r * evt.color.x, p.color.g * evt.color.y, p.color.b * evt.color.z, p.color.a * evt.color.w};
                    p.initialColorPacked = PackRgba8(p.color);
                }
                if (rule.inheritSize > 0.f) {
                    const float s = std::max(0.f, evt.positionSize.w * rule.inheritSize);
                    if (p.size > 1e-5f) {
                        const float ratio = s / p.size;
                        p.initialSize     = {p.initialSize.x * ratio, p.initialSize.y * ratio};
                    } else {
                        p.initialSize = {s, s};
                    }
                    p.size = s;
                }

                pool.WriteSlot(slot, p);
                if (emitBirth)
                    PushEvent(eventsOut, header, p.position, p.velocity, p.color, p.size, 0.f, p.seed, ParticleEventTrigger::ON_BIRTH);
            }
        }
    }

    void ParticleKernels::ExecuteSolverUpdate(const CompiledEmitterProgram  &program,
                                              const GpuEmitterFrameHeader   &header,
                                              std::span<const Vector4>       dynamicArena,
                                              CpuParticlePool               &pool,
                                              std::vector<GpuParticleEvent> *eventsOut)
    {
        const float dt = header.emitterVelocityDt.w;
        if (!(dt > 0.f) || pool.alive.empty())
            return;

        const auto   arena       = std::span<const Vector4>{program.paramArena};
        const float  elapsed     = header.timing.y;
        const size_t count       = pool.alive.size();
        const bool   emitDeath   = eventsOut != nullptr &&
                                   (header.eventTriggerMask & (1u << static_cast<uint32_t>(ParticleEventTrigger::ON_DEATH))) != 0u;
        const bool   emitCollide = eventsOut != nullptr &&
                                   (header.eventTriggerMask & (1u << static_cast<uint32_t>(ParticleEventTrigger::ON_COLLIDE))) != 0u;
        const size_t solverOpCount =
            header.solverOpOffset <= program.opStream.size() ? std::min<size_t>(header.solverOpCount, program.opStream.size() - header.solverOpOffset)
                                                             : 0u;

        // Execute solver ops with op-loop outside chunk inner-loop for cache/SIMD efficiency.
        const auto runRange = [&](size_t begin, size_t end, std::vector<GpuParticleEvent> *localEvents) {
            constexpr size_t kChunk = 256u;
            Vector3          forceAccum[kChunk];
            uint8_t          killed[kChunk];
            uint8_t          collided[kChunk];

            for (size_t base = begin; base < end; base += kChunk) {
                const size_t n = std::min(kChunk, end - base);
                for (size_t k = 0; k < n; ++k) {
                    const uint32_t slot = pool.alive[base + k];
                    pool.ages[slot] += dt;
                    forceAccum[k] = {0.f, 0.f, 0.f};
                    killed[k]     = (pool.ages[slot] >= pool.lifetimes[slot]) ? 1u : 0u;
                    collided[k]   = 0u;
                }

                for (size_t opIdx = 0u; opIdx < solverOpCount; ++opIdx) {
                    const auto &op = program.opStream[header.solverOpOffset + opIdx];
                    if (op.opCode >= static_cast<uint32_t>(ParticleOpCode::END))
                        continue;
                    const auto     code      = static_cast<ParticleOpCode>(op.opCode);
                    const bool     opIsWorld = (op.flags & GPU_OP_FLAG_WORLD_SPACE) != 0u;
                    const uint32_t dynMask   = (op.flags >> GPU_OP_DYN_MASK_SHIFT) & 0xfu;

                    switch (code) {
                    case ParticleOpCode::FORCE_GRAVITY:
                    case ParticleOpCode::FORCE_ACCELERATION: {
                        GpuVectorForceParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        Vector3 vec{cfg.vectorAndStrength.x, cfg.vectorAndStrength.y, cfg.vectorAndStrength.z};
                        float   str = cfg.vectorAndStrength.w;
                        if (op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size()) {
                            const Vector4 &d = dynamicArena[op.dynamicSlot];
                            if (dynMask & 1u)
                                vec = {d.x, d.y, d.z};
                            if (dynMask & 2u)
                                str = d.w;
                        }
                        const Vector3 simAcc = ToSimSpaceDir(vec * str, header, opIsWorld);
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const float    mass = pool.invMasses[slot] > 1e-6f ? (1.f / pool.invMasses[slot]) : 1.f;
                            forceAccum[k] += simAcc * (code == ParticleOpCode::FORCE_GRAVITY ? mass : 1.f);
                        }
                        break;
                    }
                    case ParticleOpCode::FORCE_WIND: {
                        GpuVectorForceParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        Vector3 wind{cfg.vectorAndStrength.x, cfg.vectorAndStrength.y, cfg.vectorAndStrength.z};
                        float   str = cfg.vectorAndStrength.w;
                        if (op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size()) {
                            const Vector4 &d = dynamicArena[op.dynamicSlot];
                            if (dynMask & 1u)
                                wind = {d.x, d.y, d.z};
                            if (dynMask & 2u)
                                str = d.w;
                        }
                        const Vector3 simWind = ToSimSpaceDir(wind, header, opIsWorld);
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            forceAccum[k] += (simWind - pool.velocities[slot]) * str;
                        }
                        break;
                    }
                    case ParticleOpCode::FORCE_POINT_ATTRACTOR: {
                        GpuPointAttractorParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        float str = cfg.falloffKillStrength.z;
                        if ((dynMask & 2u) && op.dynamicSlot < dynamicArena.size())
                            str = dynamicArena[op.dynamicSlot].w;
                        const Vector3 center{cfg.centerRadius.x, cfg.centerRadius.y, cfg.centerRadius.z};
                        const float   rad     = cfg.centerRadius.w;
                        const float   falloff = cfg.falloffKillStrength.x;
                        const float   killRad = cfg.falloffKillStrength.y;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const Vector3  pOp  = ToOpSpacePos(pool.positions[slot], header, opIsWorld);
                            const Vector3  diff = center - pOp;
                            const float    dist = diff.Length();
                            if (killRad > 0.f && dist <= killRad) {
                                killed[k] = 1u;
                                continue;
                            }
                            if (dist > 1e-4f && dist < rad) {
                                const float att = std::pow(1.f - dist / rad, falloff);
                                forceAccum[k] += ToSimSpaceDir(diff * (str * att / dist), header, opIsWorld);
                            }
                        }
                        break;
                    }
                    case ParticleOpCode::FORCE_VORTEX: {
                        GpuVortexParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        float tang = cfg.axisTangential.w;
                        float pull = cfg.radialPullPad.x;
                        if (op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size()) {
                            const Vector4 &d = dynamicArena[op.dynamicSlot];
                            if (dynMask & 1u)
                                tang = d.x;
                            if (dynMask & 2u)
                                pull = d.y;
                        }
                        const Vector3 origin{cfg.originRadius.x, cfg.originRadius.y, cfg.originRadius.z};
                        const float   rad = cfg.originRadius.w;
                        const Vector3 axis{cfg.axisTangential.x, cfg.axisTangential.y, cfg.axisTangential.z};
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot   = pool.alive[base + k];
                            const Vector3  pOp    = ToOpSpacePos(pool.positions[slot], header, opIsWorld);
                            const Vector3  rel    = pOp - origin;
                            const Vector3  radial = rel - axis * rel.Dot(axis);
                            const float    rLen   = radial.Length();
                            if (rLen > 1e-4f && rLen < rad) {
                                const float   att     = 1.f - rLen / rad;
                                const Vector3 rDir    = radial * (1.f / rLen);
                                const Vector3 tangDir = axis.Cross(rDir);
                                const Vector3 fOp     = (tangDir * tang - rDir * pull) * att;
                                forceAccum[k] += ToSimSpaceDir(fOp, header, opIsWorld);
                            }
                        }
                        break;
                    }
                    case ParticleOpCode::FORCE_CURL_NOISE: {
                        GpuCurlNoiseParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        float amp = cfg.freqAmpOctaves.y;
                        if ((dynMask & 2u) && op.dynamicSlot < dynamicArena.size())
                            amp = dynamicArena[op.dynamicSlot].w;
                        const Vector3  scroll{cfg.scrollSpeedPad.x, cfg.scrollSpeedPad.y, cfg.scrollSpeedPad.z};
                        const uint32_t octaves = std::clamp(static_cast<uint32_t>(cfg.freqAmpOctaves.z + 0.5f), 1u, 3u);
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const Vector3  pOp  = ToOpSpacePos(pool.positions[slot], header, opIsWorld);
                            const Vector3  curl = EvaluateCurlNoise(pOp, cfg.freqAmpOctaves.x, amp, scroll, elapsed, octaves);
                            forceAccum[k] += ToSimSpaceDir(curl, header, opIsWorld);
                        }
                        break;
                    }
                    case ParticleOpCode::FORCE_RADIAL_SPRING: {
                        GpuRadialSpringParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        float targetR = cfg.originAndTargetR.w;
                        float stiff   = cfg.axisAndStiff.w;
                        if (op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size()) {
                            const Vector4 &d = dynamicArena[op.dynamicSlot];
                            if (dynMask & 1u)
                                targetR = std::max(0.f, d.x);
                            if (dynMask & 2u)
                                stiff = std::max(0.f, d.y);
                        }
                        const Vector3 origin{cfg.originAndTargetR.x, cfg.originAndTargetR.y, cfg.originAndTargetR.z};
                        const Vector3 axis{cfg.axisAndStiff.x, cfg.axisAndStiff.y, cfg.axisAndStiff.z};
                        Vector3       fbT{}, fbB{};
                        BuildOrthonormalBasis(axis, fbT, fbB);
                        const float   damping     = cfg.dampAxial.x;
                        const float   axialStiff  = cfg.dampAxial.y;
                        const bool    cylindrical = (op.flags & GPU_OP_FLAG_CYLINDRICAL) != 0u;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const Vector3  pOp  = ToOpSpacePos(pool.positions[slot], header, opIsWorld);
                            const Vector3  vOp  = ToOpSpaceDir(pool.velocities[slot], header, opIsWorld);
                            const Vector3  rel  = pOp - origin;
                            Vector3        fOp{0.f, 0.f, 0.f};
                            if (cylindrical) {
                                const float   axDist = rel.Dot(axis);
                                const Vector3 radial = rel - axis * axDist;
                                const float   rLen   = radial.Length();
                                const Vector3 rDir   = SafeNorm(radial, fbT);
                                const float   vRad   = vOp.Dot(rDir);
                                const float   vAx    = vOp.Dot(axis);
                                fOp = rDir * (-(rLen - targetR) * stiff - vRad * damping) + axis * (-axDist * axialStiff - vAx * damping);
                            } else {
                                const float   rLen = rel.Length();
                                const Vector3 rDir = SafeNorm(rel, {0.f, 1.f, 0.f});
                                const float   vRad = vOp.Dot(rDir);
                                fOp                = rDir * (-(rLen - targetR) * stiff - vRad * damping);
                            }
                            forceAccum[k] += ToSimSpaceDir(fOp, header, opIsWorld);
                        }
                        break;
                    }
                    case ParticleOpCode::SOLVE_FORCES_AND_VELOCITY: {
                        GpuSolveForcesParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        float linDrag = cfg.dragAndLimits.x;
                        if ((dynMask & 2u) && op.dynamicSlot < dynamicArena.size())
                            linDrag = std::max(0.f, dynamicArena[op.dynamicSlot].w);
                        const float angDrag  = cfg.dragAndLimits.y;
                        const float maxSpeed = cfg.dragAndLimits.z;
                        const float quadDrag = cfg.dragAndLimits.w;
                        const float linDamp  = linDrag > 0.f ? std::exp(-linDrag * dt) : 1.f;
                        const float angDamp  = angDrag > 0.f ? std::exp(-angDrag * dt) : 1.f;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            Vector3        v    = (pool.velocities[slot] + forceAccum[k] * (pool.invMasses[slot] * dt)) * linDamp;
                            if (quadDrag > 0.f) {
                                const float spd = v.Length();
                                v *= (1.f / (1.f + quadDrag * spd * dt));
                            }
                            if (maxSpeed > 0.f) {
                                const float l2 = v.x * v.x + v.y * v.y + v.z * v.z;
                                if (l2 > maxSpeed * maxSpeed)
                                    v *= (maxSpeed / std::sqrt(l2));
                            }
                            pool.velocities[slot] = v;
                            pool.positions[slot] += v * dt;
                            pool.angularVelocities[slot] *= angDamp;
                            pool.rotations[slot] += pool.angularVelocities[slot] * dt;
                            forceAccum[k] = {0.f, 0.f, 0.f};
                        }
                        break;
                    }
                    case ParticleOpCode::MOD_SIZE_OVER_LIFE: {
                        GpuLutModifierParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const auto mode = cfg.mode < static_cast<uint32_t>(ParticleModifierMode::END)
                                              ? static_cast<ParticleModifierMode>(cfg.mode)
                                              : ParticleModifierMode::OVERRIDE;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const float    t    = std::clamp(pool.ages[slot] / pool.lifetimes[slot], 0.f, 1.f);
                            const float    val  = program.lutAtlas.SampleChannel(cfg.lutRow, cfg.lutChannel, t);
                            if (mode == ParticleModifierMode::MULTIPLY_INITIAL)
                                pool.sizes[slot] = std::max(0.f, pool.initialSizes[slot].x * val);
                            else if (mode == ParticleModifierMode::MULTIPLY_CURRENT)
                                pool.sizes[slot] = std::max(0.f, pool.sizes[slot] * val);
                            else if (mode == ParticleModifierMode::ADD)
                                pool.sizes[slot] = std::max(0.f, pool.sizes[slot] + val * dt);
                            else
                                pool.sizes[slot] = std::max(0.f, val);
                        }
                        break;
                    }
                    case ParticleOpCode::MOD_COLOR_OVER_LIFE: {
                        GpuLutModifierParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const auto mode = cfg.mode < static_cast<uint32_t>(ParticleModifierMode::END)
                                              ? static_cast<ParticleModifierMode>(cfg.mode)
                                              : ParticleModifierMode::OVERRIDE;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const float    t    = std::clamp(pool.ages[slot] / pool.lifetimes[slot], 0.f, 1.f);
                            const Vector4  c    = program.lutAtlas.Sample(cfg.lutRow, t);
                            if (mode == ParticleModifierMode::MULTIPLY_INITIAL) {
                                const Color init  = UnpackRgba8(pool.initialColorsPacked[slot]);
                                pool.colors[slot] = {init.r * c.x, init.g * c.y, init.b * c.z, init.a * c.w};
                            } else if (mode == ParticleModifierMode::MULTIPLY_CURRENT) {
                                pool.colors[slot] = {pool.colors[slot].r * c.x, pool.colors[slot].g * c.y, pool.colors[slot].b * c.z,
                                                     pool.colors[slot].a * c.w};
                            } else if (mode == ParticleModifierMode::ADD) {
                                pool.colors[slot] = {pool.colors[slot].r + c.x, pool.colors[slot].g + c.y, pool.colors[slot].b + c.z,
                                                     std::clamp(pool.colors[slot].a + c.w, 0.f, 1.f)};
                            } else {
                                pool.colors[slot] = {c.x, c.y, c.z, c.w};
                            }
                        }
                        break;
                    }
                    case ParticleOpCode::MOD_ROTATION_OVER_LIFE: {
                        GpuLutModifierParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const auto mode = cfg.mode < static_cast<uint32_t>(ParticleModifierMode::END)
                                              ? static_cast<ParticleModifierMode>(cfg.mode)
                                              : ParticleModifierMode::OVERRIDE;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const float    t    = std::clamp(pool.ages[slot] / pool.lifetimes[slot], 0.f, 1.f);
                            const float    val  = program.lutAtlas.SampleChannel(cfg.lutRow, cfg.lutChannel, t);
                            if (mode == ParticleModifierMode::ADD)
                                pool.rotations[slot] += val * dt;
                            else if (mode == ParticleModifierMode::MULTIPLY_CURRENT)
                                pool.rotations[slot] *= val;
                            else
                                pool.rotations[slot] = val;
                        }
                        break;
                    }
                    case ParticleOpCode::MOD_VELOCITY_SCALE_OVER_LIFE: {
                        GpuLutModifierParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const float    t    = std::clamp(pool.ages[slot] / pool.lifetimes[slot], 0.f, 1.f);
                            const float    s    = program.lutAtlas.SampleChannel(cfg.lutRow, cfg.lutChannel, t);
                            pool.velocities[slot] *= s;
                        }
                        break;
                    }
                    case ParticleOpCode::MOD_COLOR_BY_SPEED: {
                        GpuColorBySpeedParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const auto mode = cfg.mode < static_cast<uint32_t>(ParticleModifierMode::END)
                                              ? static_cast<ParticleModifierMode>(cfg.mode)
                                              : ParticleModifierMode::OVERRIDE;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const float    spd  = pool.velocities[slot].Length();
                            const float    t    = std::clamp((spd - cfg.minSpeed) * cfg.invSpan, 0.f, 1.f);
                            const Vector4  c    = program.lutAtlas.Sample(cfg.lutRow, t);
                            if (mode == ParticleModifierMode::MULTIPLY_INITIAL) {
                                const Color init  = UnpackRgba8(pool.initialColorsPacked[slot]);
                                pool.colors[slot] = {init.r * c.x, init.g * c.y, init.b * c.z, init.a * c.w};
                            } else if (mode == ParticleModifierMode::MULTIPLY_CURRENT) {
                                pool.colors[slot] = {pool.colors[slot].r * c.x, pool.colors[slot].g * c.y, pool.colors[slot].b * c.z,
                                                     pool.colors[slot].a * c.w};
                            } else if (mode == ParticleModifierMode::ADD) {
                                pool.colors[slot] = {pool.colors[slot].r + c.x, pool.colors[slot].g + c.y, pool.colors[slot].b + c.z,
                                                     std::clamp(pool.colors[slot].a + c.w, 0.f, 1.f)};
                            } else {
                                pool.colors[slot] = {c.x, c.y, c.z, c.w};
                            }
                        }
                        break;
                    }
                    case ParticleOpCode::MOD_SUB_UV: {
                        GpuSubUvParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const float    total   = std::max(1.f, cfg.gridAndFps.x * cfg.gridAndFps.y);
                        const uint32_t rawMode = static_cast<uint32_t>(std::max(0.f, cfg.gridAndFps.w));
                        const auto     mode    = rawMode < static_cast<uint32_t>(ParticleSubUvMode::END)
                                                     ? static_cast<ParticleSubUvMode>(rawMode)
                                                     : ParticleSubUvMode::LINEAR_OVER_LIFE;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            const float    t    = std::clamp(pool.ages[slot] / pool.lifetimes[slot], 0.f, 1.f);
                            if (mode == ParticleSubUvMode::LINEAR_OVER_LIFE) {
                                pool.subUvs[slot] = std::min(total - 1.f, t * total);
                            } else if (mode == ParticleSubUvMode::CURVE) {
                                pool.subUvs[slot] = std::max(0.f, program.lutAtlas.SampleChannel(cfg.lutRow, cfg.lutChannel, t));
                            } else if (mode == ParticleSubUvMode::FPS_LOOP) {
                                pool.subUvs[slot] = std::fmod(pool.ages[slot] * cfg.gridAndFps.z, total);
                            }
                        }
                        break;
                    }
                    case ParticleOpCode::MOD_FLICKER: {
                        GpuFlickerParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const bool     affectAlpha = (op.flags & GPU_OP_FLAG_AFFECT_ALPHA) != 0u;
                        const bool     affectSize  = (op.flags & GPU_OP_FLAG_AFFECT_SIZE) != 0u;
                        const uint32_t flickerMode = UnpackOpMode(op.flags);
                        const bool     baseAlpha   = (flickerMode & 1u) != 0u;
                        const bool     baseSize    = (flickerMode & 2u) != 0u;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot  = pool.alive[base + k];
                            const float    phase = PcgUnitFloat(PcgHash(pool.seeds[slot] ^ 0x6c8e9cf5u)) * cfg.freqAmpPhase.z * kTwoPi;
                            const float    wave  = 0.5f + 0.5f * std::sin(kTwoPi * cfg.freqAmpPhase.x * pool.ages[slot] + phase);
                            const float    mod   = std::max(0.f, 1.f - cfg.freqAmpPhase.y * wave);
                            if (affectAlpha)
                                pool.colors[slot].a = baseAlpha ? (UnpackRgba8(pool.initialColorsPacked[slot]).a * mod) : (pool.colors[slot].a * mod);
                            if (affectSize)
                                pool.sizes[slot] = baseSize ? (pool.initialSizes[slot].x * mod) : (pool.sizes[slot] * mod);
                        }
                        break;
                    }
                    case ParticleOpCode::CONSTRAINT_KILL_BOX: {
                        GpuKillBoxParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const bool invert = (op.flags & GPU_OP_FLAG_INVERT_VOLUME) != 0u;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot   = pool.alive[base + k];
                            const Vector3  pOp    = ToOpSpacePos(pool.positions[slot], header, opIsWorld);
                            const bool     inside = pOp.x >= cfg.minPad.x && pOp.x <= cfg.maxPad.x && pOp.y >= cfg.minPad.y &&
                                                    pOp.y <= cfg.maxPad.y && pOp.z >= cfg.minPad.z && pOp.z <= cfg.maxPad.z;
                            if (inside != invert)
                                killed[k] = 1u;
                        }
                        break;
                    }
                    case ParticleOpCode::CONSTRAINT_KILL_SPHERE: {
                        GpuKillSphereParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const bool    invert = (op.flags & GPU_OP_FLAG_INVERT_VOLUME) != 0u;
                        const Vector3 center{cfg.centerRadius.x, cfg.centerRadius.y, cfg.centerRadius.z};
                        const float   rSq = cfg.centerRadius.w * cfg.centerRadius.w;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot   = pool.alive[base + k];
                            const Vector3  d      = ToOpSpacePos(pool.positions[slot], header, opIsWorld) - center;
                            const bool     inside = (d.x * d.x + d.y * d.y + d.z * d.z) <= rSq;
                            if (inside != invert)
                                killed[k] = 1u;
                        }
                        break;
                    }
                    case ParticleOpCode::CONSTRAINT_PLANAR_COLLISION: {
                        GpuPlanarCollisionParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const Vector3 normal{cfg.plane.x, cfg.plane.y, cfg.plane.z};
                        const float   planeD   = cfg.plane.w;
                        const float   bounce   = cfg.response.x;
                        const float   friction = cfg.response.y;
                        const float   pRad     = cfg.response.z;
                        const bool    killHit  = (op.flags & GPU_OP_FLAG_KILL_ON_COLLIDE) != 0u;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            Vector3        pOp  = ToOpSpacePos(pool.positions[slot], header, opIsWorld);
                            const float    dist = pOp.Dot(normal) - planeD - pRad;
                            if (dist < 0.f) {
                                collided[k] = 1u;
                                pOp -= normal * dist;
                                pool.positions[slot] = ToSimSpacePos(pOp, header, opIsWorld);
                                if (killHit) {
                                    killed[k] = 1u;
                                    continue;
                                }
                                Vector3     vOp      = ToOpSpaceDir(pool.velocities[slot], header, opIsWorld);
                                const float vn       = vOp.Dot(normal);
                                if (vn < 0.f) {
                                    const Vector3 vNorm   = normal * vn;
                                    const Vector3 vTang   = vOp - vNorm;
                                    vOp                   = vTang * (1.f - friction) - vNorm * bounce;
                                    pool.velocities[slot] = ToSimSpaceDir(vOp, header, opIsWorld);
                                }
                            }
                        }
                        break;
                    }
                    case ParticleOpCode::CONSTRAINT_SPHERE_COLLISION: {
                        GpuSphereCollisionParams cfg;
                        if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                            break;
                        const Vector3 center{cfg.centerRadius.x, cfg.centerRadius.y, cfg.centerRadius.z};
                        const float   radius   = cfg.centerRadius.w;
                        const float   bounce   = cfg.response.x;
                        const float   friction = cfg.response.y;
                        const float   pRad     = cfg.response.z;
                        const bool    killHit  = (op.flags & GPU_OP_FLAG_KILL_ON_COLLIDE) != 0u;
                        const bool    inside   = (op.flags & GPU_OP_FLAG_COLLIDE_INSIDE) != 0u;
                        for (size_t k = 0; k < n; ++k) {
                            if (killed[k])
                                continue;
                            const uint32_t slot = pool.alive[base + k];
                            Vector3        pOp  = ToOpSpacePos(pool.positions[slot], header, opIsWorld);
                            const Vector3  diff = pOp - center;
                            const float    dist = diff.Length();
                            const bool     hit  = inside ? (dist > std::max(0.f, radius - pRad)) : (dist < radius + pRad);
                            if (hit) {
                                collided[k] = 1u;
                                const Vector3 outDir  = SafeNorm(diff, {0.f, 1.f, 0.f});
                                const Vector3 normal  = inside ? (outDir * -1.f) : outDir;
                                const float   targetR = inside ? std::max(0.f, radius - pRad) : (radius + pRad);
                                pOp                   = center + outDir * targetR;
                                pool.positions[slot]  = ToSimSpacePos(pOp, header, opIsWorld);
                                if (killHit) {
                                    killed[k] = 1u;
                                    continue;
                                }
                                Vector3     vOp       = ToOpSpaceDir(pool.velocities[slot], header, opIsWorld);
                                const float vn        = vOp.Dot(normal);
                                if (vn < 0.f) {
                                    const Vector3 vNorm   = normal * vn;
                                    const Vector3 vTang   = vOp - vNorm;
                                    vOp                   = vTang * (1.f - friction) - vNorm * bounce;
                                    pool.velocities[slot] = ToSimSpaceDir(vOp, header, opIsWorld);
                                }
                            }
                        }
                        break;
                    }
                    default: break;
                    }
                }

                for (size_t k = 0; k < n; ++k) {
                    const uint32_t slot = pool.alive[base + k];
                    if (emitCollide && collided[k]) {
                        PushEvent(localEvents, header, pool.positions[slot], pool.velocities[slot], pool.colors[slot], pool.sizes[slot],
                                  pool.ages[slot], pool.seeds[slot], ParticleEventTrigger::ON_COLLIDE);
                    }
                    if (killed[k]) {
                        if (emitDeath) {
                            PushEvent(localEvents, header, pool.positions[slot], pool.velocities[slot], pool.colors[slot], pool.sizes[slot],
                                      pool.ages[slot], pool.seeds[slot], ParticleEventTrigger::ON_DEATH);
                        }
                        pool.ages[slot] = pool.lifetimes[slot];
                    }
                }
            }
        };

        auto        &exec   = TaskExecutor::Get()->GetPool();
        const size_t chunks = count / 256u;
        if (chunks < 2u || exec.GetThreadCount() < 2u) {
            runRange(0u, count, eventsOut);
        } else {
            const uint32_t taskCount = static_cast<uint32_t>(std::min<size_t>(chunks, exec.GetThreadCount()));
            std::vector<std::vector<GpuParticleEvent>> taskEvents;
            if (eventsOut)
                taskEvents.resize(taskCount);
            const auto future = exec.Parallel(taskCount, [&](uint32_t idx, uint32_t total, ThreadContext &) {
                runRange(count * idx / total, count * (idx + 1u) / total, eventsOut ? &taskEvents[idx] : nullptr);
            });
            future.wait();
            if (eventsOut) {
                for (const auto &bucket : taskEvents) {
                    const size_t avail = (eventsOut->size() < header.maxEventsOut) ? (header.maxEventsOut - eventsOut->size()) : 0u;
                    const size_t take  = std::min(avail, bucket.size());
                    if (take > 0u)
                        eventsOut->insert(eventsOut->end(), bucket.begin(), bucket.begin() + static_cast<ptrdiff_t>(take));
                }
            }
        }

        // Compact expired/killed slots back to freeList.
        for (size_t i = pool.alive.size(); i-- > 0;) {
            const uint32_t slot = pool.alive[i];
            if (pool.ages[slot] >= pool.lifetimes[slot])
                pool.KillAliveIndex(i);
        }
    }

    void ParticleKernels::ExecuteCpuWarmup(const CompiledEmitterProgram &program,
                                           const EmitterFrameInput      &baseInput,
                                           EmitterRuntimeState          &state,
                                           CpuParticlePool              &pool)
    {
        const float warmup = program.control.warmupSeconds;
        if (!(warmup > 0.f))
            return;
        EmitterFrameInput stepIn = baseInput;
        EmitterStepOutput stepOut;
        const uint32_t    steps  = std::max(1u, static_cast<uint32_t>(std::ceil(warmup * 30.f)));
        const float       stepDt = warmup / static_cast<float>(steps);
        for (uint32_t i = 0u; i < steps; ++i) {
            stepIn.deltaSeconds = stepDt;
            ExecuteEmitterUpdate(program, stepIn, pool.aliveCount, state, stepOut);
            if (stepOut.shouldSimulate) {
                ExecuteParticleSpawn(program, stepOut.header, stepOut.dynamicArena, pool);
                ExecuteSolverUpdate(program, stepOut.header, stepOut.dynamicArena, pool);
            }
        }
        state.resetRequested = false;
    }

} // namespace sky::particle
