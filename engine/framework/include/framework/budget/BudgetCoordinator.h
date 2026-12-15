//
// Framework-level physical root budget orchestrator (domain-agnostic).
// Owns physical root pools, single-owner root budget.* CVars, hardware memory updates,
// optional name-keyed child pool overrides, and the closed-loop pressure state publisher.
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
#include <string>
#include <string_view>
#include <unordered_map>

namespace sky {

    // Plain POD snapshot forwarded by RHI or platform memory queries without coupling Framework to Aurora.
    struct HardwareMemorySnapshot {
        bool     valid           = false;
        uint64_t budgetBytes     = 0;
        uint64_t usageBytes      = 0;
        uint64_t availableBytes  = 0;
        bool     isUnifiedMemory = false;
        uint64_t systemRamBytes  = 0;
    };

    // Frame-level root timings; individual subsystems report their own TIME_SLICE child pools directly to BudgetRegistry.
    struct FramePerfSnapshot {
        uint64_t frameIndex = 0;
        float    cpuFrameMs = 0.0F;
        float    gpuFrameMs = 0.0F;
    };

    struct ThermalSnapshot {
        ThermalStatus status   = ThermalStatus::NONE;
        float         headroom = 1.0F; // [0, 1], lower means hotter
    };

    class BudgetCoordinator : public Singleton<BudgetCoordinator> {
    public:
        ~BudgetCoordinator() override;

        // Symmetric lifecycle: registers physical root pools and root budget.* CVars on Init; cleans up on Shutdown.
        void Init(const BudgetProfile &profile = BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));
        void Shutdown();

        bool IsInitialized() const noexcept;

        void          SetProfile(const BudgetProfile &profile);
        BudgetProfile GetProfile() const;

        // Extensible name-keyed override for any dynamically registered domain pool (applied immediately or when registered).
        void SetPoolOverride(std::string_view poolName, const BudgetLimits &limits);
        void ClearPoolOverride(std::string_view poolName);

        // Safe to call concurrently from render/coordinator thread while main thread ticks UpdateFrame.
        void UpdateHardwareMemory(const HardwareMemorySnapshot &memory);
        void UpdateFrame(const FramePerfSnapshot &perf, const ThermalSnapshot *thermalOverride = nullptr);

        // Wait-free read forwarded from BudgetRegistry.
        BudgetPressureState GetPressureState() const noexcept;

        // Physical root pool handles for O(1) parent attachment by domain modules.
        BudgetPoolId GetVramRootPool() const noexcept { return vramRoot_.load(std::memory_order_acquire); }
        BudgetPoolId GetRamRootPool() const noexcept { return ramRoot_.load(std::memory_order_acquire); }
        BudgetPoolId GetCpuFrameRootPool() const noexcept { return cpuFrameRoot_.load(std::memory_order_acquire); }
        BudgetPoolId GetIoReadRatePool() const noexcept { return ioReadBytes_.load(std::memory_order_acquire); }
        BudgetPoolId GetIoConcurrencyPool() const noexcept { return ioConcurrent_.load(std::memory_order_acquire); }
        BudgetPoolId GetGpuUploadRatePool() const noexcept { return gpuUploadBytes_.load(std::memory_order_acquire); }
        BudgetPoolId GetGpuCreateRatePool() const noexcept { return gpuUploadCreates_.load(std::memory_order_acquire); }

    private:
        friend class Singleton<BudgetCoordinator>;
        BudgetCoordinator();

        struct CvarStorage;

        void                RegisterRootPoolsLocked();
        void                ApplyRootLimitsLocked();
        void                ApplyVramRootLocked();
        void                ApplyPendingOverridesLocked();
        void                SyncCvarOverridesLocked();
        BudgetPressureLevel EvaluateThermalPressureLocked(const ThermalSnapshot &thermal) const noexcept;
        BudgetPressureLevel EvaluateTimePressureLocked(float ms) const noexcept;
        BudgetPressureLevel EvaluateCapacityPressureLocked(BudgetPoolId id) const noexcept;
        BudgetPressureLevel StepHysteresisLocked(BudgetPressureLevel current,
                                                 BudgetPressureLevel target,
                                                 uint32_t           &escalateCounter,
                                                 uint32_t           &recoverCounter) const noexcept;
        void                PublishPressureStateLocked();

        mutable std::mutex                          mutex_;
        std::atomic<bool>                           initialized_{false};
        std::atomic<bool>                           cvarDirty_{false};
        BudgetProfile                               profile_;
        HardwareMemorySnapshot                      hardwareMemory_;
        std::unique_ptr<CvarStorage>                cvars_;
        std::unordered_map<std::string, BudgetLimits> poolOverrides_;

        std::atomic<BudgetPoolId> vramRoot_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ramRoot_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> cpuFrameRoot_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ioReadBytes_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> ioConcurrent_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> gpuUploadBytes_{INVALID_BUDGET_POOL};
        std::atomic<BudgetPoolId> gpuUploadCreates_{INVALID_BUDGET_POOL};

        BudgetPressureLevel vramState_    = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel ramState_     = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel cpuState_     = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel gpuState_     = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel thermalState_ = BudgetPressureLevel::NOMINAL;
        uint32_t            vramEsc_      = 0;
        uint32_t            vramRec_      = 0;
        uint32_t            ramEsc_       = 0;
        uint32_t            ramRec_       = 0;
        uint32_t            cpuEsc_       = 0;
        uint32_t            cpuRec_       = 0;
        uint32_t            gpuEsc_       = 0;
        uint32_t            gpuRec_       = 0;
        uint32_t            thermalEsc_   = 0;
        uint32_t            thermalRec_   = 0;
    };

} // namespace sky
