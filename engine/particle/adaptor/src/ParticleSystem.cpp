#include <particle/world/ParticleSystem.h>

#include <core/hash/Fnv1a.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/Interface.h>
#include <framework/world/TransformComponent.h>
#include <particle/ParticleOps.h>
#include <particle/ParticleTypes.h>
#include <particle/ParticleView.h>
#include <particle/assets/ParticlePreviewEffectRegistry.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <span>

namespace sky::particle {
    namespace {
        uint32_t SeedFrom(const Uuid &id)
        {
            uint32_t hash = FNVOffsetBias32;
            for (const auto word : id.u32) {
                hash = Fnv1a32Step(hash, word);
            }
            return hash ? hash : 1u;
        }

        Vector3 TransformPosition(const Matrix4 &matrix, const Vector3 &position)
        {
            const auto value = matrix * Vector4{position.x, position.y, position.z, 1.f};
            return {value.x, value.y, value.z};
        }

        bool IsFiniteMatrix(const Matrix4 &m) noexcept
        {
            for (const float v : m.v) {
                if (!std::isfinite(v))
                    return false;
            }
            return true;
        }

        ParticleGpuCapabilities QueryGpuCapabilities() noexcept
        {
            if (const auto *provider = Interface<IParticleGpuCapabilityProvider>::Get()->GetApi())
                return provider->GetCapabilities();
            return {};
        }

        std::vector<uint32_t> BuildTopologicalOrder(const std::vector<CompiledEmitterProgram> &emitters)
        {
            const uint32_t        n = static_cast<uint32_t>(emitters.size());
            std::vector<uint32_t> indegree(n, 0u);
            for (const auto &e : emitters) {
                for (const auto &s : e.subEmitters) {
                    if (s.targetEmitterIndex < n)
                        ++indegree[s.targetEmitterIndex];
                }
            }
            std::vector<uint32_t> order;
            order.reserve(n);
            std::vector<uint8_t> emitted(n, 0u);
            for (uint32_t iter = 0u; iter < n; ++iter) {
                bool progressed = false;
                for (uint32_t i = 0u; i < n; ++i) {
                    if (!emitted[i] && indegree[i] == 0u) {
                        emitted[i] = 1u;
                        order.push_back(i);
                        for (const auto &s : emitters[i].subEmitters) {
                            if (s.targetEmitterIndex < n && indegree[s.targetEmitterIndex] > 0u)
                                --indegree[s.targetEmitterIndex];
                        }
                        progressed = true;
                        break;
                    }
                }
                if (!progressed)
                    break;
            }
            for (uint32_t i = 0u; i < n; ++i) {
                if (!emitted[i])
                    order.push_back(i);
            }
            return order;
        }

        void TrimPoolExcess(CpuParticlePool &pool, uint32_t maxAlive)
        {
            while (pool.aliveCount > maxAlive && !pool.alive.empty())
                pool.KillAliveIndex(pool.alive.size() - 1u);
        }

        float ComputeEmitterMaxLifetime(const CompiledEmitterProgram &program, std::span<const Vector4> dynamicArena = {}) noexcept
        {
            float maxLife = 0.f;
            bool  found   = false;
            if (program.spawnOpOffset > program.opStream.size())
                return 1.f;
            const size_t opCount = std::min<size_t>(program.spawnOpCount, program.opStream.size() - program.spawnOpOffset);
            const auto   arena   = std::span<const Vector4>{program.paramArena};
            for (size_t i = 0u; i < opCount; ++i) {
                const auto &op = program.opStream[program.spawnOpOffset + i];
                if (op.opCode != static_cast<uint32_t>(ParticleOpCode::INIT_ATTRIBUTES))
                    continue;
                GpuInitAttributesParams cfg;
                if (!ReadGpuParamBlock(arena, op.paramOffset, cfg))
                    continue;
                float          life    = std::max(cfg.lifetimeSizeRange.x, cfg.lifetimeSizeRange.y);
                const uint32_t dynMask = (op.flags >> GPU_OP_DYN_MASK_SHIFT) & 0xfu;
                if ((dynMask & 1u) != 0u && op.dynamicSlot != INVALID_PARTICLE_SLOT && op.dynamicSlot < dynamicArena.size())
                    life = std::max(life, dynamicArena[op.dynamicSlot].x);
                if (std::isfinite(life) && life > 0.f) {
                    maxLife = std::max(maxLife, life);
                    found   = true;
                }
            }
            return found ? std::clamp(maxLife, 0.05f, 60.f) : 1.f;
        }
    } // namespace

