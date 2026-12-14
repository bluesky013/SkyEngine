#include <framework/budget/BudgetCoordinator.h>

#include <core/console/CVar.h>
#include <framework/platform/PlatformBase.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace sky {
    namespace {
        constexpr uint64_t MIB = 1024ull * 1024ull;

        // VRAM bucket reclaim priority: lower values yield borrowed slack first (textures before geometry).
        constexpr uint8_t RECLAIM_PRIO_TEXTURES  = 10;
        constexpr uint8_t RECLAIM_PRIO_GEOMETRY  = 20;
        constexpr uint8_t RECLAIM_PRIO_LIGHTING  = 30;
        constexpr uint8_t RECLAIM_PRIO_PARTICLES = 40;
        constexpr uint8_t RECLAIM_PRIO_TRANSIENT = 50;

        uint64_t MiBToBytes(uint32_t mib) noexcept
        {
            return static_cast<uint64_t>(mib) * MIB;
        }

        uint64_t MsToUs(float ms) noexcept
        {
            if (!std::isfinite(ms) || ms <= 0.0F) {
                return 0;
            }
            return static_cast<uint64_t>(ms * 1000.0F);
        }

        uint64_t SoftCap85(uint64_t hardCap) noexcept
        {
            return hardCap > 0 ? std::max<uint64_t>(1u, (hardCap / 20u) * 17u) : 0;
        }
    } // namespace

    struct BudgetCoordinator::CvarStorage {
        CVar<int>   vramOverrideMiB;
        CVar<int>   ioReadMiB;
        CVar<int>   maxParticles;
        CVar<int>   maxFullRateAnims;
        CVar<float> animCpuMs;
        CVar<float> particleCpuMs;
        CVar<float> forcedMipBias;
        CVar<float> forcedMeshLodBias;

        CvarStorage(const BudgetProfile &profile, std::atomic<bool> &dirtyFlag)
            : vramOverrideMiB("budget.vram.overrideMiB", static_cast<int>(profile.vramOverrideTotalMiB),
                              "Override total VRAM budget in MiB (0 = auto from device)", CVarFlags::ARCHIVE)
            , ioReadMiB("budget.io.readMiBPerFrame", static_cast<int>(profile.ioReadMiBPerFrame),
                        "Per-frame streaming IO read budget in MiB", CVarFlags::ARCHIVE)
            , maxParticles("budget.particles.maxActive", static_cast<int>(profile.maxActiveParticles),
                           "Global active particle budget cap", CVarFlags::ARCHIVE)
            , maxFullRateAnims("budget.animation.maxFullRate", static_cast<int>(profile.maxFullRateAnimations),
                               "Maximum full-rate (60Hz) animated instances", CVarFlags::ARCHIVE)
            , animCpuMs("budget.animation.cpuMs", profile.animCpuBudgetMs,
                        "Per-frame animation CPU time budget in ms", CVarFlags::ARCHIVE)
            , particleCpuMs("budget.particles.cpuMs", profile.particleCpuBudgetMs,
                            "Per-frame particle simulation CPU time budget in ms", CVarFlags::ARCHIVE)
            , forcedMipBias("budget.quality.mipBias", 0.0F,
                            "Additive global texture mip bias override", CVarFlags::NONE)
            , forcedMeshLodBias("budget.quality.meshLodBias", 0.0F,
                                "Additive global mesh LOD bias override", CVarFlags::NONE)
        {
            auto markInt   = [&dirtyFlag](const int &, const int &) { dirtyFlag.store(true, std::memory_order_release); };
            auto markFloat = [&dirtyFlag](const float &, const float &) { dirtyFlag.store(true, std::memory_order_release); };
            vramOverrideMiB.onChange   = markInt;
            ioReadMiB.onChange         = markInt;
            maxParticles.onChange      = markInt;
            maxFullRateAnims.onChange  = markInt;
            animCpuMs.onChange         = markFloat;
            particleCpuMs.onChange     = markFloat;
            forcedMipBias.onChange     = markFloat;
            forcedMeshLodBias.onChange = markFloat;
        }
    };

    BudgetCoordinator::BudgetCoordinator() = default;

    BudgetCoordinator::~BudgetCoordinator()
    {
        Shutdown();
    }

    bool BudgetCoordinator::IsInitialized() const noexcept
    {
        return initialized_.load(std::memory_order_acquire);
    }

    void BudgetCoordinator::Init(const BudgetProfile &profile)
    {
        std::unique_lock lock(mutex_);
        if (initialized_.load(std::memory_order_relaxed)) {
            profile_ = profile;
            ApplyProfileLimitsLocked();
            PublishDirectiveLocked();
            return;
        }
        profile_        = profile;
        hardwareMemory_ = {};
        vramState_      = BudgetPressureLevel::NOMINAL;
        cpuState_       = BudgetPressureLevel::NOMINAL;
        thermalState_   = BudgetPressureLevel::NOMINAL;
        vramEsc_ = vramRec_ = cpuEsc_ = cpuRec_ = thermalEsc_ = thermalRec_ = 0;
        ewmaCpuRatio_ = 0.0F;
        cvarDirty_.store(false, std::memory_order_relaxed);

        RegisterPoolsLocked();
        cvars_ = std::make_unique<CvarStorage>(profile_, cvarDirty_);
        initialized_.store(true, std::memory_order_release);
        ApplyProfileLimitsLocked();
        PublishDirectiveLocked();
    }

    void BudgetCoordinator::Shutdown()
    {
        std::unique_ptr<CvarStorage> oldCvars;
        {
            std::unique_lock lock(mutex_);
            if (!initialized_.load(std::memory_order_relaxed)) {
                return;
            }
            oldCvars = std::move(cvars_);
            initialized_.store(false, std::memory_order_release);
        }
        // Destroy CVars outside mutex_ to avoid lock-order inversion with CommandRegistry.
        oldCvars.reset();
    }

    void BudgetCoordinator::RegisterPoolsLocked()
    {
        auto *reg = BudgetRegistry::Get();

        const auto vRoot = reg->RegisterPool(BudgetNames::GPU_VRAM, BudgetKind::CAPACITY, {});
        vramRoot_.store(vRoot, std::memory_order_release);
        vramTextures_.store(reg->RegisterPool(BudgetNames::GPU_VRAM_TEXTURES, BudgetKind::CAPACITY, {}, vRoot), std::memory_order_release);
        vramTransient_.store(reg->RegisterPool(BudgetNames::GPU_VRAM_TRANSIENT, BudgetKind::CAPACITY, {}, vRoot), std::memory_order_release);
        vramGeometry_.store(reg->RegisterPool(BudgetNames::GPU_VRAM_GEOMETRY, BudgetKind::CAPACITY, {}, vRoot), std::memory_order_release);
        vramParticles_.store(reg->RegisterPool(BudgetNames::GPU_VRAM_PARTICLES, BudgetKind::CAPACITY, {}, vRoot), std::memory_order_release);
        vramLighting_.store(reg->RegisterPool(BudgetNames::GPU_VRAM_LIGHTING, BudgetKind::CAPACITY, {}, vRoot), std::memory_order_release);

        const auto rRoot = reg->RegisterPool(BudgetNames::CPU_RAM, BudgetKind::CAPACITY, {});
        ramRoot_.store(rRoot, std::memory_order_release);
        ramRenderCache_.store(reg->RegisterPool(BudgetNames::CPU_RAM_RENDER_CACHE, BudgetKind::CAPACITY, {}, rRoot), std::memory_order_release);
        ramAnimation_.store(reg->RegisterPool(BudgetNames::CPU_RAM_ANIMATION, BudgetKind::CAPACITY, {}, rRoot), std::memory_order_release);
        ramParticles_.store(reg->RegisterPool(BudgetNames::CPU_RAM_PARTICLES, BudgetKind::CAPACITY, {}, rRoot), std::memory_order_release);
        ramPhysics_.store(reg->RegisterPool(BudgetNames::CPU_RAM_PHYSICS, BudgetKind::CAPACITY, {}, rRoot), std::memory_order_release);
        ramWorldStream_.store(reg->RegisterPool(BudgetNames::CPU_RAM_WORLD_STREAMING, BudgetKind::CAPACITY, {}, rRoot), std::memory_order_release);
        ramAudio_.store(reg->RegisterPool(BudgetNames::CPU_RAM_AUDIO, BudgetKind::CAPACITY, {}, rRoot), std::memory_order_release);
        ramShaderCache_.store(reg->RegisterPool(BudgetNames::CPU_RAM_SHADER_CACHE, BudgetKind::CAPACITY, {}, rRoot), std::memory_order_release);

        const auto cRoot = reg->RegisterPool(BudgetNames::CPU_FRAME_US, BudgetKind::TIME_SLICE, {});
        cpuFrameRoot_.store(cRoot, std::memory_order_release);
        cpuAnim_.store(reg->RegisterPool(BudgetNames::CPU_FRAME_US_ANIMATION, BudgetKind::TIME_SLICE, {}, cRoot), std::memory_order_release);
        cpuParticles_.store(reg->RegisterPool(BudgetNames::CPU_FRAME_US_PARTICLES, BudgetKind::TIME_SLICE, {}, cRoot), std::memory_order_release);
        cpuPhysics_.store(reg->RegisterPool(BudgetNames::CPU_FRAME_US_PHYSICS, BudgetKind::TIME_SLICE, {}, cRoot), std::memory_order_release);
        cpuRenderPrep_.store(reg->RegisterPool(BudgetNames::CPU_FRAME_US_RENDER, BudgetKind::TIME_SLICE, {}, cRoot), std::memory_order_release);
        cpuStreaming_.store(reg->RegisterPool(BudgetNames::CPU_FRAME_US_STREAMING, BudgetKind::TIME_SLICE, {}, cRoot), std::memory_order_release);

        ioReadBytes_.store(reg->RegisterPool(BudgetNames::IO_READ_BYTES_PER_FRAME, BudgetKind::PER_FRAME_RATE, {}), std::memory_order_release);
        ioConcurrent_.store(reg->RegisterPool(BudgetNames::IO_CONCURRENT_READS, BudgetKind::CONCURRENCY, {}), std::memory_order_release);
        gpuUploadBytes_.store(reg->RegisterPool(BudgetNames::GPU_UPLOAD_BYTES, BudgetKind::PER_FRAME_RATE, {}), std::memory_order_release);
        gpuUploadCreates_.store(reg->RegisterPool(BudgetNames::GPU_UPLOAD_CREATES, BudgetKind::PER_FRAME_RATE, {}), std::memory_order_release);

        countParticles_.store(reg->RegisterPool(BudgetNames::COUNT_PARTICLES_ACTIVE, BudgetKind::CAPACITY, {}), std::memory_order_release);
        countAnim_.store(reg->RegisterPool(BudgetNames::COUNT_ANIMATION_ACTIVE, BudgetKind::CAPACITY, {}), std::memory_order_release);
        countAudioVoices_.store(reg->RegisterPool(BudgetNames::COUNT_AUDIO_VOICES, BudgetKind::CAPACITY, {}), std::memory_order_release);
        countNavTiles_.store(reg->RegisterPool(BudgetNames::COUNT_NAVIGATION_TILES, BudgetKind::CAPACITY, {}), std::memory_order_release);
    }

    void BudgetCoordinator::SetProfile(const BudgetProfile &profile)
    {
        std::unique_lock lock(mutex_);
        profile_ = profile;
        if (initialized_.load(std::memory_order_relaxed)) {
            ApplyProfileLimitsLocked();
            PublishDirectiveLocked();
        }
    }

    BudgetProfile BudgetCoordinator::GetProfile() const
    {
        std::lock_guard lock(mutex_);
        return profile_;
    }

    void BudgetCoordinator::ApplyVramPartitionLocked()
    {
        auto    *reg       = BudgetRegistry::Get();
        uint64_t totalVram = MiBToBytes(profile_.vramFallbackTotalMiB);

        if (profile_.vramOverrideTotalMiB > 0) {
            totalVram = MiBToBytes(profile_.vramOverrideTotalMiB);
        } else if (hardwareMemory_.valid && hardwareMemory_.availableBytes > 0) {
            const float  frac   = hardwareMemory_.isUnifiedMemory ? profile_.vramUmaFraction : profile_.vramDiscreteFraction;
            const double safeFr = std::isfinite(frac) ? std::clamp<double>(frac, 0.1, 0.95) : 0.5;
            totalVram           = static_cast<uint64_t>(static_cast<double>(hardwareMemory_.availableBytes) * safeFr);
            if (hardwareMemory_.budgetBytes > 0) {
                const uint64_t maxBudget = (hardwareMemory_.budgetBytes / 10u) * 9u;
                totalVram                = std::min(totalVram, maxBudget);
            }
            const uint64_t minFloor = MiBToBytes(profile_.vramMinTextureMiB);
            totalVram               = std::max(totalVram, std::min(minFloor, hardwareMemory_.availableBytes));
        }

        const double wTex   = std::max(0.0F, profile_.vramTextureWeight);
        const double wTrans = std::max(0.0F, profile_.vramTransientWeight);
        const double wGeom  = std::max(0.0F, profile_.vramGeometryWeight);
        const double wPart  = std::max(0.0F, profile_.vramParticleWeight);
        const double wLight = std::max(0.0F, profile_.vramLightingWeight);
        const double wSum   = std::max(1e-6, wTex + wTrans + wGeom + wPart + wLight);

        const auto share = [&](double w) -> uint64_t {
            return static_cast<uint64_t>(static_cast<double>(totalVram) * (w / wSum));
        };

        const uint64_t texCap   = std::max(share(wTex), std::min(MiBToBytes(profile_.vramMinTextureMiB), totalVram));
        const uint64_t transCap = share(wTrans);
        const uint64_t geomCap  = share(wGeom);
        const uint64_t partCap  = share(wPart);
        const uint64_t lightCap = share(wLight);

        reg->SetLimits(vramRoot_.load(std::memory_order_relaxed),
                       {.guaranteedMin = 0, .softCap = SoftCap85(totalVram), .hardCap = totalVram, .weight = 1.0F});
        reg->SetLimits(vramTextures_.load(std::memory_order_relaxed),
                       {.guaranteedMin   = std::min(MiBToBytes(profile_.vramMinTextureMiB), texCap),
                        .softCap         = SoftCap85(texCap),
                        .hardCap         = texCap,
                        .weight          = profile_.vramTextureWeight,
                        .reclaimPriority = RECLAIM_PRIO_TEXTURES,
                        .canBorrowSlack  = profile_.vramAllowTextureBorrow});
        reg->SetLimits(vramTransient_.load(std::memory_order_relaxed),
                       {.guaranteedMin   = transCap / 2u,
                        .softCap         = SoftCap85(transCap),
                        .hardCap         = transCap,
                        .weight          = profile_.vramTransientWeight,
                        .reclaimPriority = RECLAIM_PRIO_TRANSIENT,
                        .canBorrowSlack  = false});
        reg->SetLimits(vramGeometry_.load(std::memory_order_relaxed),
                       {.guaranteedMin   = geomCap / 2u,
                        .softCap         = SoftCap85(geomCap),
                        .hardCap         = geomCap,
                        .weight          = profile_.vramGeometryWeight,
                        .reclaimPriority = RECLAIM_PRIO_GEOMETRY,
                        .canBorrowSlack  = profile_.vramAllowGeometryBorrow});
        reg->SetLimits(vramParticles_.load(std::memory_order_relaxed),
                       {.guaranteedMin   = partCap / 2u,
                        .softCap         = SoftCap85(partCap),
                        .hardCap         = partCap,
                        .weight          = profile_.vramParticleWeight,
                        .reclaimPriority = RECLAIM_PRIO_PARTICLES,
                        .canBorrowSlack  = false});
        reg->SetLimits(vramLighting_.load(std::memory_order_relaxed),
                       {.guaranteedMin   = lightCap / 2u,
                        .softCap         = SoftCap85(lightCap),
                        .hardCap         = lightCap,
                        .weight          = profile_.vramLightingWeight,
                        .reclaimPriority = RECLAIM_PRIO_LIGHTING,
                        .canBorrowSlack  = false});
    }

    void BudgetCoordinator::ApplyProfileLimitsLocked()
    {
        auto *reg = BudgetRegistry::Get();
        ApplyVramPartitionLocked();

        const auto setCap = [&](const std::atomic<BudgetPoolId> &id, uint64_t hardCap) {
            reg->SetLimits(id.load(std::memory_order_relaxed),
                           {.guaranteedMin = hardCap / 4u, .softCap = SoftCap85(hardCap), .hardCap = hardCap});
        };

        setCap(ramRoot_, MiBToBytes(profile_.ramTotalCapMiB));
        setCap(ramRenderCache_, MiBToBytes(profile_.ramRenderCacheMiB));
        setCap(ramAnimation_, MiBToBytes(profile_.ramAnimationMiB));
        setCap(ramParticles_, MiBToBytes(profile_.ramParticlesMiB));
        setCap(ramPhysics_, MiBToBytes(profile_.ramPhysicsMiB));
        setCap(ramWorldStream_, MiBToBytes(profile_.ramWorldStreamingMiB));
        setCap(ramAudio_, MiBToBytes(profile_.ramAudioMiB));
        setCap(ramShaderCache_, MiBToBytes(profile_.ramShaderCacheMiB));

        const auto setTime = [&](const std::atomic<BudgetPoolId> &id, float ms) {
            const uint64_t us = MsToUs(ms);
            reg->SetLimits(id.load(std::memory_order_relaxed), {.guaranteedMin = us / 2u, .softCap = SoftCap85(us), .hardCap = us});
        };
        setTime(cpuFrameRoot_, profile_.targetFrameMs);
        setTime(cpuAnim_, profile_.animCpuBudgetMs);
        setTime(cpuParticles_, profile_.particleCpuBudgetMs);
        setTime(cpuPhysics_, profile_.physicsCpuBudgetMs);
        setTime(cpuRenderPrep_, profile_.renderPrepareCpuBudgetMs);
        setTime(cpuStreaming_, profile_.streamingCpuBudgetMs);

        reg->SetLimits(ioReadBytes_.load(std::memory_order_relaxed),
                       {.softCap = SoftCap85(MiBToBytes(profile_.ioReadMiBPerFrame)), .hardCap = MiBToBytes(profile_.ioReadMiBPerFrame)});
        reg->SetLimits(ioConcurrent_.load(std::memory_order_relaxed),
                       {.softCap = profile_.ioMaxConcurrentReads, .hardCap = profile_.ioMaxConcurrentReads});
        reg->SetLimits(gpuUploadBytes_.load(std::memory_order_relaxed),
                       {.softCap = SoftCap85(MiBToBytes(profile_.gpuUploadMiBPerFrame)), .hardCap = MiBToBytes(profile_.gpuUploadMiBPerFrame)});
        reg->SetLimits(gpuUploadCreates_.load(std::memory_order_relaxed),
                       {.softCap = profile_.gpuCreatesPerFrame, .hardCap = profile_.gpuCreatesPerFrame});

        setCap(countParticles_, profile_.maxActiveParticles);
        setCap(countAnim_, profile_.maxFullRateAnimations);
        setCap(countAudioVoices_, profile_.maxAudioVoices);
        setCap(countNavTiles_, profile_.maxNavigationTiles);
    }

    void BudgetCoordinator::SyncCvarOverridesLocked()
    {
        if (!cvars_ || !cvarDirty_.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        if (cvars_->vramOverrideMiB.Get() >= 0) {
            profile_.vramOverrideTotalMiB = static_cast<uint32_t>(cvars_->vramOverrideMiB.Get());
        }
        if (cvars_->ioReadMiB.Get() > 0) {
            profile_.ioReadMiBPerFrame = static_cast<uint32_t>(cvars_->ioReadMiB.Get());
        }
        if (cvars_->maxParticles.Get() > 0) {
            profile_.maxActiveParticles = static_cast<uint32_t>(cvars_->maxParticles.Get());
        }
        if (cvars_->maxFullRateAnims.Get() > 0) {
            profile_.maxFullRateAnimations = static_cast<uint32_t>(cvars_->maxFullRateAnims.Get());
        }
        if (cvars_->animCpuMs.Get() > 0.0F) {
            profile_.animCpuBudgetMs = cvars_->animCpuMs.Get();
        }
        if (cvars_->particleCpuMs.Get() > 0.0F) {
            profile_.particleCpuBudgetMs = cvars_->particleCpuMs.Get();
        }
        ApplyProfileLimitsLocked();
    }

    void BudgetCoordinator::UpdateHardwareMemory(const HardwareMemorySnapshot &memory)
    {
        std::unique_lock lock(mutex_);
        hardwareMemory_ = memory;
        if (initialized_.load(std::memory_order_relaxed)) {
            ApplyVramPartitionLocked();
        }
    }

    BudgetPressureLevel BudgetCoordinator::EvaluateThermalPressureLocked(const ThermalSnapshot &thermal) const noexcept
    {
        if (thermal.status >= ThermalStatus::CRITICAL || thermal.headroom <= 0.15F) {
            return BudgetPressureLevel::CRITICAL;
        }
        if (thermal.status >= ThermalStatus::SEVERE || thermal.headroom <= 0.35F) {
            return BudgetPressureLevel::HIGH;
        }
        if (thermal.status >= ThermalStatus::MODERATE || thermal.headroom <= 0.55F) {
            return BudgetPressureLevel::ELEVATED;
        }
        return BudgetPressureLevel::NOMINAL;
    }

    BudgetPressureLevel BudgetCoordinator::EvaluateCpuPressureLocked(const FramePerfSnapshot &perf) const noexcept
    {
        const float targetMs = std::max(profile_.targetFrameMs, 1.0F);
        const float ratio    = std::max(perf.cpuFrameMs, perf.gpuFrameMs) / targetMs;
        if (ratio >= 1.15F) {
            return BudgetPressureLevel::CRITICAL;
        }
        if (ratio >= 0.98F) {
            return BudgetPressureLevel::HIGH;
        }
        if (ratio >= 0.85F) {
            return BudgetPressureLevel::ELEVATED;
        }
        return BudgetPressureLevel::NOMINAL;
    }

    BudgetPressureLevel BudgetCoordinator::EvaluateVramPressureLocked() const noexcept
    {
        const auto snap = BudgetRegistry::Get()->GetSnapshot(vramRoot_.load(std::memory_order_relaxed));
        return snap ? snap->level : BudgetPressureLevel::NOMINAL;
    }

    BudgetPressureLevel BudgetCoordinator::StepHysteresisLocked(BudgetPressureLevel current,
                                                                BudgetPressureLevel target,
                                                                uint32_t           &escalateCounter,
                                                                uint32_t           &recoverCounter) const noexcept
    {
        if (target == current) {
            escalateCounter = 0;
            recoverCounter  = 0;
            return current;
        }
        if (target > current) {
            recoverCounter = 0;
            if (target == BudgetPressureLevel::CRITICAL || ++escalateCounter >= std::max<uint32_t>(1u, profile_.pressureEscalateFrames)) {
                escalateCounter = 0;
                return target;
            }
            return current;
        }
        escalateCounter = 0;
        if (++recoverCounter >= std::max<uint32_t>(1u, profile_.pressureRecoverFrames)) {
            recoverCounter = 0;
            return static_cast<BudgetPressureLevel>(static_cast<uint8_t>(current) - 1u);
        }
        return current;
    }

    void BudgetCoordinator::PublishDirectiveLocked()
    {
        BudgetQualityDirective dir;
        dir.vramPressure    = vramState_;
        dir.cpuPressure     = cpuState_;
        dir.thermalPressure = thermalState_;
        dir.overallPressure = std::max({vramState_, cpuState_, thermalState_});

        switch (vramState_) {
        case BudgetPressureLevel::NOMINAL:
            dir.textureMipBias    = 0.0F;
            dir.meshLodBias       = 0.0F;
            dir.vramReclaimAction = BudgetReclaimAction::NONE;
            break;
        case BudgetPressureLevel::ELEVATED:
            dir.textureMipBias    = 0.5F;
            dir.meshLodBias       = 0.25F;
            dir.vramReclaimAction = BudgetReclaimAction::TRIM_SLACK;
            break;
        case BudgetPressureLevel::HIGH:
            dir.textureMipBias    = 1.0F;
            dir.meshLodBias       = 1.0F;
            dir.vramReclaimAction = BudgetReclaimAction::STEP_DOWN_QUALITY;
            break;
        case BudgetPressureLevel::CRITICAL:
            dir.textureMipBias    = 2.0F;
            dir.meshLodBias       = 2.0F;
            dir.vramReclaimAction = BudgetReclaimAction::EMERGENCY_SHED;
            break;
        case BudgetPressureLevel::END:
            break;
        }

        const BudgetPressureLevel computePressure = std::max(cpuState_, thermalState_);
        switch (computePressure) {
        case BudgetPressureLevel::NOMINAL:
            dir.particleRateScale  = 1.0F;
            dir.animFullRateRatio  = 1.0F;
            dir.animMaxDetailTier  = 0u;
            dir.shadowQualityScale = 1.0F;
            dir.giUpdateScale      = 1.0F;
            break;
        case BudgetPressureLevel::ELEVATED:
            dir.particleRateScale  = 0.75F;
            dir.animFullRateRatio  = 0.75F;
            dir.animMaxDetailTier  = 0u;
            dir.shadowQualityScale = 0.85F;
            dir.giUpdateScale      = 0.75F;
            dir.meshLodBias        = std::max(dir.meshLodBias, 0.25F);
            break;
        case BudgetPressureLevel::HIGH:
            dir.particleRateScale  = 0.50F;
            dir.animFullRateRatio  = 0.50F;
            dir.animMaxDetailTier  = 1u;
            dir.shadowQualityScale = 0.65F;
            dir.giUpdateScale      = 0.50F;
            dir.meshLodBias        = std::max(dir.meshLodBias, 0.75F);
            break;
        case BudgetPressureLevel::CRITICAL:
            dir.particleRateScale  = 0.25F;
            dir.animFullRateRatio  = 0.25F;
            dir.animMaxDetailTier  = 2u;
            dir.shadowQualityScale = 0.50F;
            dir.giUpdateScale      = 0.25F;
            dir.meshLodBias        = std::max(dir.meshLodBias, 1.5F);
            dir.textureMipBias     = std::max(dir.textureMipBias, 1.0F);
            break;
        case BudgetPressureLevel::END:
            break;
        }

        if (cvars_) {
            dir.textureMipBias += cvars_->forcedMipBias.Get();
            dir.meshLodBias += cvars_->forcedMeshLodBias.Get();
        }

        BudgetRegistry::Get()->SetDirective(dir);
    }

    void BudgetCoordinator::UpdateFrame(const FramePerfSnapshot &perf, const ThermalSnapshot *thermalOverride)
    {
        std::unique_lock lock(mutex_);
        if (!initialized_.load(std::memory_order_relaxed)) {
            return;
        }
        SyncCvarOverridesLocked();

        auto *reg = BudgetRegistry::Get();
        if (perf.cpuFrameMs > 0.0F) {
            reg->ReportTimeUs(cpuFrameRoot_.load(std::memory_order_relaxed), MsToUs(perf.cpuFrameMs));
        }
        if (perf.animCpuMs > 0.0F) {
            reg->ReportTimeUs(cpuAnim_.load(std::memory_order_relaxed), MsToUs(perf.animCpuMs));
        }
        if (perf.particleCpuMs > 0.0F) {
            reg->ReportTimeUs(cpuParticles_.load(std::memory_order_relaxed), MsToUs(perf.particleCpuMs));
        }
        if (perf.physicsCpuMs > 0.0F) {
            reg->ReportTimeUs(cpuPhysics_.load(std::memory_order_relaxed), MsToUs(perf.physicsCpuMs));
        }
        if (perf.renderPrepareMs > 0.0F) {
            reg->ReportTimeUs(cpuRenderPrep_.load(std::memory_order_relaxed), MsToUs(perf.renderPrepareMs));
        }
        if (perf.streamingCpuMs > 0.0F) {
            reg->ReportTimeUs(cpuStreaming_.load(std::memory_order_relaxed), MsToUs(perf.streamingCpuMs));
        }

        ThermalSnapshot thermal;
        if (thermalOverride != nullptr) {
            thermal = *thermalOverride;
        } else if (auto *platform = Platform::Get(); platform != nullptr && platform->GetImpl() != nullptr) {
            if (auto *perfMgr = platform->GetPerformanceManager(); perfMgr != nullptr) {
                if (auto *iThermal = perfMgr->GetIThermal(); iThermal != nullptr) {
                    thermal.headroom = iThermal->GetThermalHeadroom();
                }
            }
        }

        const float instantCpu = std::max(perf.cpuFrameMs, perf.gpuFrameMs) / std::max(profile_.targetFrameMs, 1.0F);
        ewmaCpuRatio_          = ewmaCpuRatio_ * 0.75F + instantCpu * 0.25F;

        const auto rawVram    = EvaluateVramPressureLocked();
        const auto rawCpu     = EvaluateCpuPressureLocked(perf);
        const auto rawThermal = EvaluateThermalPressureLocked(thermal);

        vramState_    = StepHysteresisLocked(vramState_, rawVram, vramEsc_, vramRec_);
        cpuState_     = StepHysteresisLocked(cpuState_, rawCpu, cpuEsc_, cpuRec_);
        thermalState_ = StepHysteresisLocked(thermalState_, rawThermal, thermalEsc_, thermalRec_);

        PublishDirectiveLocked();
        reg->BeginFrame();
    }

    BudgetQualityDirective BudgetCoordinator::GetDirective() const noexcept
    {
        return BudgetRegistry::Get()->GetDirective();
    }

} // namespace sky
