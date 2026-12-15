#include <core/budget/BudgetRegistry.h>

#include <algorithm>
#include <cmath>
#include <mutex>

namespace sky {
    namespace {
        constexpr float EWMA_ALPHA         = 0.25F;
        constexpr float ELEVATED_THRESHOLD = 0.75F;
        constexpr float HIGH_THRESHOLD     = 0.90F;
        constexpr float CRITICAL_THRESHOLD = 1.05F;

        uint64_t AddSat(uint64_t a, uint64_t b) noexcept
        {
            return b > UINT64_MAX - a ? UINT64_MAX : a + b;
        }

        uint64_t SubSat(uint64_t a, uint64_t b) noexcept
        {
            return a > b ? a - b : 0;
        }

        uint64_t DefaultSoftCap(uint64_t hardCap) noexcept
        {
            if (hardCap == 0) {
                return 0;
            }
            const uint64_t soft = (hardCap / 20u) * 17u; // 85% watermark.
            return soft > 0 ? soft : hardCap;
        }

        BudgetLimits SanitizeLimits(BudgetLimits limits) noexcept
        {
            if (!std::isfinite(limits.weight) || limits.weight < 0.0F) {
                limits.weight = 0.0F;
            }
            if (limits.hardCap > 0 && limits.guaranteedMin > limits.hardCap) {
                limits.guaranteedMin = limits.hardCap;
            }
            if (limits.softCap == 0 && limits.hardCap > 0) {
                limits.softCap = DefaultSoftCap(limits.hardCap);
            }
            if (limits.hardCap > 0 && limits.softCap > limits.hardCap) {
                limits.softCap = limits.hardCap;
            }
            return limits;
        }

        BudgetPressureLevel ClassifyPressure(float ratio) noexcept
        {
            if (ratio >= CRITICAL_THRESHOLD) {
                return BudgetPressureLevel::CRITICAL;
            }
            if (ratio >= HIGH_THRESHOLD) {
                return BudgetPressureLevel::HIGH;
            }
            if (ratio >= ELEVATED_THRESHOLD) {
                return BudgetPressureLevel::ELEVATED;
            }
            return BudgetPressureLevel::NOMINAL;
        }

        bool FitsCap(uint64_t current, uint64_t add, uint64_t cap) noexcept
        {
            if (cap == 0) {
                return true;
            }
            return current <= cap && add <= cap - current;
        }

        uint64_t PackScale10(float value) noexcept
        {
            const float clamped = std::isfinite(value) ? std::clamp(value, 0.0F, 1.0F) : 1.0F;
            return static_cast<uint64_t>(std::lround(clamped * 1000.0F)) & 0x3FFull;
        }

        float UnpackScale10(uint64_t bits) noexcept
        {
            const uint64_t raw = std::min<uint64_t>(bits & 0x3FFull, 1000ull);
            return static_cast<float>(raw) / 1000.0F;
        }

        // 47-bit layout: 6x2-bit levels (0..11) | 3-bit reclaim (12..14) | 2-bit minTier (15..16) | 3x10-bit scales (17..46).
        uint64_t PackPressureState(const BudgetPressureState &s) noexcept
        {
            auto clampLevel = [](BudgetPressureLevel lv) -> uint64_t {
                return static_cast<uint64_t>(lv < BudgetPressureLevel::END ? lv : BudgetPressureLevel::NOMINAL) & 0x3ull;
            };
            const uint64_t reclaim =
                static_cast<uint64_t>(s.vramReclaimAction < BudgetReclaimAction::END ? s.vramReclaimAction : BudgetReclaimAction::NONE) & 0x7ull;
            const uint64_t minTier = static_cast<uint64_t>(std::min<uint8_t>(s.forcedMinDetailTier, 3u)) & 0x3ull;

            uint64_t bits = 0;
            bits |= clampLevel(s.vramPressure) << 0u;
            bits |= clampLevel(s.ramPressure) << 2u;
            bits |= clampLevel(s.cpuPressure) << 4u;
            bits |= clampLevel(s.gpuPressure) << 6u;
            bits |= clampLevel(s.thermalPressure) << 8u;
            bits |= clampLevel(s.overallPressure) << 10u;
            bits |= reclaim << 12u;
            bits |= minTier << 15u;
            bits |= PackScale10(s.vramScale) << 17u;
            bits |= PackScale10(s.ramScale) << 27u;
            bits |= PackScale10(s.computeScale) << 37u;
            return bits;
        }

