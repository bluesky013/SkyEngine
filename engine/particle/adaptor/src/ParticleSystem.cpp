#include <particle/world/ParticleSystem.h>

#include <framework/asset/AssetManager.h>
#include <framework/interface/Interface.h>
#include <framework/world/TransformComponent.h>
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
            uint32_t hash = 2166136261u;
            for (const auto word : id.u32) {
                hash ^= word;
                hash *= 16777619u;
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

        bool RequiresCpuTrajectory(const CompiledEmitterProgram &prog) noexcept
        {
            return std::any_of(prog.renderers.begin(), prog.renderers.end(),
                               [](const CompiledRenderer &r) { return r.type == ParticleRendererType::RIBBON; });
        }

        void TrimPoolExcess(CpuParticlePool &pool, uint32_t maxAlive)
        {
            while (pool.aliveCount > maxAlive && !pool.alive.empty())
                pool.KillAliveIndex(pool.alive.size() - 1u);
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
        if (!ResolveInputs()) {
            if (sinkAttached) {
                if (auto *sink = Interface<IParticleRenderSink>::Get()->GetApi())
                    sink->RemoveWorld(publishedWorld);
                sinkAttached = false;
            }
            return;
        }
        Simulate(views, time);
        SubmitEvents();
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

    void ParticleSystem::UpdateEnableSoloFlags(Instance &instance) const
    {
        const bool hasComponentSolo = !instance.config.soloEmitter.GetStr().empty();
        bool       hasAssetSolo     = false;
        if (!hasComponentSolo) {
            for (const auto &slot : instance.emitters) {
                if (slot.program && slot.program->solo) {
                    hasAssetSolo = true;
                    break;
                }
            }
        }
        for (auto &slot : instance.emitters) {
            if (!slot.program) {
                slot.activeByEnableSolo = false;
                continue;
            }
            if (hasComponentSolo)
                slot.activeByEnableSolo = (slot.program->name == instance.config.soloEmitter);
            else if (hasAssetSolo)
                slot.activeByEnableSolo = slot.program->solo;
            else
                slot.activeByEnableSolo = slot.program->enabled;
        }
    }

    void ParticleSystem::Simulate(std::span<const ParticleViewInfo> views, float time)
    {
        eventScratch.clear();
        auto    *eventSink = Interface<IParticleEventSink>::Get()->GetApi();
        uint32_t remaining = config.maxParticles;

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
                instance.culled = distance >= config.cullDistance;
                if (!instance.culled && distance > config.lodStart) {
                    const auto range   = std::max(1.f, config.lodEnd - config.lodStart);
                    const auto t       = std::min(1.f, (distance - config.lodStart) / range);
                    instance.rateScale = config.lodMinRate + (1.f - config.lodMinRate) * (1.f - t);
                }
            }

            ResolveUserParams(instance);
            UpdateEnableSoloFlags(instance);

            const Matrix4 invTransform = instance.transform.Inverse();
            const Matrix4 worldToEm    = IsFiniteMatrix(invTransform) ? invTransform : Matrix4::Identity();
            uint32_t      allowed      = instance.config.budget ? std::min(remaining, instance.config.budget) : remaining;

            for (auto &emitter : instance.emitters) {
                if (!emitter.program)
                    continue;
                if (!emitter.activeByEnableSolo) {
                    emitter.lastStep     = {};
                    emitter.lastCpuSimMs = 0.f;
                    if (emitter.actualSimTarget == ParticleSimTarget::CPU && emitter.pool.aliveCount > 0u)
                        emitter.pool.Reset();
                    continue;
                }

                EmitterFrameInput frameIn;
                frameIn.deltaSeconds         = (!instance.culled && instance.config.autoplay) ? time : 0.f;
                frameIn.emitterToWorld       = instance.transform;
                frameIn.worldToEmitter       = worldToEm;
                frameIn.spawnHalfExtent      = instance.config.cameraRelative ? instance.config.spawnHalfExtent : Vector3{};
                frameIn.componentRateScale   = instance.config.rateScale;
                frameIn.lodRateScale         = instance.rateScale;
                frameIn.externalRateScale    = instance.input.rateScale;
                frameIn.externalExposure     = instance.input.exposure;
                frameIn.externalAdvection    = emitter.advectionVelocity;
                frameIn.externalInputsActive = instance.config.externalInputs;
                frameIn.externalPaused       = instance.input.paused;
                frameIn.allowSpawn           = !instance.culled && instance.config.autoplay;
                frameIn.culled               = instance.culled;
                frameIn.maxSpawnBudget       = allowed;
                frameIn.resolvedUserParams   = instance.resolvedUserParams;

                if (emitter.actualSimTarget == ParticleSimTarget::CPU) {
                    const auto t0 = std::chrono::steady_clock::now();
                    ParticleKernels::ExecuteEmitterUpdate(*emitter.program, frameIn, emitter.pool.aliveCount, emitter.state, emitter.lastStep);
                    if (emitter.lastStep.shouldSimulate) {
                        auto *evPtr = eventSink ? &eventScratch : nullptr;
                        ParticleKernels::ExecuteParticleSpawn(*emitter.program, emitter.lastStep.header, emitter.lastStep.dynamicArena, emitter.pool,
                                                              evPtr);
                        ParticleKernels::ExecuteSolverUpdate(*emitter.program, emitter.lastStep.header, emitter.lastStep.dynamicArena, emitter.pool,
                                                             evPtr);
                    }
                    TrimPoolExcess(emitter.pool, allowed);
                    const auto t1        = std::chrono::steady_clock::now();
                    emitter.lastCpuSimMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
                    const uint32_t alive = emitter.pool.aliveCount;
                    allowed -= std::min(allowed, alive);
                    remaining -= std::min(remaining, alive);
                } else {
                    emitter.lastCpuSimMs = 0.f;
                    ParticleKernels::ExecuteEmitterUpdate(*emitter.program, frameIn, 0u, emitter.state, emitter.lastStep);
                    if (instance.config.externalInputs) {
                        emitter.lastStep.warmupSubsteps = 0u;
                        emitter.lastStep.warmupSubDt    = 0.f;
                    }
                    const uint32_t reserved = std::min(allowed, emitter.program->capacity);
                    allowed -= reserved;
                    remaining -= reserved;
                }
            }
        }
    }

    void ParticleSystem::SubmitEvents()
    {
        auto *sink = Interface<IParticleEventSink>::Get()->GetApi();
        if (!sink || eventScratch.empty())
            return;
        sink->Submit(eventScratch);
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
                emTel.lifecycleState     = em.activeByEnableSolo ? em.state.lifecycleState : ParticleEmitterLifecycleState::INACTIVE;
                emTel.requestedSimTarget = em.program->simTarget;
                emTel.actualSimTarget    = em.actualSimTarget;
                emTel.aliveCount         = em.actualSimTarget == ParticleSimTarget::CPU ? em.pool.aliveCount : 0u;
                emTel.capacity           = em.program->capacity;
                emTel.emitterAge         = em.state.emitterAge;
                emTel.loopIndex          = em.state.loopIndex;
                emTel.enabled            = em.activeByEnableSolo;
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
        const auto caps      = QueryGpuCapabilities();
        const bool unchanged = instance.systemHash == compiled.hash && instance.emitters.size() == compiled.emitters.size() &&
                               std::equal(instance.emitters.begin(), instance.emitters.end(), compiled.emitters.begin(),
                                          [&](const EmitterSlot &slot, const CompiledEmitterProgram &prog) {
                                              if (!slot.program || slot.program->hash != prog.hash)
                                                  return false;
                                              const auto expectedTarget =
                                                  (prog.simTarget == ParticleSimTarget::GPU && caps.SupportsGpuParticles() &&
                                                   !RequiresCpuTrajectory(prog))
                                                      ? ParticleSimTarget::GPU
                                                      : ParticleSimTarget::CPU;
                                              return slot.actualSimTarget == expectedTarget;
                                          });
        if (unchanged)
            return true;

        std::vector<EmitterSlot> slots;
        slots.reserve(compiled.emitters.size());
        uint32_t index = 0u;

        instance.userParamDefs = compiled.userParameters;
        ResolveUserParams(instance);

        const Matrix4 invTransform = instance.transform.Inverse();
        const Matrix4 worldToEm    = IsFiniteMatrix(invTransform) ? invTransform : Matrix4::Identity();

        for (const auto &prog : compiled.emitters) {
            if (instance.config.cameraRelative && prog.simSpace != ParticleSimSpace::WORLD) {
                instance.error = "Camera-relative particles require WORLD simulation space";
                return false;
            }

            EmitterSlot slot;
            slot.program           = std::make_shared<CompiledEmitterProgram>(prog);
            slot.runtimeInstanceId = Uuid::Create();

            if (prog.simTarget == ParticleSimTarget::GPU) {
                if (RequiresCpuTrajectory(prog)) {
                    slot.actualSimTarget = ParticleSimTarget::CPU;
                    slot.fallbackReason  = "Ribbon renderer requires CPU trajectory history";
                } else if (caps.SupportsGpuParticles()) {
                    slot.actualSimTarget = ParticleSimTarget::GPU;
                } else {
                    slot.actualSimTarget = ParticleSimTarget::CPU;
                    slot.fallbackReason  = "GPU particle backend capabilities unavailable";
                }
            } else {
                slot.actualSimTarget = ParticleSimTarget::CPU;
            }

            const uint32_t seed = (SeedFrom(instance.attachment) ^ (instance.view ? SeedFrom(instance.view) : 0u)) + index++;
            ParticleKernels::ExecuteEmitterInit(*slot.program, seed, slot.state);

            if (slot.actualSimTarget == ParticleSimTarget::CPU) {
                slot.pool.Init(slot.program->capacity);
                if (slot.program->control.warmupSeconds > 0.f && !instance.config.externalInputs) {
                    EmitterFrameInput warmIn;
                    warmIn.emitterToWorld     = instance.transform;
                    warmIn.worldToEmitter     = worldToEm;
                    warmIn.spawnHalfExtent    = instance.config.cameraRelative ? instance.config.spawnHalfExtent : Vector3{};
                    warmIn.componentRateScale = instance.config.rateScale;
                    warmIn.allowSpawn         = instance.config.autoplay;
                    warmIn.resolvedUserParams = instance.resolvedUserParams;
                    ParticleKernels::ExecuteCpuWarmup(*slot.program, warmIn, slot.state, slot.pool);
                }
                slot.state.resetRequested = false;
            }
            slots.push_back(std::move(slot));
        }

        instance.emitters   = std::move(slots);
        instance.systemHash = compiled.hash;
        UpdateEnableSoloFlags(instance);
        return true;
    }

    void ParticleSystem::Reconcile(World &inWorld, std::span<const ParticleViewInfo> views)
    {
        const auto nextSerial = AssetManager::Get()->GetProductChangeSerial();
        const bool reload     = nextSerial != assetSerial;
        assetSerial           = nextSerial;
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
            if (!std::isfinite(data.rateScale) || data.rateScale < 0.f || !finiteVector(data.cameraOffset) || !finiteVector(data.spawnHalfExtent) ||
                data.spawnHalfExtent.x < 0.f || data.spawnHalfExtent.y < 0.f || data.spawnHalfExtent.z < 0.f ||
                data.spawnHalfExtent.x > MAX_PARTICLE_SPAWN_HALF_EXTENT || data.spawnHalfExtent.y > MAX_PARTICLE_SPAWN_HALF_EXTENT ||
                data.spawnHalfExtent.z > MAX_PARTICLE_SPAWN_HALF_EXTENT) {
                lastError = "Particle component rate or spawn region is invalid";
                continue;
            }

            const auto reconcile = [&](const ParticleViewInfo *view) {
                const InstanceKey key{actor->GetUuid(), view ? view->id : Uuid{}};
                auto             &instance = instances[key];
                const bool        changed  = instance.attachment != component->GetAttachment() || instance.config.effect != data.effect ||
                                      instance.config.externalInputs != data.externalInputs || instance.config.cameraRelative != data.cameraRelative ||
                                      instance.config.spawnHalfExtent != data.spawnHalfExtent;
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
            for (const auto &emitter : instance.emitters) {
                if (!emitter.program || !emitter.activeByEnableSolo || emitter.program->renderers.empty())
                    continue;
                if (emitter.actualSimTarget == ParticleSimTarget::CPU) {
                    CpuParticleSimFrame cpuFrame;
                    cpuFrame.instanceId     = emitter.runtimeInstanceId;
                    cpuFrame.programHash    = emitter.program->hash;
                    cpuFrame.view           = instance.view;
                    cpuFrame.inputSource    = instance.input.source;
                    cpuFrame.emitterToWorld = instance.transform;
                    cpuFrame.simSpace       = emitter.program->simSpace;
                    cpuFrame.subUvColumns   = emitter.program->subUvColumns;
                    cpuFrame.subUvRows      = emitter.program->subUvRows;
                    cpuFrame.renderers      = emitter.program->renderers;
                    cpuFrame.states.reserve(emitter.pool.alive.size());
                    for (const uint32_t slot : emitter.pool.alive)
                        cpuFrame.states.push_back(emitter.pool.ReadSlot(slot));
                    frame->cpuFrames.push_back(std::move(cpuFrame));
                } else {
                    GpuParticleSimFrame gpuFrame;
                    gpuFrame.instanceId        = emitter.runtimeInstanceId;
                    gpuFrame.view              = instance.view;
                    gpuFrame.worldRevision     = frameRevision;
                    gpuFrame.programHash       = emitter.program->hash;
                    gpuFrame.program           = emitter.program;
                    gpuFrame.frameHeader       = emitter.lastStep.header;
                    gpuFrame.dynamicArena      = emitter.lastStep.dynamicArena;
                    gpuFrame.resetRequested    = emitter.lastStep.resetRequested;
                    gpuFrame.simulateThisFrame = emitter.lastStep.shouldSimulate;
                    gpuFrame.warmupSubsteps    = emitter.lastStep.warmupSubsteps;
                    gpuFrame.warmupSubDt       = emitter.lastStep.warmupSubDt;
                    gpuFrame.renderers         = emitter.program->renderers;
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