    void ParticleSystem::OnAttachToWorld(World &inWorld)
    {
        world   = &inWorld;
        running = false;
        instances.clear();
        activeInstances.clear();
        assetSerial = AssetManager::Get()->GetProductChangeSerial();
        ParticleRuntimeTelemetryRegistry::Get()->RegisterWorld(inWorld.GetRuntimeId(), [this]() { return CollectRuntimeTelemetry(); });
    }

    void ParticleSystem::OnDetachFromWorld(World &inWorld)
    {
        ParticleRuntimeTelemetryRegistry::Get()->UnregisterWorld(inWorld.GetRuntimeId());
        if (sinkAttached) {
            if (auto *sink = Interface<IParticleRenderSink>::Get()->GetApi())
                sink->RemoveWorld(publishedWorld);
            sinkAttached = false;
        }
        instances.clear();
        activeInstances.clear();
        world = nullptr;
    }

    void ParticleSystem::StartSimulation()
    {
        running = true;
    }

    void ParticleSystem::OnWorldReset(World &)
    {
        if (sinkAttached) {
            if (auto *sink = Interface<IParticleRenderSink>::Get()->GetApi())
                sink->RemoveWorld(publishedWorld);
            sinkAttached = false;
        }
        instances.clear();
        activeInstances.clear();
    }

    void ParticleSystem::StopSimulation()
    {
        running = false;
        if (world && sinkAttached) {
            if (auto *sink = Interface<IParticleRenderSink>::Get()->GetApi())
                sink->RemoveWorld(publishedWorld);
            sinkAttached = false;
        }
        instances.clear();
        activeInstances.clear();
    }

    bool ParticleSystem::SetConfig(const ParticleWorldConfig &value)
    {
        if (!ValidateParticleWorldConfig(value, lastError))
            return false;
        config = value;
        return true;
    }

    const std::string &ParticleSystem::GetLastError() const
    {
        return lastError;
    }

    void ParticleSystem::Tick(float time)
    {
        if (!world)
            return;
        if (!running || !config.simulate) {
            if (sinkAttached) {
                if (auto *sink = Interface<IParticleRenderSink>::Get()->GetApi())
                    sink->RemoveWorld(publishedWorld);
                sinkAttached = false;
            }
            return;
        }
        std::vector<ParticleViewInfo> views;
        if (auto *provider = Interface<IParticleViewProvider>::Get()->GetApi())
            views = provider->GetViews(world->GetRuntimeId());
        if (views.size() > MAX_PARTICLE_VIEWS_PER_WORLD || std::any_of(views.begin(), views.end(), [](const auto &view) {
                return !view.valid || !std::isfinite(view.position.x) || !std::isfinite(view.position.y) || !std::isfinite(view.position.z);
            })) {
            lastError = "Particle view list is invalid or exceeds " + std::to_string(MAX_PARTICLE_VIEWS_PER_WORLD) + " views";
            if (sinkAttached) {
                if (auto *sink = Interface<IParticleRenderSink>::Get()->GetApi())
                    sink->RemoveWorld(publishedWorld);
                sinkAttached = false;
            }
            return;
        }
        for (size_t i = 0; i < views.size(); ++i) {
            for (size_t j = 0; j < i; ++j) {
                if (views[i].id == views[j].id) {
                    lastError = "Duplicate Particle view identity";
                    if (sinkAttached) {
                        if (auto *sink = Interface<IParticleRenderSink>::Get()->GetApi())
                            sink->RemoveWorld(publishedWorld);
                        sinkAttached = false;
                    }
                    return;
                }
            }
        }
        Reconcile(*world, views);
        Simulate(views, time);
        Publish(*world);
    }

    void ParticleSystem::ResolveUserParams(Instance &instance) const
    {
        instance.resolvedUserParams.resize(instance.userParamDefs.size());
        for (size_t i = 0; i < instance.userParamDefs.size(); ++i) {
            const auto &def = instance.userParamDefs[i];
            auto       &out = instance.resolvedUserParams[i];
            out.name        = def.name;
            out.type        = def.type;
            out.floatValue  = def.floatDefault;
            out.vec3Value   = def.vec3Default;
            out.colorValue  = def.colorDefault;
            out.boolValue   = def.boolDefault;
            for (const auto &ov : instance.config.userParamOverrides) {
                if (ov.name == def.name && ov.type == def.type) {
                    out = ov;
                    break;
                }
            }
        }
    }