        BudgetPressureState UnpackPressureState(uint64_t bits) noexcept
        {
            BudgetPressureState s;
            s.vramPressure        = static_cast<BudgetPressureLevel>((bits >> 0u) & 0x3ull);
            s.ramPressure         = static_cast<BudgetPressureLevel>((bits >> 2u) & 0x3ull);
            s.cpuPressure         = static_cast<BudgetPressureLevel>((bits >> 4u) & 0x3ull);
            s.gpuPressure         = static_cast<BudgetPressureLevel>((bits >> 6u) & 0x3ull);
            s.thermalPressure     = static_cast<BudgetPressureLevel>((bits >> 8u) & 0x3ull);
            s.overallPressure     = static_cast<BudgetPressureLevel>((bits >> 10u) & 0x3ull);
            const uint64_t rawRec = (bits >> 12u) & 0x7ull;
            s.vramReclaimAction   = rawRec < static_cast<uint64_t>(BudgetReclaimAction::END) ? static_cast<BudgetReclaimAction>(rawRec)
                                                                                             : BudgetReclaimAction::NONE;
            s.forcedMinDetailTier = static_cast<uint8_t>((bits >> 15u) & 0x3ull);
            s.vramScale           = UnpackScale10(bits >> 17u);
            s.ramScale            = UnpackScale10(bits >> 27u);
            s.computeScale        = UnpackScale10(bits >> 37u);
            return s;
        }
    } // namespace

    BudgetRegistry::BudgetRegistry() : packedPressure_(PackPressureState(BudgetPressureState{}))
    {
    }

    bool BudgetRegistry::ValidIdLocked(BudgetPoolId id) const noexcept
    {
        return id != INVALID_BUDGET_POOL && id < pools_.size() && pools_[id].active;
    }

    void BudgetRegistry::UpdatePoolMetricsLocked(PoolState &pool, bool smoothEwma)
    {
        const uint64_t committed = AddSat(pool.used, pool.reserved);
        pool.peak                = std::max(pool.peak, committed);
        pool.borrowedSlack       = (pool.limits.hardCap > 0 && committed > pool.limits.hardCap) ? (committed - pool.limits.hardCap) : 0;

        const uint64_t denom = pool.limits.softCap > 0 ? pool.limits.softCap : pool.limits.hardCap;
        const float    instant =
            denom > 0 ? static_cast<float>(static_cast<double>(committed) / static_cast<double>(denom)) : 0.0F;
        if (smoothEwma) {
            pool.ewmaPressure = pool.ewmaPressure * (1.0F - EWMA_ALPHA) + instant * EWMA_ALPHA;
        } else {
            pool.ewmaPressure = std::max(pool.ewmaPressure, instant);
            if (committed == 0) {
                pool.ewmaPressure = 0.0F;
            }
        }
        const float effectiveRatio = std::max(instant, pool.ewmaPressure);
        pool.level                 = ClassifyPressure(effectiveRatio);
    }

    void BudgetRegistry::RebalanceChildrenLocked(BudgetPoolId parentId)
    {
        if (!ValidIdLocked(parentId)) {
            return;
        }
        const auto    &parent    = pools_[parentId];
        const uint64_t parentCap = parent.limits.hardCap;
        if (parentCap == 0) {
            return;
        }

        uint64_t                  fixedSum  = 0;
        double                    weightSum = 0.0;
        std::vector<BudgetPoolId> derived;
        derived.reserve(parent.children.size());

        for (const BudgetPoolId cid : parent.children) {
            if (!ValidIdLocked(cid)) {
                continue;
            }
            const auto &child = pools_[cid];
            if (child.limits.deriveCapFromParent && child.limits.weight > 0.0F) {
                weightSum += static_cast<double>(child.limits.weight);
                derived.push_back(cid);
            } else {
                fixedSum = AddSat(fixedSum, child.limits.hardCap);
            }
        }

        if (derived.empty() || weightSum <= 0.0) {
            return;
        }

        const uint64_t distributable = parentCap > fixedSum ? (parentCap - fixedSum) : 0;
        for (const BudgetPoolId cid : derived) {
            auto          &child = pools_[cid];
            const uint64_t share =
                static_cast<uint64_t>(static_cast<double>(distributable) * (static_cast<double>(child.limits.weight) / weightSum));
            const uint64_t boundedFloor = std::min(child.limits.guaranteedMin, parentCap);
            child.limits.hardCap        = std::max(share, boundedFloor);
            child.limits.softCap        = DefaultSoftCap(child.limits.hardCap);
            UpdatePoolMetricsLocked(child, false);
            RebalanceChildrenLocked(cid);
        }
    }

