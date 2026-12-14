//
// Framework-level budget orchestrator: thread-safe single-owner CVar management,
// bucketed hardware VRAM/RAM partitioning, and closed-loop pressure directives.
//

#pragma once

#include <core/budget/BudgetRegistry.h>
#include <core/budget/BudgetTypes.h>
#include <core/environment/Singleton.h>
#include <framework/budget/BudgetProfile.h>
#include <framework/performance/AdaptivePerfManager.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

namespace sky {

    // Plain POD snapshot forwarded by Aurora RHI or platform memory queries without coupling Framework to Aurora.
    struct HardwareMemorySnapshot {
        bool     valid           = false;
        uint64_t budgetBytes     = 0;
        uint64_t usageBytes      = 0;
        uint64_t availableBytes  = 0;
        bool     isUnifiedMemory = false;
        uint64_t systemRamBytes  = 0;
    };

    struct FramePerfSnapshot {
        uint64_t frameIndex      = 0;
        float    cpuFrameMs      = 0.0F;
        float    gpuFrameMs      = 0.0F;
        float    animCpuMs       = 0.0F;
        float    particleCpuMs   = 0.0F;
        float    physicsCpuMs    = 0.0F;
        float    renderPrepareMs = 0.0F;
        float    streamingCpuMs  = 0.0F;
    };

    struct ThermalSnapshot {
        ThermalStatus status   = ThermalStatus::NONE;
        float         headroom = 1.0F; // [0, 1], lower means hotter
    };

    class BudgetCoordinator : public Singleton<BudgetCoordinator> {
    public:
        ~BudgetCoordinator() override;

        // Symmetric lifecycle: registers standard pools and single-owner budget.* CVars on Init; cleans up on Shutdown.
        void Init(const BudgetProfile &profile = BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));
        void Shutdown();

        bool IsInitialized() const noexcept;

        void          SetProfile(const BudgetProfile &profile);
        BudgetProfile GetProfile() const;

        // Safe to call from render/coordinator thread while main thread ticks UpdateFrame.
        void UpdateHardwareMemory(const HardwareMemorySnapshot &memory);
        void UpdateFrame(const FramePerfSnapshot &perf, const ThermalSnapshot *thermalOverride = nullptr);

        BudgetQualityDirective GetDirective() const noexcept;

        BudgetPoolId GetVramRootPool() const noexcept { return vramRoot_.load(std::memory_order_acquire); }
        BudgetPoolId GetVramTexturesPool() const noexcept { return vramTextures_.load(std::memory_order_acquire); }
        BudgetPoolId GetVramTransientPool() const noexcept { return vramTransient_.load(std::memory_order_acquire); }
        BudgetPoolId GetVramGeometryPool() const noexcept { return vramGeometry_.load(std::memory_order_acquire); }
        BudgetPoolId GetVramParticlesPool() const noexcept { return vramParticles_.load(std::memory_order_acquire); }
        BudgetPoolId GetVramLightingPool() const noexcept { return vramLighting_.load(std::memory_order_acquire); }

        BudgetPoolId GetRamRootPool() const noexcept { return ramRoot_.load(std::memory_order_acquire); }
        BudgetPoolId GetCpuFrameRootPool() const noexcept { return cpuFrameRoot_.load(std::memory_order_acquire); }
        BudgetPoolId GetAnimTimePool() const noexcept { return cpuAnim_.load(std::memory_order_acquire); }
        BudgetPoolId GetParticleTimePool() const noexcept { return cpuParticles_.load(std::memory_order_acquire); }
        BudgetPoolId GetParticlesCountPool() const noexcept { return countParticles_.load(std::memory_order_acquire); }
        BudgetPoolId GetAnimCountPool() const noexcept { return countAnim_.load(std::memory_order_acquire); }
        BudgetPoolId GetAudioVoicesPool() const noexcept { return countAudioVoices_.load(std::memory_order_acquire); }

    private:
        friend class Singleton<BudgetCoordinator>;
        BudgetCoordinator();

        struct CvarStorage;

        void                RegisterPoolsLocked();
        void                ApplyProfileLimitsLocked();
        void                ApplyVramPartitionLocked();
        void                SyncCvarOverridesLocked();
        BudgetPressureLevel EvaluateThermalPressureLocked(const ThermalSnapshot &thermal) const noexcept;
        BudgetPressureLevel EvaluateCpuPressureLocked(const FramePerfSnapshot &perf) const noexcept;
        BudgetPressureLevel EvaluateVramPressureLocked() const noexcept;
        BudgetPressureLevel StepHysteresisLocked(BudgetPressureLevel current,
                                                 BudgetPressureLevel target,
                                                 uint32_t           &escalateCounter,
                                                 uint32_t           &recoverCounter) const noexcept;
        void                PublishDirectiveLocked();

        mutable std::mutex           mutex_;
        std::atomic<bool>            initialized_{false};
        std::atomic<bool>            cvarDirty_{false};
        BudgetProfile                profile_;
        HardwareMemorySnapshot       hardwareMemory_;
        std::unique_ptr<CvarStorage> cvars_;

        std::atomic<BudgetPoolId> vramRoot_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> vramTextures_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> vramTransient_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> vramGeometry_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> vramParticles_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> vramLighting_{INVALID_BUDGET_POOL};

        std::atomic<BudgetPoolId> ramRoot_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramRenderCache_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramAnimation_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramParticles_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramPhysics_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramWorldStream_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramAudio_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramShaderCache_{INVALID_BUDGET_POOL};

        std::atomic<BudgetPoolId> cpuFrameRoot_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> cpuAnim_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> cpuParticles_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> cpuPhysics_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> cpuRenderPrep_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> cpuStreaming_{INVALID_BUDGET_POOL};

        std::atomic<BudgetPoolId> ioReadBytes_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ioConcurrent_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> gpuUploadBytes_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> gpuUploadCreates_{INVALID_BUDGET_POOL};

        std::atomic<BudgetPoolId> countParticles_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> countAnim_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> countAudioVoices_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> countNavTiles_{INVALID_BUDGET_POOL};

        BudgetPressureLevel vramState_    = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel cpuState_     = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel thermalState_ = BudgetPressureLevel::NOMINAL;
        uint32_t            vramEsc_      = 0;
        uint32_t            vramRec_      = 0;
        uint32_t            cpuEsc_       = 0;
        uint32_t            cpuRec_       = 0;
        uint32_t            thermalEsc_   = 0;
        uint32_t            thermalRec_   = 0;
        float               ewmaCpuRatio_ = 0.0F;
    };

} // namespace sky