    void ParticleSystem::Simulate(std::span<const ParticleViewInfo> views, float time)
    {
        uint32_t remainingCpu = config.maxParticles;
        uint32_t remainingGpu = config.maxGpuParticles;

        for (const auto &id : activeInstances) {
            auto &instance     = instances.at(id);
            instance.culled    = false;
            instance.rateScale = 1.f;
            if (!views.empty()) {
                const auto position = TransformPosition(instance.transform, {});
                float      distance = std::numeric_limits<float>::max();
                for (const auto &view : views) {
                    if (!instance.view || instance.view == view.id)
                        distance = std::min(distance, (position - view.position).Length());
                }
                const float cullDistance = std::min(instance.lod.cullDistance, config.cullDistance);
                const float lodStart     = std::min(instance.lod.startDistance, config.lodStart);
                const float lodEnd       = std::max(lodStart, std::min(instance.lod.endDistance, config.lodEnd));
                const float lodMinRate   = std::min(instance.lod.minRateScale, config.lodMinRate);
                instance.culled          = distance >= cullDistance;
                if (!instance.culled && distance > lodStart) {
                    const auto range   = std::max(1.f, lodEnd - lodStart);
                    const auto t       = std::min(1.f, (distance - lodStart) / range);
                    instance.rateScale = lodMinRate + (1.f - lodMinRate) * (1.f - t);
                }
            }

            ResolveUserParams(instance);

            const Matrix4 invTransform = instance.transform.Inverse();
            const Matrix4 worldToEm    = IsFiniteMatrix(invTransform) ? invTransform : Matrix4::Identity();
            uint32_t      allowedCpu   = instance.config.budget ? std::min(remainingCpu, instance.config.budget) : remainingCpu;
            uint32_t      allowedGpu   = instance.config.budget ? std::min(remainingGpu, instance.config.budget) : remainingGpu;

            for (auto &em : instance.emitters) {
                em.emittedEvents.clear();
                em.incomingSubEmitters.clear();
            }

            for (const uint32_t emIdx : instance.emitterOrder) {
                if (emIdx >= instance.emitters.size())
                    continue;
                auto &emitter = instance.emitters[emIdx];
                if (!emitter.program)
                    continue;
                if (!emitter.program->enabled) {
                    emitter.lastStep            = {};
                    emitter.lastCpuSimMs        = 0.f;
                    emitter.lastEffectiveBudget = 0u;
                    emitter.lastBudgetStarved   = false;
                    if (emitter.actualSimTarget == ParticleSimTarget::CPU && emitter.pool.aliveCount > 0u)
                        emitter.pool.Reset();
                    continue;
                }

                const uint32_t    emBudget = (emitter.actualSimTarget == ParticleSimTarget::CPU) ? allowedCpu : allowedGpu;
                const uint32_t    cpuHeadroom =
                    (emitter.actualSimTarget == ParticleSimTarget::CPU)
                        ? (allowedCpu > emitter.pool.aliveCount ? (allowedCpu - emitter.pool.aliveCount) : 0u)
                        : allowedGpu;
                EmitterFrameInput frameIn;
                frameIn.deltaSeconds       = (!instance.culled && instance.config.autoplay) ? time : 0.f;
                frameIn.emitterToWorld     = instance.transform;
                frameIn.worldToEmitter     = worldToEm;
                frameIn.componentRateScale = instance.config.rateScale;
                frameIn.lodRateScale       = instance.rateScale;
                frameIn.allowSpawn         = !instance.culled && instance.config.autoplay;
                frameIn.culled             = instance.culled;
                frameIn.maxSpawnBudget     = cpuHeadroom;
                frameIn.resolvedUserParams = instance.resolvedUserParams;

                emitter.lastEffectiveBudget = emBudget;
                emitter.lastBudgetStarved   = (emBudget == 0u && frameIn.allowSpawn);

                if (emitter.actualSimTarget == ParticleSimTarget::CPU) {
                    const auto t0          = std::chrono::steady_clock::now();
                    const bool hasIncoming = !emitter.incomingSubEmitters.empty();
                    if (hasIncoming && frameIn.deltaSeconds > 0.f && emitter.state.lifecycleState == ParticleEmitterLifecycleState::COMPLETE)
                        emitter.state.lifecycleState = ParticleEmitterLifecycleState::COMPLETING;

                    ParticleKernels::ExecuteEmitterUpdate(*emitter.program, frameIn, emitter.pool.aliveCount, emitter.state, emitter.lastStep);
                    if (emitter.lastStep.shouldSimulate || hasIncoming) {
                        std::vector<GpuParticleEvent> *evOut = emitter.program->eventTriggerMask != 0u ? &emitter.emittedEvents : nullptr;
                        if (emitter.lastStep.shouldSimulate) {
                            ParticleKernels::ExecuteParticleSpawn(*emitter.program, emitter.lastStep.header, emitter.lastStep.dynamicArena,
                                                                  emitter.pool, evOut);
                        }
                        for (const auto &link : emitter.incomingSubEmitters) {
                            const uint32_t subHeadroom = allowedCpu > emitter.pool.aliveCount ? (allowedCpu - emitter.pool.aliveCount) : 0u;
                            if (subHeadroom == 0u)
                                break;
                            if (!link.cpuEvents.empty()) {
                                ParticleKernels::ExecuteParticleSpawnFromEvents(*emitter.program, emitter.lastStep.header,
                                                                                emitter.lastStep.dynamicArena, link.rule, link.cpuEvents,
                                                                                emitter.pool, evOut, subHeadroom);
                            }
                        }
                        if (emitter.lastStep.shouldSimulate) {
                            ParticleKernels::ExecuteSolverUpdate(*emitter.program, emitter.lastStep.header, emitter.lastStep.dynamicArena,
                                                                 emitter.pool, evOut);
                        }
                    }
                    TrimPoolExcess(emitter.pool, allowedCpu);
                    const auto t1        = std::chrono::steady_clock::now();
                    emitter.lastCpuSimMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
                    const uint32_t alive = emitter.pool.aliveCount;
                    allowedCpu -= std::min(allowedCpu, alive);
                    remainingCpu -= std::min(remainingCpu, alive);

                    // Fan out filtered CPU parent events to downstream sub-emitters (CPU or GPU).
                    if (!emitter.emittedEvents.empty()) {
                        for (uint32_t rIdx = 0u; rIdx < emitter.program->subEmitters.size(); ++rIdx) {
                            const auto &rule = emitter.program->subEmitters[rIdx];
                            if (rule.targetEmitterIndex >= instance.emitters.size())
                                continue;
                            const uint32_t wantTrigger = static_cast<uint32_t>(rule.trigger);
                            std::vector<GpuParticleEvent> filtered;
                            for (const auto &evt : emitter.emittedEvents) {
                                if (evt.trigger == wantTrigger)
                                    filtered.push_back(evt);
                            }
                            if (filtered.empty())
                                continue;
                            GpuSubEmitterLink link;
                            link.rule.eventCount    = static_cast<uint32_t>(filtered.size());
                            link.rule.spawnPerEvent = rule.spawnCount;
                            link.rule.triggerFilter = wantTrigger;
                            link.rule.inheritColor  = rule.inheritColor ? 1u : 0u;
                            link.rule.probability   = rule.probability;
                            link.rule.inheritVel    = rule.inheritVelocity;
                            link.rule.inheritSize   = rule.inheritSizeScale;
                            link.rule.ruleSeed      = PcgCombine(emitter.lastStep.header.frameSeed, emIdx, rIdx);
                            link.cpuEvents          = std::move(filtered);
                            instance.emitters[rule.targetEmitterIndex].incomingSubEmitters.push_back(std::move(link));
                        }
                    }
                } else {
                    emitter.lastCpuSimMs   = 0.f;
                    const bool hasIncoming = !emitter.incomingSubEmitters.empty();
                    if (hasIncoming && frameIn.deltaSeconds > 0.f && emitter.state.lifecycleState == ParticleEmitterLifecycleState::COMPLETE)
                        emitter.state.lifecycleState = ParticleEmitterLifecycleState::COMPLETING;

                    const uint32_t gpuAliveProxy = (emitter.gpuDrainRemaining > 0.f) ? 1u : 0u;
                    ParticleKernels::ExecuteEmitterUpdate(*emitter.program, frameIn, gpuAliveProxy, emitter.state, emitter.lastStep);

                    const float maxLifeThisFrame =
                        std::max(emitter.gpuMaxParticleLifetime, ComputeEmitterMaxLifetime(*emitter.program, emitter.lastStep.dynamicArena));
                    if (emitter.lastStep.header.spawnCount > 0u || hasIncoming || emitter.lastStep.warmupSubsteps > 0u) {
                        emitter.gpuDrainRemaining = std::max(emitter.gpuDrainRemaining, maxLifeThisFrame);
                    } else if (frameIn.deltaSeconds > 0.f && emitter.gpuDrainRemaining > 0.f) {
                        emitter.gpuDrainRemaining = std::max(0.f, emitter.gpuDrainRemaining - frameIn.deltaSeconds);
                    }
                    if (emitter.state.lifecycleState == ParticleEmitterLifecycleState::COMPLETING && emitter.gpuDrainRemaining <= 0.f)
                        emitter.state.lifecycleState = ParticleEmitterLifecycleState::COMPLETE;
                    if (emitter.state.lifecycleState == ParticleEmitterLifecycleState::COMPLETE &&
                        emitter.program->control.completionMode == ParticleCompletionMode::KILL_IMMEDIATELY) {
                        emitter.gpuDrainRemaining       = 0.f;
                        emitter.lastStep.resetRequested = true;
                    }

                    if (!instance.culled && instance.config.visible && emitter.state.lifecycleState != ParticleEmitterLifecycleState::COMPLETE) {
                        const uint32_t reserved = std::min(allowedGpu, emitter.program->capacity);
                        allowedGpu -= reserved;
                        remainingGpu -= reserved;
                    }

                    // Link GPU parent event buffer into downstream GPU sub-emitters only when parent actually simulates this frame.
                    const bool parentWillSim = !instance.culled && instance.config.visible && (emitter.lastStep.shouldSimulate || hasIncoming);
                    if (parentWillSim) {
                        for (uint32_t rIdx = 0u; rIdx < emitter.program->subEmitters.size(); ++rIdx) {
                            const auto &rule = emitter.program->subEmitters[rIdx];
                            if (rule.targetEmitterIndex >= instance.emitters.size())
                                continue;
                            GpuSubEmitterLink link;
                            link.sourceInstanceId   = emitter.runtimeInstanceId;
                            link.rule.eventCount    = MAX_PARTICLE_EVENTS_PER_FRAME;
                            link.rule.spawnPerEvent = rule.spawnCount;
                            link.rule.triggerFilter = static_cast<uint32_t>(rule.trigger);
                            link.rule.inheritColor  = rule.inheritColor ? 1u : 0u;
                            link.rule.probability   = rule.probability;
                            link.rule.inheritVel    = rule.inheritVelocity;
                            link.rule.inheritSize   = rule.inheritSizeScale;
                            link.rule.ruleSeed      = PcgCombine(emitter.lastStep.header.frameSeed, emIdx, rIdx);
                            instance.emitters[rule.targetEmitterIndex].incomingSubEmitters.push_back(std::move(link));
                        }
                    }
                }
            }
        }
    }