    BudgetPoolId BudgetRegistry::RegisterPool(std::string_view    name,
                                              BudgetKind          kind,
                                              const BudgetLimits &limits,
                                              BudgetPoolId        parentId)
    {
        if (name.empty() || static_cast<uint8_t>(kind) >= static_cast<uint8_t>(BudgetKind::END)) {
            return INVALID_BUDGET_POOL;
        }
        std::unique_lock lock(mutex_);
        if (parentId != INVALID_BUDGET_POOL) {
            if (!ValidIdLocked(parentId) || pools_[parentId].kind != kind) {
                return INVALID_BUDGET_POOL;
            }
        }
        const std::string key(name);
        if (const auto found = nameIndex_.find(key); found != nameIndex_.end()) {
            auto &existing = pools_[found->second];
            if (existing.kind != kind) {
                return INVALID_BUDGET_POOL;
            }
            if (parentId != INVALID_BUDGET_POOL && existing.parentId != parentId) {
                return INVALID_BUDGET_POOL;
            }
            existing.limits = SanitizeLimits(limits);
            UpdatePoolMetricsLocked(existing, false);
            if (existing.parentId != INVALID_BUDGET_POOL) {
                RebalanceChildrenLocked(existing.parentId);
            }
            RebalanceChildrenLocked(existing.id);
            return existing.id;
        }

        const auto id = static_cast<BudgetPoolId>(pools_.size());
        auto      &pool = pools_.emplace_back();
        pool.id       = id;
        pool.parentId = parentId;
        pool.active   = true;
        pool.name     = key;
        pool.kind     = kind;
        pool.limits   = SanitizeLimits(limits);
        nameIndex_.emplace(key, id);
        if (parentId != INVALID_BUDGET_POOL) {
            pools_[parentId].children.push_back(id);
            RebalanceChildrenLocked(parentId);
        }
        return id;
    }

    bool BudgetRegistry::UnregisterPool(BudgetPoolId id)
    {
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return false;
        }
        auto &pool = pools_[id];
        if (!pool.children.empty()) {
            // Detach active children from this pool before deactivation so parent links never dangle.
            for (const BudgetPoolId cid : pool.children) {
                if (ValidIdLocked(cid)) {
                    pools_[cid].parentId = INVALID_BUDGET_POOL;
                }
            }
            pool.children.clear();
        }
        const BudgetPoolId parentId = pool.parentId;
        const uint64_t     oldUsed  = pool.used;
        const uint64_t     oldRes   = pool.reserved;

        nameIndex_.erase(pool.name);
        pool.active = false;
        pool.used   = 0;
        pool.reserved = 0;
        pool.accumulatedUs.store(0, std::memory_order_relaxed);
        pool.borrowedSlack = 0;

