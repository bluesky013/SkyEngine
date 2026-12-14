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

        BudgetLimits SanitizeLimits(BudgetLimits limits) noexcept
        {
            if (!std::isfinite(limits.weight) || limits.weight < 0.0F) {
                limits.weight = 0.0F;
            }
            if (limits.hardCap > 0 && limits.guaranteedMin > limits.hardCap) {
                limits.guaranteedMin = limits.hardCap;
            }
            if (limits.softCap == 0 && limits.hardCap > 0) {
                limits.softCap = (limits.hardCap / 20u) * 17u; // Default 85% soft watermark.
                if (limits.softCap == 0) {
                    limits.softCap = limits.hardCap;
                }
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
    } // namespace

    bool BudgetRegistry::ValidIdLocked(BudgetPoolId id) const noexcept
    {
        return id != INVALID_BUDGET_POOL && id < pools_.size();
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
            return existing.id;
        }

        const auto id = static_cast<BudgetPoolId>(pools_.size());
        PoolState  pool;
        pool.id       = id;
        pool.parentId = parentId;
        pool.name     = key;
        pool.kind     = kind;
        pool.limits   = SanitizeLimits(limits);
        pools_.push_back(std::move(pool));
        nameIndex_.emplace(key, id);
        if (parentId != INVALID_BUDGET_POOL) {
            pools_[parentId].children.push_back(id);
        }
        return id;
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
        return true;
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
            ++pool.deferrals;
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
                        ++pool.deferrals;
                        return {};
                    }
                }
            }
            if (!fitsOwnCap && (!pool.limits.canBorrowSlack || !hasBoundedParent)) {
                ++pool.deferrals;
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
                        ++pool.deferrals;
                        return false;
                    }
                }
            }
            if (!fitsOwnCap && (!pool.limits.canBorrowSlack || !hasBoundedParent)) {
                ++pool.deferrals;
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
                ++pool.deferrals;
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
        auto &pool         = pools_[id];
        pool.used          = elapsedUs;
        pool.accumulatedUs = 0;
        UpdatePoolMetricsLocked(pool, true);
    }

    void BudgetRegistry::AccumulateTimeUs(BudgetPoolId id, uint64_t deltaUs)
    {
        if (deltaUs == 0) {
            return;
        }
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id) || pools_[id].kind != BudgetKind::TIME_SLICE) {
            return;
        }
        for (BudgetPoolId cur = id; ValidIdLocked(cur); cur = pools_[cur].parentId) {
            pools_[cur].accumulatedUs = AddSat(pools_[cur].accumulatedUs, deltaUs);
        }
    }

    void BudgetRegistry::RecordEviction(BudgetPoolId id, uint64_t count)
    {
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return;
        }
        pools_[id].evictions = AddSat(pools_[id].evictions, count);
    }

    void BudgetRegistry::RecordDeferral(BudgetPoolId id, uint64_t count)
    {
        std::unique_lock lock(mutex_);
        if (!ValidIdLocked(id)) {
            return;
        }
        pools_[id].deferrals = AddSat(pools_[id].deferrals, count);
    }

    void BudgetRegistry::BeginFrame()
    {
        std::unique_lock lock(mutex_);
        for (auto &pool : pools_) {
            if (pool.kind == BudgetKind::PER_FRAME_RATE) {
                UpdatePoolMetricsLocked(pool, true);
                pool.used     = 0;
                pool.reserved = 0;
            } else if (pool.kind == BudgetKind::TIME_SLICE) {
                if (pool.accumulatedUs > 0) {
                    pool.used          = pool.accumulatedUs;
                    pool.accumulatedUs = 0;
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

        // Priority-ordered slack reclaim: lower reclaimPriority buckets (e.g. textures) return slack before higher ones (e.g. geometry).
        if (pool.borrowedSlack > 0 && ValidIdLocked(pool.parentId)) {
            const auto    &parent           = pools_[pool.parentId];
            const uint64_t parentCommitted  = AddSat(parent.used, parent.reserved);
            uint64_t       siblingShortfall = 0;
            std::vector<const PoolState *> borrowers;
            borrowers.reserve(parent.children.size());

            for (const BudgetPoolId childId : parent.children) {
                if (!ValidIdLocked(childId)) {
                    continue;
                }
                const auto &child = pools_[childId];
                if (child.borrowedSlack > 0) {
                    borrowers.push_back(&child);
                }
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
                std::sort(borrowers.begin(), borrowers.end(), [](const PoolState *a, const PoolState *b) {
                    if (a->limits.reclaimPriority != b->limits.reclaimPriority) {
                        return a->limits.reclaimPriority < b->limits.reclaimPriority;
                    }
                    if (a->borrowedSlack != b->borrowedSlack) {
                        return a->borrowedSlack > b->borrowedSlack;
                    }
                    return a->id < b->id;
                });

                uint64_t remainingNeed = parentNeed;
                uint64_t myReclaim     = 0;
                for (const PoolState *borrower : borrowers) {
                    const uint64_t take = std::min(borrower->borrowedSlack, remainingNeed);
                    remainingNeed -= take;
                    if (borrower->id == pool.id) {
                        myReclaim = take;
                        break;
                    }
                    if (remainingNeed == 0) {
                        break;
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

        // Only trigger own-softCap reclaim for non-borrowing pools (or borrowers whose parent is not actively shielding them).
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
        snap.id              = pool.id;
        snap.parentId        = pool.parentId;
        snap.name            = pool.name;
        snap.kind            = pool.kind;
        snap.used            = pool.used;
        snap.reserved        = pool.reserved;
        snap.guaranteedMin   = pool.limits.guaranteedMin;
        snap.softCap         = pool.limits.softCap;
        snap.hardCap         = pool.limits.hardCap;
        snap.borrowedSlack   = pool.borrowedSlack;
        snap.peak            = pool.peak;
        snap.evictions       = pool.evictions;
        snap.deferrals       = pool.deferrals;
        snap.ewmaPressure    = pool.ewmaPressure;
        snap.reclaimPriority = pool.limits.reclaimPriority;
        snap.level           = pool.level;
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
        if (found == nameIndex_.end()) {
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
            result.push_back(MakeSnapshotLocked(pool));
        }
        return result;
    }

    void BudgetRegistry::SetDirective(const BudgetQualityDirective &directive)
    {
        std::unique_lock lock(mutex_);
        const uint64_t   seq = directiveSeq_.load(std::memory_order_relaxed);
        directiveSeq_.store(seq + 1u, std::memory_order_release); // Odd = writer active.
        directive_ = directive;
        directiveSeq_.store(seq + 2u, std::memory_order_release); // Even = consistent snapshot.
    }

    BudgetQualityDirective BudgetRegistry::GetDirective() const noexcept
    {
        for (;;) {
            const uint64_t begin = directiveSeq_.load(std::memory_order_acquire);
            if ((begin & 1u) != 0u) {
                continue;
            }
            const BudgetQualityDirective copy = directive_;
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t end = directiveSeq_.load(std::memory_order_relaxed);
            if (begin == end) {
                return copy;
            }
        }
    }

    void BudgetRegistry::ResetForTesting()
    {
        std::unique_lock lock(mutex_);
        ++epoch_;
        pools_.clear();
        nameIndex_.clear();
        const uint64_t seq = directiveSeq_.load(std::memory_order_relaxed);
        directiveSeq_.store(seq + 1u, std::memory_order_release);
        directive_ = {};
        directiveSeq_.store(seq + 2u, std::memory_order_release);
    }

} // namespace sky