    uint32_t ParticleSystem::GetActiveParticleCount() const
    {
        uint32_t count = 0u;
        for (const auto &[key, instance] : instances) {
            for (const auto &emitter : instance.emitters) {
                if (emitter.actualSimTarget == ParticleSimTarget::CPU)
                    count += emitter.pool.aliveCount;
            }
        }
        return count;
    }

    std::vector<ParticleRuntimeInstanceTelemetry> ParticleSystem::CollectRuntimeTelemetry() const
    {
        std::vector<ParticleRuntimeInstanceTelemetry> out;
        out.reserve(activeInstances.size());
        for (const auto &id : activeInstances) {
            const auto &inst = instances.at(id);
            ParticleRuntimeInstanceTelemetry instTel;
            instTel.actorUuid  = inst.actorUuid;
            instTel.actorName  = inst.actorName;
            instTel.effectUuid = inst.config.effect;
            instTel.viewUuid   = inst.view;
            instTel.visible    = inst.config.visible;
            instTel.culled     = inst.culled;
            instTel.emitters.reserve(inst.emitters.size());
            for (const auto &em : inst.emitters) {
                if (!em.program)
                    continue;
                ParticleRuntimeEmitterTelemetry emTel;
                emTel.name               = em.program->name;
                emTel.lifecycleState     = em.program->enabled ? em.state.lifecycleState : ParticleEmitterLifecycleState::INACTIVE;
                emTel.requestedSimTarget = em.program->simTarget;
                emTel.actualSimTarget    = em.actualSimTarget;
                emTel.aliveCount           = em.actualSimTarget == ParticleSimTarget::CPU ? em.pool.aliveCount : 0u;
                emTel.capacity             = em.program->capacity;
                emTel.effectiveSpawnBudget = em.lastEffectiveBudget;
                emTel.budgetStarved        = em.lastBudgetStarved;
                emTel.emitterAge           = em.state.emitterAge;
                emTel.loopIndex          = em.state.loopIndex;
                emTel.enabled            = em.program->enabled;
                emTel.culled             = inst.culled;
                emTel.lodRateScale       = inst.rateScale;
                emTel.cpuSimMs           = em.lastCpuSimMs;
                emTel.fallbackReason     = em.fallbackReason;
                instTel.emitters.push_back(std::move(emTel));
            }
            out.push_back(std::move(instTel));
        }
        return out;
    }