        if (ValidIdLocked(parentId)) {
            auto &siblings = pools_[parentId].children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), id), siblings.end());
            if (oldUsed > 0) {
                PropagateReleaseLocked(parentId, oldUsed);
            }
            if (oldRes > 0) {
                PropagateCancelLocked(parentId, oldRes);
            }
            RebalanceChildrenLocked(parentId);
        }
        return true;
    }

    BudgetPoolId BudgetRegistry::FindPool(std::string_view name) const
    {
        std::shared_lock lock(mutex_);
        const auto       found = nameIndex_.find(std::string(name));
        return found != nameIndex_.end() ? found->second : INVALID_BUDGET_POOL;
    }

    bool BudgetRegistry::SetLimits(BudgetPoolId id, const BudgetLimits &limits)
    {
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return false;
        }
        pools_[id].limits = SanitizeLimits(limits);
        UpdatePoolMetricsLocked(pools_[id], false);
        RebalanceChildrenLocked(id);
        if (pools_[id].parentId != INVALID_BUDGET_POOL) {
            RebalanceChildrenLocked(pools_[id].parentId);
        }
        return true;
    }

    void BudgetRegistry::RebalanceChildren(BudgetPoolId parentId)
    {
        std::unique_lock lock(mutex_);
        RebalanceChildrenLocked(parentId);
    }

    void BudgetRegistry::PropagateReserveLocked(BudgetPoolId id, uint64_t amount)
    {
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            auto &node    = pools_[cur];
            node.reserved = AddSat(node.reserved, amount);
            UpdatePoolMetricsLocked(node, false);
        }
    }

    void BudgetRegistry::PropagateCancelLocked(BudgetPoolId id, uint64_t amount)
    {
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            auto &node    = pools_[cur];
            node.reserved = SubSat(node.reserved, amount);
            UpdatePoolMetricsLocked(node, false);
        }
    }

    void BudgetRegistry::PropagateReleaseLocked(BudgetPoolId id, uint64_t amount)
    {
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            auto &node = pools_[cur];
            node.used  = SubSat(node.used, amount);
            UpdatePoolMetricsLocked(node, false);
        }
    }

    BudgetReservation BudgetRegistry::TryReserve(BudgetPoolId id, uint64_t amount, BudgetReservePolicy policy)
    {
        if (static_cast<uint8_t>(policy) >= static_cast<uint8_t>(BudgetReservePolicy::END)) {
            return {};
        }
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id) || pools_[id].kind != BudgetKind::CAPACITY) {
            return {};
        }
        if (amount == 0) {
            return BudgetReservation{id, 0, epoch_, true};
        }

        auto          &pool      = pools_[id];
        const uint64_t committed = AddSat(pool.used, pool.reserved);
        if (amount > UINT64_MAX - committed) {
            pool.deferrals.fetch_add(1u, std::memory_order_relaxed);
            return {};
        }

        if (policy == BudgetReservePolicy::ENFORCED) {
            const bool fitsOwnCap       = FitsCap(committed, amount, pool.limits.hardCap);
            bool       hasBoundedParent = false;
            for (BudgetPoolId anc = pool.parentId; ValidIdLocked(anc); anc = pools_[anc].parentId) {
                const auto    &parent          = pools_[anc];
                const uint64_t parentCommitted = AddSat(parent.used, parent.reserved);
                if (parent.limits.hardCap > 0) {
                    hasBoundedParent = true;
                    if (!FitsCap(parentCommitted, amount, parent.limits.hardCap)) {
                        pool.deferrals.fetch_add(1u, std::memory_order_relaxed);
                        return {};
                    }
                }
            }
            if (!fitsOwnCap && (!pool.limits.canBorrowSlack || !hasBoundedParent)) {
                pool.deferrals.fetch_add(1u, std::memory_order_relaxed);
                return {};
            }
        }

        PropagateReserveLocked(id, amount);
        return BudgetReservation{id, amount, epoch_, true};
    }

    bool BudgetRegistry::Commit(BudgetReservation &reservation, uint64_t actualAmount)
    {
        std::unique_lock lock(mutex_);
        if (!reservation.IsValid() || reservation.epoch != epoch_ || !ValidIdLocked(reservation.poolId)) {
            reservation = {};
            return false;
        }
        const BudgetPoolId id       = reservation.poolId;
        const uint64_t     reserved = reservation.amount;
        if (pools_[id].kind != BudgetKind::CAPACITY) {
            reservation = {};
            return false;
        }
        // Truthfully record actualAmount even if it exceeds reserved; elevated pressure will drive reclaim on next tick.
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            auto &node    = pools_[cur];
            node.reserved = SubSat(node.reserved, reserved);
            node.used     = AddSat(node.used, actualAmount);
            UpdatePoolMetricsLocked(node, false);
        }
        reservation = {};
        return true;
    }

    bool BudgetRegistry::Commit(BudgetReservation &reservation)
    {
        return Commit(reservation, reservation.amount);
    }

    void BudgetRegistry::Cancel(BudgetReservation &reservation)
    {
        std::unique_lock lock(mutex_);
        if (!reservation.IsValid() || reservation.epoch != epoch_ || !ValidIdLocked(reservation.poolId)) {
            reservation = {};
            return;
        }
        PropagateCancelLocked(reservation.poolId, reservation.amount);
        reservation = {};
    }

    bool BudgetRegistry::TryConsume(BudgetPoolId id, uint64_t amount, BudgetReservePolicy policy)
    {
        if (static_cast<uint8_t>(policy) >= static_cast<uint8_t>(BudgetReservePolicy::END)) {
            return false;
        }
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return false;
        }
        auto &pool = pools_[id];
        if (pool.kind != BudgetKind::PER_FRAME_RATE && pool.kind != BudgetKind::CAPACITY) {
            return false;
        }
        if (amount == 0) {
            return true;
        }

        if (policy == BudgetReservePolicy::ENFORCED) {
            const uint64_t committed        = AddSat(pool.used, pool.reserved);
            const bool     fitsOwnCap       = FitsCap(committed, amount, pool.limits.hardCap);
            bool           hasBoundedParent = false;
            for (BudgetPoolId anc = pool.parentId; ValidIdLocked(anc); anc = pools_[anc].parentId) {
                const auto    &parent          = pools_[anc];
                const uint64_t parentCommitted = AddSat(parent.used, parent.reserved);
                if (parent.limits.hardCap > 0) {
                    hasBoundedParent = true;
                    if (!FitsCap(parentCommitted, amount, parent.limits.hardCap)) {
                        pool.deferrals.fetch_add(1u, std::memory_order_relaxed);
                        return false;
                    }
                }
            }
            if (!fitsOwnCap && (!pool.limits.canBorrowSlack || !hasBoundedParent)) {
                pool.deferrals.fetch_add(1u, std::memory_order_relaxed);
                return false;
            }
        }

        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            auto &node = pools_[cur];
            node.used  = AddSat(node.used, amount);
            UpdatePoolMetricsLocked(node, false);
        }
        return true;
    }

    bool BudgetRegistry::TryAcquire(BudgetPoolId id, uint64_t count)
    {
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id) || pools_[id].kind != BudgetKind::CONCURRENCY) {
            return false;
        }
        if (count == 0) {
            return true;
        }
        auto &pool = pools_[id];
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            const auto &node = pools_[cur];
            if (!FitsCap(node.used, count, node.limits.hardCap)) {
                pool.deferrals.fetch_add(1u, std::memory_order_relaxed);
                return false;
            }
        }
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            auto &node = pools_[cur];
            node.used  = AddSat(node.used, count);
            UpdatePoolMetricsLocked(node, false);
        }
        return true;
    }

    void BudgetRegistry::Release(BudgetPoolId id, uint64_t amount)
    {
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id) || amount == 0) {
            return;
        }
        const auto kind = pools_[id].kind;
        if (kind != BudgetKind::CAPACITY && kind != BudgetKind::CONCURRENCY) {
            return;
        }
        PropagateReleaseLocked(id, amount);
    }

    void BudgetRegistry::ReportTimeUs(BudgetPoolId id, uint64_t elapsedUs)
    {
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id) || pools_[id].kind != BudgetKind::TIME_SLICE) {
            return;
        }
        auto &pool = pools_[id];
        pool.used  = elapsedUs;
        pool.accumulatedUs.store(0, std::memory_order_relaxed);
        UpdatePoolMetricsLocked(pool, true);
    }

    void BudgetRegistry::AccumulateTimeUs(BudgetPoolId id, uint64_t deltaUs)
    {
        if (deltaUs == 0) {
            return;
        }
        // Shared lock + atomic fetch_add allows parallel worker jobs to accumulate concurrently without write-lock serialization.
        std::shared_lock lock(mutex_);
        if (!ValidIdLocked(id) || pools_[id].kind != BudgetKind::TIME_SLICE) {
            return;
        }
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            pools_[cur].accumulatedUs.fetch_add(deltaUs, std::memory_order_relaxed);
        }
    }

    void BudgetRegistry::RecordEviction(BudgetPoolId id, uint64_t count)
    {
        if (count == 0) {
            return;
        }
        std::shared_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return;
        }
        pools_[id].evictions.fetch_add(count, std::memory_order_relaxed);
    }

    void BudgetRegistry::RecordDeferral(BudgetPoolId id, uint64_t count)
    {
        if (count == 0) {
            return;
        }
        std::shared_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return;
        }
        pools_[id].deferrals.fetch_add(count, std::memory_order_relaxed);
    }

    void BudgetRegistry::BeginFrame()
    {
        std::unique_lock lock(mutex_);
        for (auto &pool : pools_) {
            if (!pool.active) {
                continue;
            }
            if (pool.kind == BudgetKind::PER_FRAME_RATE) {
                UpdatePoolMetricsLocked(pool, true);
                pool.used     = 0;
                pool.reserved = 0;
            } else if (pool.kind == BudgetKind::TIME_SLICE) {
                const uint64_t acc = pool.accumulatedUs.exchange(0, std::memory_order_relaxed);
                if (acc > 0) {
                    pool.used = acc;
                    UpdatePoolMetricsLocked(pool, true);
                }
            } else if (pool.kind == BudgetKind::CAPACITY || pool.kind == BudgetKind::CONCURRENCY) {
                UpdatePoolMetricsLocked(pool, true);
            }
        }
    }

    BudgetReclaimTarget BudgetRegistry::ComputeReclaimTargetLocked(const PoolState &pool) const
    {
        if (pool.kind != BudgetKind::CAPACITY) {
            return {};
        }
        const uint64_t committed = AddSat(pool.used, pool.reserved);
        uint64_t       reclaim   = 0;
        auto           action    = BudgetReclaimAction::NONE;

        if (pool.limits.hardCap > 0 && committed > pool.limits.hardCap && !pool.limits.canBorrowSlack) {
            reclaim = committed - pool.limits.hardCap;
            action  = BudgetReclaimAction::EVICT_UNNEEDED;
        }

        if (ValidIdLocked(pool.parentId)) {
            const auto    &parent           = pools_[pool.parentId];
            const uint64_t parentCommitted  = AddSat(parent.used, parent.reserved);
            uint64_t       siblingShortfall = 0;
            std::vector<const PoolState *> activeChildren;
            activeChildren.reserve(parent.children.size());

            for (const BudgetPoolId childId : parent.children) {
                if (!ValidIdLocked(childId)) {
                    continue;
                }
                const auto &child = pools_[childId];
                activeChildren.push_back(&child);
                const uint64_t childComm = AddSat(child.used, child.reserved);
                if (child.limits.guaranteedMin > childComm) {
                    siblingShortfall = AddSat(siblingShortfall, child.limits.guaranteedMin - childComm);
                }
            }

            const uint64_t parentSoft = parent.limits.softCap > 0 ? parent.limits.softCap : parent.limits.hardCap;
            const uint64_t parentHard = parent.limits.hardCap;
            uint64_t       parentNeed = 0;
            if (parentSoft > 0 && parentCommitted > parentSoft) {
                parentNeed = std::max(parentNeed, parentCommitted - parentSoft);
            }
            if (parentHard > 0 && AddSat(parentCommitted, siblingShortfall) > parentHard) {
                parentNeed = std::max(parentNeed, AddSat(parentCommitted, siblingShortfall) - parentHard);
            }

            if (parentNeed > 0) {
                auto byPriority = [](const PoolState *a, const PoolState *b) {
                    if (a->limits.reclaimPriority != b->limits.reclaimPriority) {
                        return a->limits.reclaimPriority < b->limits.reclaimPriority;
                    }
                    if (a->borrowedSlack != b->borrowedSlack) {
                        return a->borrowedSlack > b->borrowedSlack;
                    }
                    return a->id < b->id;
                };
                std::sort(activeChildren.begin(), activeChildren.end(), byPriority);

                // Stage 1: return borrowed slack in ascending reclaimPriority order (e.g. textures before geometry).
                uint64_t remainingNeed = parentNeed;
                uint64_t myReclaim     = 0;
                for (const PoolState *child : activeChildren) {
                    if (child->borrowedSlack == 0) {
                        continue;
                    }
                    const uint64_t take = std::min(child->borrowedSlack, remainingNeed);
                    remainingNeed -= take;
                    if (child->id == pool.id) {
                        myReclaim = AddSat(myReclaim, take);
                    }
                    if (remainingNeed == 0) {
                        break;
                    }
                }

                // Stage 2: if parent is HIGH/CRITICAL and returning all borrowed slack is still insufficient (e.g. sudden VRAM shrink),
                // distribute remaining excess across children above their guaranteedMin in ascending reclaimPriority order.
                if (remainingNeed > 0 && parent.level >= BudgetPressureLevel::HIGH) {
                    for (const PoolState *child : activeChildren) {
                        const uint64_t childComm = AddSat(child->used, child->reserved);
                        const uint64_t postSlack = SubSat(childComm, child->borrowedSlack);
                        const uint64_t reducible = SubSat(postSlack, child->limits.guaranteedMin);
                        if (reducible == 0) {
                            continue;
                        }
                        const uint64_t take = std::min(reducible, remainingNeed);
                        remainingNeed -= take;
                        if (child->id == pool.id) {
                            myReclaim = AddSat(myReclaim, take);
                        }
                        if (remainingNeed == 0) {
                            break;
                        }
                    }
                }

                if (myReclaim > 0) {
                    reclaim = std::max(reclaim, myReclaim);
                    if (parent.level == BudgetPressureLevel::CRITICAL) {
                        action = std::max(action, BudgetReclaimAction::EMERGENCY_SHED);
                    } else if (parent.level == BudgetPressureLevel::HIGH) {
                        action = std::max(action, BudgetReclaimAction::STEP_DOWN_QUALITY);
                    } else {
                        action = std::max(action, BudgetReclaimAction::TRIM_SLACK);
                    }
                }
            }
        }

        if (!pool.limits.canBorrowSlack && pool.limits.softCap > 0 && committed > pool.limits.softCap && committed > pool.limits.guaranteedMin) {
            const uint64_t softExcess = committed - std::max(pool.limits.softCap, pool.limits.guaranteedMin);
            if (softExcess > reclaim) {
                reclaim = softExcess;
            }
            if (pool.level == BudgetPressureLevel::CRITICAL) {
                action = std::max(action, BudgetReclaimAction::EMERGENCY_SHED);
            } else if (action == BudgetReclaimAction::NONE) {
                action = BudgetReclaimAction::STEP_DOWN_QUALITY;
            }
        }

        return {reclaim, action};
    }

    BudgetReclaimTarget BudgetRegistry::ComputeReclaimTarget(BudgetPoolId id) const
    {
        std::shared_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return {};
        }
        return ComputeReclaimTargetLocked(pools_[id]);
    }

    BudgetSnapshot BudgetRegistry::MakeSnapshotLocked(const PoolState &pool) const
    {
        BudgetSnapshot snap;
        snap.id                  = pool.id;
        snap.parentId            = pool.parentId;
        snap.name                = pool.name;
        snap.kind                = pool.kind;
        snap.used                = pool.used;
        snap.reserved            = pool.reserved;
        snap.guaranteedMin       = pool.limits.guaranteedMin;
        snap.softCap             = pool.limits.softCap;
        snap.hardCap             = pool.limits.hardCap;
        snap.borrowedSlack       = pool.borrowedSlack;
        snap.peak                = pool.peak;
        snap.evictions           = pool.evictions.load(std::memory_order_relaxed);
        snap.deferrals           = pool.deferrals.load(std::memory_order_relaxed);
        snap.ewmaPressure        = pool.ewmaPressure;
        snap.reclaimPriority     = pool.limits.reclaimPriority;
        snap.deriveCapFromParent = pool.limits.deriveCapFromParent;
        snap.level               = pool.level;
        return snap;
    }

    std::optional<BudgetSnapshot> BudgetRegistry::GetSnapshot(BudgetPoolId id) const
    {
        std::shared_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return std::nullopt;
        }
        return MakeSnapshotLocked(pools_[id]);
    }

    std::optional<BudgetSnapshot> BudgetRegistry::GetSnapshot(std::string_view name) const
    {
        std::shared_lock lock(mutex_);
        const auto       found = nameIndex_.find(std::string(name));
        if (found == nameIndex_.end() || !ValidIdLocked(found->second)) {
            return std::nullopt;
        }
        return MakeSnapshotLocked(pools_[found->second]);
    }

    std::vector<BudgetSnapshot> BudgetRegistry::GetAllSnapshots() const
    {
        std::shared_lock            lock(mutex_);
        std::vector<BudgetSnapshot> result;
        result.reserve(pools_.size());
        for (const auto &pool : pools_) {
            if (pool.active) {
                result.push_back(MakeSnapshotLocked(pool));
            }
        }
        return result;
    }

    void BudgetRegistry::SetPressureState(const BudgetPressureState &state) noexcept
    {
        packedPressure_.store(PackPressureState(state), std::memory_order_release);
    }

    BudgetPressureState BudgetRegistry::GetPressureState() const noexcept
    {
        return UnpackPressureState(packedPressure_.load(std::memory_order_acquire));
    }

    void BudgetRegistry::ResetForTesting()
    {
        std::unique_lock lock(mutex_);
        ++epoch_;
        pools_.clear();
        nameIndex_.clear();
        packedPressure_.store(PackPressureState(BudgetPressureState{}), std::memory_order_release);
    }

} // namespace sky
