#include <framework/budget/BudgetCoordinator.h>

#include <core/console/CVar.h>
#include <framework/platform/PlatformBase.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace sky {
    namespace {
        constexpr uint64_t MIB = 1024ull * 1024ull;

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

        float ScaleForPressure(BudgetPressureLevel level) noexcept
        {
            switch (level) {
            case BudgetPressureLevel::NOMINAL:  return 1.00F;
            case BudgetPressureLevel::ELEVATED: return 0.75F;
            case BudgetPressureLevel::HIGH:     return 0.50F;
            case BudgetPressureLevel::CRITICAL: return 0.25F;
            case BudgetPressureLevel::END:      break;
            }
            return 1.00F;
        }
    } // namespace

    struct BudgetCoordinator::CvarStorage {
        CVar<int>   vramOverrideMiB;
        CVar<int>   ramCapMiB;
        CVar<float> targetFrameMs;
        CVar<int>   ioReadMiB;
        CVar<int>   gpuUploadMiB;

        CvarStorage(const BudgetProfile &profile, std::atomic<bool> &dirtyFlag)
            : vramOverrideMiB("budget.vram.overrideMiB", static_cast<int>(profile.vramOverrideTotalMiB),
                              "Override root VRAM budget in MiB (0 = auto from device)", CVarFlags::ARCHIVE)
            , ramCapMiB("budget.ram.capMiB", static_cast<int>(profile.ramTotalCapMiB),
                        "Root system RAM budget cap in MiB", CVarFlags::ARCHIVE)
            , targetFrameMs("budget.frame.targetMs", profile.targetFrameMs,
                            "Target frame duration in ms for pressure evaluation", CVarFlags::ARCHIVE)
            , ioReadMiB("budget.io.readMiBPerFrame", static_cast<int>(profile.ioReadMiBPerFrame),
                        "Per-frame streaming IO read budget in MiB", CVarFlags::ARCHIVE)
            , gpuUploadMiB("budget.gpu.uploadMiBPerFrame", static_cast<int>(profile.gpuUploadMiBPerFrame),
                           "Per-frame GPU upload budget in MiB", CVarFlags::ARCHIVE)
        {
            auto markInt   = [&dirtyFlag](const int &, const int &) { dirtyFlag.store(true, std::memory_order_release); };
            auto markFloat = [&dirtyFlag](const float &, const float &) { dirtyFlag.store(true, std::memory_order_release); };
            vramOverrideMiB.onChange = markInt;
            ramCapMiB.onChange       = markInt;
            targetFrameMs.onChange   = markFloat;
            ioReadMiB.onChange       = markInt;
            gpuUploadMiB.onChange    = markInt;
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
            ApplyRootLimitsLocked();
            PublishPressureStateLocked();
            return;
        }
        profile_        = profile;
        hardwareMemory_ = {};
        vramState_      = BudgetPressureLevel::NOMINAL;
        ramState_       = BudgetPressureLevel::NOMINAL;
        cpuState_       = BudgetPressureLevel::NOMINAL;
        gpuState_       = BudgetPressureLevel::NOMINAL;
        thermalState_   = BudgetPressureLevel::NOMINAL;
        vramEsc_ = vramRec_ = ramEsc_ = ramRec_ = cpuEsc_ = cpuRec_ = gpuEsc_ = gpuRec_ = thermalEsc_ = thermalRec_ = 0;
        cvarDirty_.store(false, std::memory_order_relaxed);

        RegisterRootPoolsLocked();
        cvars_ = std::make_unique<CvarStorage>(profile_, cvarDirty_);
        initialized_.store(true, std::memory_order_release);
        ApplyRootLimitsLocked();
        ApplyPendingOverridesLocked();
        PublishPressureStateLocked();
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
            poolOverrides_.clear();
            initialized_.store(false, std::memory_order_release);
        }
        // Destroy CVars outside mutex_ to avoid lock-order inversion with CommandRegistry.
        oldCvars.reset();
    }

    void BudgetCoordinator::RegisterRootPoolsLocked()
    {
        auto *reg = BudgetRegistry::Get();

        vramRoot_.store(reg->RegisterPool(BudgetRootNames::GPU_VRAM, BudgetKind::CAPACITY, {}), std::memory_order_release);
        ramRoot_.store(reg->RegisterPool(BudgetRootNames::CPU_RAM, BudgetKind::CAPACITY, {}), std::memory_order_release);
        cpuFrameRoot_.store(reg->RegisterPool(BudgetRootNames::CPU_FRAME_US, BudgetKind::TIME_SLICE, {}), std::memory_order_release);
        ioReadBytes_.store(reg->RegisterPool(BudgetRootNames::IO_READ_BYTES_PER_FRAME, BudgetKind::PER_FRAME_RATE, {}), std::memory_order_release);
        ioConcurrent_.store(reg->RegisterPool(BudgetRootNames::IO_CONCURRENT_READS, BudgetKind::CONCURRENCY, {}), std::memory_order_release);
        gpuUploadBytes_.store(reg->RegisterPool(BudgetRootNames::GPU_UPLOAD_BYTES, BudgetKind::PER_FRAME_RATE, {}), std::memory_order_release);
        gpuUploadCreates_.store(reg->RegisterPool(BudgetRootNames::GPU_UPLOAD_CREATES, BudgetKind::PER_FRAME_RATE, {}), std::memory_order_release);
    }

    void BudgetCoordinator::SetProfile(const BudgetProfile &profile)
    {
        std::unique_lock lock(mutex_);
        profile_ = profile;
        if (initialized_.load(std::memory_order_relaxed)) {
            ApplyRootLimitsLocked();
            ApplyPendingOverridesLocked();
            PublishPressureStateLocked();
        }
    }

    BudgetProfile BudgetCoordinator::GetProfile() const
    {
        std::lock_guard lock(mutex_);
        return profile_;
    }

    void BudgetCoordinator::SetPoolOverride(std::string_view poolName, const BudgetLimits &limits)
    {
        if (poolName.empty()) {
            return;
        }
        std::unique_lock lock(mutex_);
        poolOverrides_[std::string(poolName)] = limits;
        auto      *reg                        = BudgetRegistry::Get();
        const auto id                         = reg->FindPool(poolName);
        if (id != INVALID_BUDGET_POOL) {
            reg->SetLimits(id, limits);
        }
    }

    void BudgetCoordinator::ClearPoolOverride(std::string_view poolName)
    {
        std::unique_lock lock(mutex_);
        poolOverrides_.erase(std::string(poolName));
    }

    void BudgetCoordinator::ApplyPendingOverridesLocked()
    {
        if (poolOverrides_.empty()) {
            return;
        }
        auto *reg = BudgetRegistry::Get();
        for (const auto &[name, limits] : poolOverrides_) {
            const auto id = reg->FindPool(name);
            if (id != INVALID_BUDGET_POOL) {
                reg->SetLimits(id, limits);
            }
        }
    }

    void BudgetCoordinator::ApplyVramRootLocked()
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
            const uint64_t minFloor = MiBToBytes(profile_.vramMinRootMiB);
            totalVram               = std::max(totalVram, std::min(minFloor, hardwareMemory_.availableBytes));
        }

        // Updating gpu.vram automatically triggers BudgetRegistry::RebalanceChildren for all registered domain buckets.
        reg->SetLimits(vramRoot_.load(std::memory_order_relaxed),
                       {.guaranteedMin = 0, .softCap = SoftCap85(totalVram), .hardCap = totalVram, .weight = 1.0F});
    }

    void BudgetCoordinator::ApplyRootLimitsLocked()
    {
        auto *reg = BudgetRegistry::Get();
        ApplyVramRootLocked();

        const uint64_t ramBytes = MiBToBytes(profile_.ramTotalCapMiB);
        reg->SetLimits(ramRoot_.load(std::memory_order_relaxed),
                       {.guaranteedMin = ramBytes / 4u, .softCap = SoftCap85(ramBytes), .hardCap = ramBytes});

        const uint64_t frameUs = MsToUs(profile_.targetFrameMs);
        reg->SetLimits(cpuFrameRoot_.load(std::memory_order_relaxed),
                       {.guaranteedMin = frameUs / 2u, .softCap = SoftCap85(frameUs), .hardCap = frameUs});

        const uint64_t ioBytes = MiBToBytes(profile_.ioReadMiBPerFrame);
        reg->SetLimits(ioReadBytes_.load(std::memory_order_relaxed), {.softCap = SoftCap85(ioBytes), .hardCap = ioBytes});
        reg->SetLimits(ioConcurrent_.load(std::memory_order_relaxed),
                       {.softCap = profile_.ioMaxConcurrentReads, .hardCap = profile_.ioMaxConcurrentReads});

        const uint64_t uploadBytes = MiBToBytes(profile_.gpuUploadMiBPerFrame);
        reg->SetLimits(gpuUploadBytes_.load(std::memory_order_relaxed), {.softCap = SoftCap85(uploadBytes), .hardCap = uploadBytes});
        reg->SetLimits(gpuUploadCreates_.load(std::memory_order_relaxed),
                       {.softCap = profile_.gpuCreatesPerFrame, .hardCap = profile_.gpuCreatesPerFrame});
    }

    void BudgetCoordinator::SyncCvarOverridesLocked()
    {
        if (!cvars_ || !cvarDirty_.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        if (cvars_->vramOverrideMiB.Get() >= 0) {
            profile_.vramOverrideTotalMiB = static_cast<uint32_t>(cvars_->vramOverrideMiB.Get());
        }
        if (cvars_->ramCapMiB.Get() > 0) {
            profile_.ramTotalCapMiB = static_cast<uint32_t>(cvars_->ramCapMiB.Get());
        }
        if (cvars_->targetFrameMs.Get() > 0.0F) {
            profile_.targetFrameMs = cvars_->targetFrameMs.Get();
        }
        if (cvars_->ioReadMiB.Get() > 0) {
            profile_.ioReadMiBPerFrame = static_cast<uint32_t>(cvars_->ioReadMiB.Get());
        }
        if (cvars_->gpuUploadMiB.Get() > 0) {
            profile_.gpuUploadMiBPerFrame = static_cast<uint32_t>(cvars_->gpuUploadMiB.Get());
        }
        ApplyRootLimitsLocked();
    }

    void BudgetCoordinator::UpdateHardwareMemory(const HardwareMemorySnapshot &memory)
    {
        std::unique_lock lock(mutex_);
        hardwareMemory_ = memory;
        if (initialized_.load(std::memory_order_relaxed)) {
            ApplyVramRootLocked();
            ApplyPendingOverridesLocked();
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

    BudgetPressureLevel BudgetCoordinator::EvaluateTimePressureLocked(float ms) const noexcept
    {
        const float targetMs = std::max(profile_.targetFrameMs, 1.0F);
        const float ratio    = std::max(0.0F, ms) / targetMs;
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

    BudgetPressureLevel BudgetCoordinator::EvaluateCapacityPressureLocked(BudgetPoolId id) const noexcept
    {
        const auto snap = BudgetRegistry::Get()->GetSnapshot(id);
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

    void BudgetCoordinator::PublishPressureStateLocked()
    {
        BudgetPressureState state;
        state.vramPressure    = vramState_;
        state.ramPressure     = ramState_;
        state.cpuPressure     = cpuState_;
        state.gpuPressure     = gpuState_;
        state.thermalPressure = thermalState_;
        state.overallPressure = std::max({vramState_, ramState_, cpuState_, gpuState_, thermalState_});

        state.vramScale = ScaleForPressure(vramState_);
        state.ramScale  = ScaleForPressure(ramState_);

        const BudgetPressureLevel computeLevel = std::max({cpuState_, gpuState_, thermalState_});
        state.computeScale                     = ScaleForPressure(computeLevel);

        switch (vramState_) {
        case BudgetPressureLevel::NOMINAL:  state.vramReclaimAction = BudgetReclaimAction::NONE; break;
        case BudgetPressureLevel::ELEVATED: state.vramReclaimAction = BudgetReclaimAction::TRIM_SLACK; break;
        case BudgetPressureLevel::HIGH:     state.vramReclaimAction = BudgetReclaimAction::STEP_DOWN_QUALITY; break;
        case BudgetPressureLevel::CRITICAL: state.vramReclaimAction = BudgetReclaimAction::EMERGENCY_SHED; break;
        case BudgetPressureLevel::END:      break;
        }

        switch (computeLevel) {
        case BudgetPressureLevel::NOMINAL:
        case BudgetPressureLevel::ELEVATED: state.forcedMinDetailTier = 0u; break;
        case BudgetPressureLevel::HIGH:     state.forcedMinDetailTier = 1u; break;
        case BudgetPressureLevel::CRITICAL: state.forcedMinDetailTier = 2u; break;
        case BudgetPressureLevel::END:      break;
        }

        BudgetRegistry::Get()->SetPressureState(state);
    }

    void BudgetCoordinator::UpdateFrame(const FramePerfSnapshot &perf, const ThermalSnapshot *thermalOverride)
    {
        std::unique_lock lock(mutex_);
        if (!initialized_.load(std::memory_order_relaxed)) {
            return;
        }
        SyncCvarOverridesLocked();
        ApplyPendingOverridesLocked();

        auto *reg = BudgetRegistry::Get();
        if (perf.cpuFrameMs > 0.0F) {
            reg->ReportTimeUs(cpuFrameRoot_.load(std::memory_order_relaxed), MsToUs(perf.cpuFrameMs));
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

        const auto rawVram    = EvaluateCapacityPressureLocked(vramRoot_.load(std::memory_order_relaxed));
        const auto rawRam     = EvaluateCapacityPressureLocked(ramRoot_.load(std::memory_order_relaxed));
        const auto rawCpu     = EvaluateTimePressureLocked(perf.cpuFrameMs);
        const auto rawGpu     = EvaluateTimePressureLocked(perf.gpuFrameMs);
        const auto rawThermal = EvaluateThermalPressureLocked(thermal);

        vramState_    = StepHysteresisLocked(vramState_, rawVram, vramEsc_, vramRec_);
        ramState_     = StepHysteresisLocked(ramState_, rawRam, ramEsc_, ramRec_);
        cpuState_     = StepHysteresisLocked(cpuState_, rawCpu, cpuEsc_, cpuRec_);
        gpuState_     = StepHysteresisLocked(gpuState_, rawGpu, gpuEsc_, gpuRec_);
        thermalState_ = StepHysteresisLocked(thermalState_, rawThermal, thermalEsc_, thermalRec_);

        PublishPressureStateLocked();
        reg->BeginFrame();
    }

    BudgetPressureState BudgetCoordinator::GetPressureState() const noexcept
    {
        return BudgetRegistry::Get()->GetPressureState();
    }

} // namespace sky