    void ParticleSystem::RequestInstance(Instance &instance)
    {
        instance.error.clear();
        if (ParticlePreviewEffectRegistry::Get()->Find(world->GetRuntimeId(), instance.config.effect)) {
            instance.asset.reset();
            instance.pending = false;
            return;
        }
        instance.asset   = AssetManager::Get()->LoadAsset<ParticleEffectAsset>(instance.config.effect, AssetLoadPolicy::ProductsOnly);
        instance.pending = instance.asset != nullptr;
        if (!instance.asset) {
            instance.emitters.clear();
            instance.systemHash = 0u;
            instance.error      = "Particle effect product is unavailable";
        }
    }

    void ParticleSystem::PollInstance(Instance &instance)
    {
        if (auto *preview = ParticlePreviewEffectRegistry::Get(); preview) {
            const auto data = preview->Find(world->GetRuntimeId(), instance.config.effect);
            if (data) {
                if (instance.previewRevision == preview->GetRevision())
                    return;
                instance.previewRevision = preview->GetRevision();
                if (!data->valid || data->system.emitters.empty()) {
                    instance.emitters.clear();
                    instance.systemHash = 0u;
                    instance.error      = "Particle effect preview data is invalid";
                    return;
                }
                if (ApplySystem(instance, data->system))
                    instance.error.clear();
                return;
            }
        }
        if (!instance.pending)
            return;
        if (instance.asset->GetStatus() == AssetBase::Status::FAILED) {
            instance.pending = false;
            instance.error   = "Particle effect product failed to load";
            return;
        }
        if (!instance.asset->IsLoaded())
            return;
        instance.pending = false;
        if (!instance.asset->Data().IsLoadValid()) {
            instance.error = "Particle effect product is invalid";
            return;
        }
        if (instance.productInstance == instance.asset->GetInstanceId())
            return;
        if (ApplySystem(instance, instance.asset->Data().system))
            instance.error.clear();
        instance.productInstance = instance.asset->GetInstanceId();
    }

