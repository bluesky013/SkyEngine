//
// Cross-DLL process-wide hierarchical budget registry.
// Domain modules register/unregister their own child pools under physical roots.
//

#pragma once

#include <core/budget/BudgetTypes.h>
#include <core/environment/Singleton.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky {

    class BudgetRegistry : public Singleton<BudgetRegistry> {
    public:
        BudgetPoolId RegisterPool(std::string_view    name,
                                  BudgetKind          kind,
                                  const BudgetLimits &limits,
                                  BudgetPoolId        parentId = INVALID_BUDGET_POOL);
        // Symmetric teardown for module/plugin unload; releases residual accounting and rebalances siblings.
        bool         UnregisterPool(BudgetPoolId id);
        BudgetPoolId FindPool(std::string_view name) const;
        bool         SetLimits(BudgetPoolId id, const BudgetLimits &limits);

        // Recomputes hardCap/softCap of children marked deriveCapFromParent using parent's current hardCap and weights.
        void RebalanceChildren(BudgetPoolId parentId);

        // Two-phase CAPACITY accounting: safe across IO/render/main threads.
        BudgetReservation TryReserve(BudgetPoolId        id,
                                     uint64_t            amount,
                                     BudgetReservePolicy policy = BudgetReservePolicy::ENFORCED);
        bool              Commit(BudgetReservation &reservation, uint64_t actualAmount);
        bool              Commit(BudgetReservation &reservation);
        void              Cancel(BudgetReservation &reservation);

        // Direct CAPACITY/CONCURRENCY/PER_FRAME_RATE operations.
        bool TryConsume(BudgetPoolId id, uint64_t amount, BudgetReservePolicy policy = BudgetReservePolicy::ENFORCED);
        bool TryAcquire(BudgetPoolId id, uint64_t count = 1);
        void Release(BudgetPoolId id, uint64_t amount);

        // TIME_SLICE reporting: ReportTimeUs sets whole-frame total; AccumulateTimeUs sums parallel worker jobs under shared lock.
        void ReportTimeUs(BudgetPoolId id, uint64_t elapsedUs);
        void AccumulateTimeUs(BudgetPoolId id, uint64_t deltaUs);

        void RecordEviction(BudgetPoolId id, uint64_t count = 1);
        void RecordDeferral(BudgetPoolId id, uint64_t count = 1);

        // Flushes accumulated TIME_SLICE totals, resets PER_FRAME_RATE counters, and smooths EWMA pressure.
        void BeginFrame();

        BudgetReclaimTarget           ComputeReclaimTarget(BudgetPoolId id) const;
        std::optional<BudgetSnapshot> GetSnapshot(BudgetPoolId id) const;
        std::optional<BudgetSnapshot> GetSnapshot(std::string_view name) const;
        std::vector<BudgetSnapshot>   GetAllSnapshots() const;

        // Wait-free, lock-free single-atomic read/write for worker threads.
        void                SetPressureState(const BudgetPressureState &state) noexcept;
        BudgetPressureState GetPressureState() const noexcept;

        void ResetForTesting();

    private:
        friend class Singleton<BudgetRegistry>;
        BudgetRegistry();

        struct PoolState {
            BudgetPoolId              id                  = INVALID_BUDGET_POOL;
            BudgetPoolId              parentId            = INVALID_BUDGET_POOL;
            bool                      active              = false;
            std::string               name;
            BudgetKind                kind                = BudgetKind::CAPACITY;
            BudgetLimits              limits;
            uint64_t                  used                = 0;
            uint64_t                  reserved            = 0;
            std::atomic<uint64_t>     accumulatedUs{0}; // Parallel worker time accumulated under shared_lock.
            uint64_t                  borrowedSlack       = 0;
            uint64_t                  peak                = 0;
            std::atomic<uint64_t>     evictions{0};
            std::atomic<uint64_t>     deferrals{0};
            float                     ewmaPressure        = 0.0F;
            BudgetPressureLevel       level               = BudgetPressureLevel::NOMINAL;
            std::vector<BudgetPoolId> children;
        };

        bool                ValidIdLocked(BudgetPoolId id) const noexcept;
        void                UpdatePoolMetricsLocked(PoolState &pool, bool smoothEwma);
        void                RebalanceChildrenLocked(BudgetPoolId parentId);
        void                PropagateReserveLocked(BudgetPoolId id, uint64_t amount);
        void                PropagateCancelLocked(BudgetPoolId id, uint64_t amount);
        void                PropagateReleaseLocked(BudgetPoolId id, uint64_t amount);
        BudgetSnapshot      MakeSnapshotLocked(const PoolState &pool) const;
        BudgetReclaimTarget ComputeReclaimTargetLocked(const PoolState &pool) const;

        mutable std::shared_mutex                     mutex_;
        // deque keeps element addresses stable across registrations so atomics can be touched under shared_lock.
        std::deque<PoolState>                         pools_;
        std::unordered_map<std::string, BudgetPoolId> nameIndex_;
        uint64_t                                      epoch_ = 1;
        std::atomic<uint64_t>                         packedPressure_{0};
    };

    // RAII guard for two-phase reservations; cancels automatically unless committed.
    class ScopedBudgetReservation {
    public:
        ScopedBudgetReservation() = default;
        ScopedBudgetReservation(BudgetRegistry *registry, BudgetReservation reservation) noexcept
            : registry_(registry), reservation_(reservation)
        {
        }
        ~ScopedBudgetReservation()
        {
            Cancel();
        }

        ScopedBudgetReservation(const ScopedBudgetReservation &)            = delete;
        ScopedBudgetReservation &operator=(const ScopedBudgetReservation &) = delete;

        ScopedBudgetReservation(ScopedBudgetReservation &&other) noexcept
            : registry_(other.registry_), reservation_(other.reservation_)
        {
            other.registry_    = nullptr;
            other.reservation_ = {};
        }

        ScopedBudgetReservation &operator=(ScopedBudgetReservation &&other) noexcept
        {
            if (this != &other) {
                Cancel();
                registry_          = other.registry_;
                reservation_       = other.reservation_;
                other.registry_    = nullptr;
                other.reservation_ = {};
            }
            return *this;
        }

        bool IsValid() const noexcept
        {
            return registry_ != nullptr && reservation_.IsValid();
        }

        uint64_t Amount() const noexcept
        {
            return reservation_.amount;
        }

        bool Commit(uint64_t actualAmount)
        {
            if (!IsValid()) {
                return false;
            }
            return registry_->Commit(reservation_, actualAmount);
        }

        bool Commit()
        {
            return Commit(reservation_.amount);
        }

        void Cancel()
        {
            if (IsValid()) {
                registry_->Cancel(reservation_);
            }
        }

    private:
        BudgetRegistry   *registry_ = nullptr;
        BudgetReservation reservation_;
    };

} // namespace sky