    bool ParticleSystem::ApplySystem(Instance &instance, const CompiledParticleSystem &compiled)
    {
        const auto caps = QueryGpuCapabilities();
        const auto resolveTargets = [&]() {
            std::vector<ParticleSimTarget> targets(compiled.emitters.size(), ParticleSimTarget::CPU);
            std::vector<std::string>       reasons(compiled.emitters.size());
            for (size_t i = 0; i < compiled.emitters.size(); ++i) {
                const auto &prog = compiled.emitters[i];
                if (prog.simTarget == ParticleSimTarget::GPU) {
                    if (caps.SupportsGpuParticles()) {
                        targets[i] = ParticleSimTarget::GPU;
                    } else {
                        targets[i] = ParticleSimTarget::CPU;
                        reasons[i] = "GPU particle backend capabilities unavailable";
                    }
                }
            }
            // GPU parent cannot feed a CPU child without readback: transparently fall back parent to CPU.
            bool changedTarget = true;
            while (changedTarget) {
                changedTarget = false;
                for (size_t i = 0; i < compiled.emitters.size(); ++i) {
                    if (targets[i] != ParticleSimTarget::GPU)
                        continue;
                    for (const auto &rule : compiled.emitters[i].subEmitters) {
                        if (rule.targetEmitterIndex < targets.size() && targets[rule.targetEmitterIndex] == ParticleSimTarget::CPU) {
                            targets[i]    = ParticleSimTarget::CPU;
                            reasons[i]    = "Sub-emitter targets CPU emitter";
                            changedTarget = true;
                            break;
                        }
                    }
                }
            }
            return std::pair{std::move(targets), std::move(reasons)};
        };
        const auto [resolvedTargets, resolvedReasons] = resolveTargets();

        bool unchanged = instance.systemHash == compiled.hash && instance.emitters.size() == compiled.emitters.size();
        for (size_t i = 0; unchanged && i < compiled.emitters.size(); ++i) {
            const auto &slot = instance.emitters[i];
            if (!slot.program || slot.program->hash != compiled.emitters[i].hash || slot.actualSimTarget != resolvedTargets[i])
                unchanged = false;
        }
        if (unchanged)
            return true;

        for (const auto &prog : compiled.emitters) {
            if (instance.config.cameraRelative && prog.simSpace != ParticleSimSpace::WORLD) {
                instance.error = "Camera-relative particles require WORLD simulation space";
                return false;
            }
        }

        std::vector<EmitterSlot> slots;
        slots.reserve(compiled.emitters.size());
        uint32_t index = 0u;

        instance.lod           = compiled.settings.lod;
        instance.userParamDefs = compiled.userParameters;
        ResolveUserParams(instance);

        const Matrix4 invTransform = instance.transform.Inverse();
        const Matrix4 worldToEm    = IsFiniteMatrix(invTransform) ? invTransform : Matrix4::Identity();

        for (size_t i = 0; i < compiled.emitters.size(); ++i) {
            const auto &prog = compiled.emitters[i];

            EmitterSlot slot;
            slot.program                = std::make_shared<CompiledEmitterProgram>(prog);
            slot.runtimeInstanceId      = Uuid::Create();
            slot.actualSimTarget        = resolvedTargets[i];
            slot.fallbackReason         = resolvedReasons[i];
            slot.gpuMaxParticleLifetime = ComputeEmitterMaxLifetime(*slot.program);
            slot.gpuDrainRemaining      = (slot.program->control.warmupSeconds > 0.f && slot.program->enabled) ? slot.gpuMaxParticleLifetime : 0.f;

            const uint32_t seed = (SeedFrom(instance.attachment) ^ (instance.view ? SeedFrom(instance.view) : 0u)) + index++;
            ParticleKernels::ExecuteEmitterInit(*slot.program, seed, slot.state);

            if (slot.actualSimTarget == ParticleSimTarget::CPU) {
                slot.pool.Init(slot.program->capacity);
                if (slot.program->enabled && slot.program->control.warmupSeconds > 0.f) {
                    EmitterFrameInput warmIn;
                    warmIn.emitterToWorld     = instance.transform;
                    warmIn.worldToEmitter     = worldToEm;
                    warmIn.componentRateScale = instance.config.rateScale;
                    warmIn.allowSpawn         = instance.config.autoplay;
                    warmIn.resolvedUserParams = instance.resolvedUserParams;
                    ParticleKernels::ExecuteCpuWarmup(*slot.program, warmIn, slot.state, slot.pool);
                }
                slot.state.resetRequested = false;
            }
            slots.push_back(std::move(slot));
        }

        instance.emitters     = std::move(slots);
        instance.emitterOrder = BuildTopologicalOrder(compiled.emitters);
        instance.systemHash   = compiled.hash;
        return true;
    }

    void ParticleSystem::Reconcile(World &inWorld, std::span<const ParticleViewInfo> views)
    {
        const auto nextSerial      = AssetManager::Get()->GetProductChangeSerial();
        const bool reload          = nextSerial != assetSerial;
        assetSerial                = nextSerial;
        const bool gpuCapsNow      = QueryGpuCapabilities().SupportsGpuParticles();
        const bool gpuCapsChanged  = (gpuCapsNow != lastGpuCapsSupported);
        lastGpuCapsSupported       = gpuCapsNow;
        lastError.clear();
        activeInstances.clear();
        for (auto &[key, instance] : instances)
            instance.seen = false;

        for (const auto &actor : inWorld.GetActors()) {
            const auto *component = actor->GetComponent<ParticleComponent>();
            if (!component || !component->GetData().effect)
                continue;
            const auto &data         = component->GetData();
            const auto  finiteVector = [](const Vector3 &v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
            if (!std::isfinite(data.rateScale) || data.rateScale < 0.f || !finiteVector(data.cameraOffset)) {
                lastError = "Particle component rate or camera offset is invalid";
                continue;
            }

            const auto reconcile = [&](const ParticleViewInfo *view) {
                const InstanceKey key{actor->GetUuid(), view ? view->id : Uuid{}};
                auto             &instance = instances[key];
                const bool        changed  = instance.attachment != component->GetAttachment() || instance.config.effect != data.effect ||
                                      instance.config.cameraRelative != data.cameraRelative;
                if (changed) {
                    instance            = {};
                    instance.actorUuid  = actor->GetUuid();
                    instance.actorName  = actor->GetName();
                    instance.attachment = component->GetAttachment();
                    instance.view       = key.view;
                }
                instance.seen         = true;
                instance.actorName    = actor->GetName();
                instance.config       = data;
                const auto *transform = actor->GetComponent<TransformComponent>();
                instance.transform    = transform ? transform->GetWorldMatrix() : Matrix4::Identity();
                if (view) {
                    instance.transform       = Matrix4::Identity();
                    instance.transform.v[12] = view->position.x + data.cameraOffset.x;
                    instance.transform.v[13] = view->position.y + data.cameraOffset.y;
                    instance.transform.v[14] = view->position.z + data.cameraOffset.z;
                }
                const bool preview = ParticlePreviewEffectRegistry::Get()->Find(inWorld.GetRuntimeId(), data.effect) != nullptr;
                if (changed || reload || instance.previewActive != preview) {
                    instance.previewActive = preview;
                    RequestInstance(instance);
                } else if (gpuCapsChanged) {
                    instance.previewRevision = 0u;
                    instance.productInstance = {};
                    if (instance.asset && instance.asset->IsLoaded())
                        instance.pending = true;
                }
                PollInstance(instance);
                if (!instance.error.empty())
                    lastError = instance.error;
                activeInstances.push_back(key);
            };

            if (data.cameraRelative) {
                for (const auto &view : views) {
                    if (view.id)
                        reconcile(&view);
                }
                if (views.empty() || std::any_of(views.begin(), views.end(), [](const auto &view) { return !view.id; }))
                    lastError = "Camera-relative particles are waiting for identified views";
            } else {
                reconcile(nullptr);
            }
        }
        std::erase_if(instances, [](const auto &entry) { return !entry.second.seen; });
    }

    std::shared_ptr<ParticleRenderFrame> ParticleSystem::BuildFrame(const World &inWorld, uint64_t frameRevision) const
    {
        const auto frame = std::make_shared<ParticleRenderFrame>();
        frame->world    = inWorld.GetRuntimeId();
        frame->revision = frameRevision;

        for (const auto &id : activeInstances) {
            const auto &instance = instances.at(id);
            if (!instance.config.visible || instance.culled)
                continue;
            for (const uint32_t emIdx : instance.emitterOrder) {
                if (emIdx >= instance.emitters.size())
                    continue;
                const auto &emitter = instance.emitters[emIdx];
                if (!emitter.program || !emitter.program->enabled ||
                    (emitter.program->renderers.empty() && emitter.program->subEmitters.empty()))
                    continue;
                if (emitter.actualSimTarget == ParticleSimTarget::CPU) {
                    if (emitter.program->renderers.empty())
                        continue;
                    CpuParticleSimFrame cpuFrame;
                    cpuFrame.instanceId     = emitter.runtimeInstanceId;
                    cpuFrame.programHash    = emitter.program->hash;
                    cpuFrame.view           = instance.view;
                    cpuFrame.emitterToWorld = instance.transform;
                    cpuFrame.simSpace       = emitter.program->simSpace;
                    cpuFrame.subUvColumns   = emitter.program->subUvColumns;
                    cpuFrame.subUvRows      = emitter.program->subUvRows;
                    cpuFrame.elapsedTime    = emitter.lastStep.header.timing.y;
                    cpuFrame.renderers      = emitter.program->renderers;
                    cpuFrame.states.reserve(emitter.pool.alive.size());
                    for (const uint32_t slot : emitter.pool.alive)
                        cpuFrame.states.push_back(emitter.pool.ReadSlot(slot));
                    frame->cpuFrames.push_back(std::move(cpuFrame));
                } else {
                    GpuParticleSimFrame gpuFrame;
                    gpuFrame.instanceId          = emitter.runtimeInstanceId;
                    gpuFrame.view                = instance.view;
                    gpuFrame.worldRevision       = frameRevision;
                    gpuFrame.programHash         = emitter.program->hash;
                    gpuFrame.program             = emitter.program;
                    gpuFrame.frameHeader         = emitter.lastStep.header;
                    gpuFrame.dynamicArena        = emitter.lastStep.dynamicArena;
                    gpuFrame.resetRequested      = emitter.lastStep.resetRequested;
                    gpuFrame.simulateThisFrame   = emitter.lastStep.shouldSimulate || !emitter.incomingSubEmitters.empty();
                    gpuFrame.warmupSubsteps      = emitter.lastStep.warmupSubsteps;
                    gpuFrame.warmupSubDt         = emitter.lastStep.warmupSubDt;
                    gpuFrame.renderers           = emitter.program->renderers;
                    gpuFrame.incomingSubEmitters = emitter.incomingSubEmitters;
                    frame->gpuFrames.push_back(std::move(gpuFrame));
                }
            }
        }
        return frame;
    }

    void ParticleSystem::Publish(World &inWorld)
    {
        auto *sink = Interface<IParticleRenderSink>::Get()->GetApi();
        if (!sink)
            return;
        const uint64_t nextRev = ++revision;
        const auto     frame   = BuildFrame(inWorld, nextRev);
        sinkAttached           = true;
        publishedWorld         = frame->world;
        sink->Submit(frame);
    }

} // namespace sky::particle
