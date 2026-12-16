#include <aurora/renderer/streaming/WholeTextureResidencyBackend.h>

#include <core/budget/BudgetRegistry.h>

#include <utility>
#include <variant>

namespace sky::aurora {
    namespace {
        struct ReadJob {
            std::tuple<Uuid, uint64_t, uint64_t, uint64_t>                                              id;
            RenderResourceKey                                                                           key;
            std::function<std::variant<RendererError, RenderResourcePayload>(ResidencyLevel, uint64_t)> read;
            uint32_t                                                                                    residentMip = 0;
            uint64_t                                                                                    revision    = 0;
        };

        RenderResourceKey MakeKey(const RenderResourceKey &base, ResidencyLevel level)
        {
            auto key      = base;
            key.residency = level;
            return key;
        }
    } // namespace

    WholeTextureResidencyBackend::WholeTextureResidencyBackend(TextureStreamingConfig config, IStreamingReadScheduler *scheduler)
        : config_(std::move(config)), scheduler_(scheduler)
    {
    }

    WholeTextureResidencyBackend::~WholeTextureResidencyBackend()
    {
        std::vector<BudgetReservation> toCancel;
        uint64_t                       toRelease = 0;
        BudgetPoolId                   poolId    = INVALID_BUDGET_POOL;
        {
            std::unique_lock lock(mutex_);
            inflight_.wait(lock, [this] { return outstanding_ == 0; });
            poolId = budgetPool_;
            for (auto &[k, p] : pending_) {
                (void)k;
                if (p.reservation.IsValid()) {
                    toCancel.push_back(p.reservation);
                }
            }
            for (auto &c : completed_) {
                if (c.reservation.IsValid()) {
                    toCancel.push_back(c.reservation);
                }
            }
            for (auto &[k, u] : uploading_) {
                (void)k;
                if (u.reservation.IsValid()) {
                    toCancel.push_back(u.reservation);
                }
            }
            for (const auto &[id, levels] : resident_) {
                (void)id;
                for (const auto &[lv, res] : levels) {
                    (void)lv;
                    toRelease += res.bytes;
                }
            }
            for (const auto &[k, res] : retiring_) {
                (void)k;
                toRelease += res.bytes;
            }
            pending_.clear();
            completed_.clear();
            uploading_.clear();
            resident_.clear();
            retiring_.clear();
            releases_.clear();
        }
        auto *reg = BudgetRegistry::Get();
        for (auto &res : toCancel) {
            reg->Cancel(res);
        }
        if (poolId != INVALID_BUDGET_POOL && toRelease > 0) {
            reg->Release(poolId, toRelease);
        }
    }

    WholeTextureResidencyBackend::Id WholeTextureResidencyBackend::MakeId(const RenderResourceKey &key)
    {
        return {key.product, key.revision, key.usageVariant, key.deviceEpoch};
    }

    void WholeTextureResidencyBackend::SetBudgetPool(BudgetPoolId poolId)
    {
        std::lock_guard lock(mutex_);
        budgetPool_ = poolId;
    }

    void WholeTextureResidencyBackend::SetRequireAdoptConfirmation(bool requireConfirm)
    {
        std::lock_guard lock(mutex_);
        requireAdoptConfirm_ = requireConfirm;
    }

    void WholeTextureResidencyBackend::SetSources(std::span<const StreamingTextureSource> sources)
    {
        std::lock_guard lock(mutex_);
        for (const auto &source : sources) {
            // Replace older revisions of the same base texture without wiping sibling scenes' sources.
            std::erase_if(sources_, [&](const auto &entry) {
                const auto &[product, rev, usage, epoch] = entry.first;
                return product == source.key.product && usage == source.key.usageVariant && epoch == source.key.deviceEpoch &&
                       rev != source.key.revision;
            });
            sources_[MakeId(source.key)] = source;
        }
    }

    void WholeTextureResidencyBackend::ClearSources()
    {
        std::lock_guard lock(mutex_);
        sources_.clear();
    }

    size_t WholeTextureResidencyBackend::SourceCount() const
    {
        std::lock_guard lock(mutex_);
        return sources_.size();
    }

    bool WholeTextureResidencyBackend::HasSource(const RenderResourceKey &key) const
    {
        std::lock_guard lock(mutex_);
        return sources_.find(MakeId(key)) != sources_.end();
    }

    void WholeTextureResidencyBackend::GetRegisteredSources(std::vector<StreamingTextureSource> &out) const
    {
        std::lock_guard lock(mutex_);
        out.clear();
        out.reserve(sources_.size());
        for (const auto &[id, src] : sources_) {
            (void)id;
            StreamingTextureSource copy;
            copy.texture        = src.texture;
            copy.key            = src.key;
            copy.width          = src.width;
            copy.height         = src.height;
            copy.mipLevels      = src.mipLevels;
            copy.fallbackMip    = src.fallbackMip;
            copy.fullBytes      = src.fullBytes;
            copy.fallbackBytes  = src.fallbackBytes;
            copy.priorityWeight = src.priorityWeight;
            copy.mipBias        = src.mipBias;
            copy.alwaysResident = src.alwaysResident;
            out.push_back(std::move(copy));
        }
    }

    bool WholeTextureResidencyBackend::Request(const ResidencyRequest &request)
    {
        auto     job           = std::make_shared<ReadJob>();
        job->id                = MakeId(request.key);
        job->key               = request.key;
        uint64_t expectedBytes = 0;
        bool     exempt        = false;
        BudgetPoolId poolId    = INVALID_BUDGET_POOL;

        {
            std::lock_guard lock(mutex_);
            const auto      found = sources_.find(job->id);
            if (found == sources_.end() || !found->second.read) {
                return false;
            }
            const auto pendingKey = std::pair{job->id, job->key.residency};
            if (retiring_.find(pendingKey) != retiring_.end()) {
                // Defer re-request until ResourceCatalog prunes the retiring GPU backing and confirms retirement.
                return false;
            }
            if (pending_.find(pendingKey) != pending_.end() || uploading_.find(pendingKey) != uploading_.end()) {
                return true;
            }
            if (const auto resIt = resident_.find(job->id); resIt != resident_.end() && resIt->second.find(job->key.residency) != resIt->second.end()) {
                return true;
            }
            if (job->key.residency == ResidencyLevel::FALLBACK) {
                if (!found->second.fallbackMip) {
                    return false;
                }
                job->residentMip = found->second.fallbackMip;
                expectedBytes    = found->second.fallbackBytes;
            } else if (job->key.residency == ResidencyLevel::FULL) {
                job->residentMip = 0;
                expectedBytes    = found->second.fullBytes;
            } else {
                return false;
            }
            exempt        = found->second.alwaysResident;
            poolId        = budgetPool_;
            job->read     = found->second.read;
            job->revision = found->second.key.revision;
        }

        // Acquire two-phase VRAM budget reservation outside backend mutex to avoid nested locking.
        BudgetReservation reservation;
        if (poolId != INVALID_BUDGET_POOL && expectedBytes > 0) {
            const auto policy = exempt ? BudgetReservePolicy::EXEMPT : BudgetReservePolicy::ENFORCED;
            reservation       = BudgetRegistry::Get()->TryReserve(poolId, expectedBytes, policy);
            if (!reservation.IsValid()) {
                return false;
            }
        }

        {
            std::lock_guard lock(mutex_);
            const auto      pendingKey = std::pair{job->id, job->key.residency};
            if (pending_.find(pendingKey) != pending_.end() || uploading_.find(pendingKey) != uploading_.end()) {
                if (reservation.IsValid()) {
                    BudgetRegistry::Get()->Cancel(reservation);
                }
                return true;
            }
            pending_.emplace(pendingKey, PendingRead{reservation, expectedBytes});
            ++outstanding_;
        }

        auto run = [this, job]() {
            auto      result = job->read(job->key.residency, job->revision);
            Completed completed;
            completed.key         = job->key;
            completed.residentMip = job->residentMip;
            if (const auto *error = std::get_if<RendererError>(&result)) {
                completed.error = error->message;
            } else {
                completed.payload = std::move(std::get<RenderResourcePayload>(result));
            }
            {
                std::lock_guard lock(mutex_);
                const auto      pendingKey = std::pair{job->id, job->key.residency};
                if (const auto it = pending_.find(pendingKey); it != pending_.end()) {
                    completed.reservation   = it->second.reservation;
                    completed.expectedBytes = it->second.expectedBytes;
                    pending_.erase(it);
                }
                completed_.push_back(std::move(completed));
                --outstanding_;
            }
            inflight_.notify_all();
        };

        if (scheduler_) {
            if (scheduler_->Submit(request.priority, run)) {
                return true;
            }
            BudgetReservation toCancel;
            {
                std::lock_guard lock(mutex_);
                const auto      pendingKey = std::pair{job->id, job->key.residency};
                if (const auto it = pending_.find(pendingKey); it != pending_.end()) {
                    toCancel = it->second.reservation;
                    pending_.erase(it);
                }
                --outstanding_;
            }
            if (toCancel.IsValid()) {
                BudgetRegistry::Get()->Cancel(toCancel);
            }
            return false;
        }
        // No host scheduler: run inline so headless/tests stay deterministic.
        run();
        return true;
    }

    void WholeTextureResidencyBackend::Release(const RenderResourceKey &key)
    {
        uint64_t          releaseBytes = 0;
        BudgetReservation cancelRes;
        BudgetPoolId      poolId = INVALID_BUDGET_POOL;
        {
            std::lock_guard lock(mutex_);
            poolId           = budgetPool_;
            const auto id    = MakeId(key);
            const auto upKey = std::pair{id, key.residency};
            if (const auto found = resident_.find(id); found != resident_.end()) {
                if (const auto lv = found->second.find(key.residency); lv != found->second.end()) {
                    if (requireAdoptConfirm_) {
                        // Hold VRAM accounting until ResourceCatalog prunes the GPU backing and calls ConfirmRetired.
                        auto &ret = retiring_[upKey];
                        ret.level = lv->second.level;
                        ret.bytes += lv->second.bytes;
                        ret.mip   = lv->second.mip;
                    } else {
                        releaseBytes = lv->second.bytes;
                    }
                    found->second.erase(lv);
                }
                if (found->second.empty()) {
                    resident_.erase(found);
                }
            }
            if (const auto up = uploading_.find(upKey); up != uploading_.end()) {
                cancelRes = up->second.reservation;
                uploading_.erase(up);
            }
            releases_.push_back(key);
        }
        auto *reg = BudgetRegistry::Get();
        if (cancelRes.IsValid()) {
            reg->Cancel(cancelRes);
        }
        if (poolId != INVALID_BUDGET_POOL && releaseBytes > 0) {
            reg->Release(poolId, releaseBytes);
        }
    }

    void WholeTextureResidencyBackend::ConfirmRetired(const RenderResourceKey &key)
    {
        uint64_t     releaseBytes = 0;
        BudgetPoolId poolId       = INVALID_BUDGET_POOL;
        {
            std::lock_guard lock(mutex_);
            poolId            = budgetPool_;
            const auto retKey = std::pair{MakeId(key), key.residency};
            if (const auto it = retiring_.find(retKey); it != retiring_.end()) {
                releaseBytes = it->second.bytes;
                retiring_.erase(it);
            }
        }
        if (poolId != INVALID_BUDGET_POOL && releaseBytes > 0) {
            BudgetRegistry::Get()->Release(poolId, releaseBytes);
        }
    }

    void WholeTextureResidencyBackend::Tick(uint64_t)
    {
    }

    TextureStreamingStats WholeTextureResidencyBackend::GetStats() const
    {
        std::lock_guard       lock(mutex_);
        TextureStreamingStats stats;
        stats.pendingReads   = static_cast<uint32_t>(pending_.size());
        stats.pendingUploads = static_cast<uint32_t>(uploading_.size());
        for (const auto &[id, levels] : resident_) {
            (void)id;
            for (const auto &[level, resident] : levels) {
                (void)level;
                stats.residentBytes += resident.bytes;
            }
        }
        for (const auto &[k, p] : pending_) {
            (void)k;
            stats.inFlightBytes += p.expectedBytes;
        }
        for (const auto &[k, u] : uploading_) {
            (void)k;
            stats.inFlightBytes += u.bytes;
        }
        for (const auto &[k, r] : retiring_) {
            (void)k;
            stats.retiringBytes += r.bytes;
        }
        return stats;
    }

    void WholeTextureResidencyBackend::Drain(std::vector<RenderResourcePayload> &payloads,
                                             std::vector<RenderResourceKey>     &releases,
                                             std::vector<std::string>           &errors)
    {
        std::vector<Completed>         completed;
        std::vector<RenderResourceKey> released;
        bool                           requireConfirm = false;
        BudgetPoolId                   poolId         = INVALID_BUDGET_POOL;
        {
            std::lock_guard lock(mutex_);
            completed.swap(completed_);
            released.swap(releases_);
            requireConfirm = requireAdoptConfirm_;
            poolId         = budgetPool_;
        }

        auto *reg = BudgetRegistry::Get();
        for (auto &item : completed) {
            if (!item.error.empty()) {
                if (item.reservation.IsValid()) {
                    reg->Cancel(item.reservation);
                }
                errors.push_back(std::move(item.error));
                continue;
            }
            const auto id    = MakeId(item.payload.resource);
            const auto bytes = item.payload.bytes.size();
            const auto level = item.payload.resource.residency;

            if (requireConfirm) {
                // Keep FALLBACK alive and keep reservation in-flight until GPU adoption completes (ConfirmAdopted).
                std::lock_guard lock(mutex_);
                uploading_[std::pair{id, level}] = Uploading{level, bytes, item.residentMip, item.reservation};
            } else {
                if (item.reservation.IsValid()) {
                    reg->Commit(item.reservation, bytes);
                }
                uint64_t fallbackReleaseBytes = 0;
                {
                    std::lock_guard lock(mutex_);
                    resident_[id][level] = {level, bytes, item.residentMip};
                    if (level == ResidencyLevel::FULL) {
                        auto &levels = resident_[id];
                        if (const auto fb = levels.find(ResidencyLevel::FALLBACK); fb != levels.end()) {
                            fallbackReleaseBytes = fb->second.bytes;
                            levels.erase(fb);
                            releases.push_back(MakeKey(item.payload.resource, ResidencyLevel::FALLBACK));
                        }
                    }
                }
                if (poolId != INVALID_BUDGET_POOL && fallbackReleaseBytes > 0) {
                    reg->Release(poolId, fallbackReleaseBytes);
                }
            }
            payloads.push_back(std::move(item.payload));
        }

        for (const auto &key : released) {
            releases.push_back(key);
        }
    }

    void WholeTextureResidencyBackend::ConfirmAdopted(const RenderResourceKey &key)
    {
        BudgetReservation reservation;
        uint64_t          actualBytes = 0;
        {
            std::lock_guard lock(mutex_);
            const auto      id    = MakeId(key);
            const auto      upKey = std::pair{id, key.residency};
            const auto      found = uploading_.find(upKey);
            if (found == uploading_.end()) {
                return;
            }
            const auto entry = found->second;
            uploading_.erase(found);
            reservation = entry.reservation;
            actualBytes = entry.bytes;

            resident_[id][entry.level] = {entry.level, entry.bytes, entry.mip};
            // Move FALLBACK to retiring_ only AFTER FULL is GPU-resident; BudgetRegistry release waits for ConfirmRetired.
            if (entry.level == ResidencyLevel::FULL) {
                auto &levels = resident_[id];
                if (const auto fb = levels.find(ResidencyLevel::FALLBACK); fb != levels.end()) {
                    auto &ret = retiring_[std::pair{id, ResidencyLevel::FALLBACK}];
                    ret.level = fb->second.level;
                    ret.bytes += fb->second.bytes;
                    ret.mip   = fb->second.mip;
                    levels.erase(fb);
                    releases_.push_back(MakeKey(key, ResidencyLevel::FALLBACK));
                }
            }
        }
        if (reservation.IsValid()) {
            BudgetRegistry::Get()->Commit(reservation, actualBytes);
        }
    }

    void WholeTextureResidencyBackend::NotifyUploadFailed(const RenderResourceKey &key)
    {
        BudgetReservation cancelRes;
        {
            std::lock_guard lock(mutex_);
            const auto      upKey = std::pair{MakeId(key), key.residency};
            if (const auto found = uploading_.find(upKey); found != uploading_.end()) {
                cancelRes = found->second.reservation;
                uploading_.erase(found);
            }
        }
        if (cancelRes.IsValid()) {
            BudgetRegistry::Get()->Cancel(cancelRes);
        }
    }

    bool WholeTextureResidencyBackend::QueryResidency(const RenderResourceKey &key, ResidencyLevel &level, uint64_t &bytes, uint32_t &mip) const
    {
        std::lock_guard lock(mutex_);
        const auto      found = resident_.find(MakeId(key));
        if (found == resident_.end() || found->second.empty()) {
            level = ResidencyLevel::UNLOADED;
            bytes = 0;
            mip   = 0;
            return false;
        }
        const Resident *best = nullptr;
        for (const auto &[candidateLevel, resident] : found->second) {
            if (best == nullptr || candidateLevel > level) {
                level = candidateLevel;
                best  = &resident;
            }
        }
        bytes = best->bytes;
        mip   = best->mip;
        return true;
    }

    void WholeTextureResidencyBackend::QueryLevels(
        const RenderResourceKey &key, bool &fallbackResident, bool &fullResident, uint64_t &fallbackBytes, uint64_t &fullBytes) const
    {
        std::lock_guard lock(mutex_);
        fallbackResident = false;
        fullResident     = false;
        fallbackBytes    = 0;
        fullBytes        = 0;
        const auto found = resident_.find(MakeId(key));
        if (found == resident_.end()) {
            return;
        }
        if (const auto level = found->second.find(ResidencyLevel::FALLBACK); level != found->second.end()) {
            fallbackResident = true;
            fallbackBytes    = level->second.bytes;
        }
        if (const auto level = found->second.find(ResidencyLevel::FULL); level != found->second.end()) {
            fullResident = true;
            fullBytes    = level->second.bytes;
        }
    }

    bool WholeTextureResidencyBackend::IsPending(const RenderResourceKey &key) const
    {
        std::lock_guard lock(mutex_);
        const auto      k = std::pair{MakeId(key), key.residency};
        return pending_.find(k) != pending_.end() || uploading_.find(k) != uploading_.end();
    }

    ResidencyLevel WholeTextureResidencyBackend::PendingLevel(const RenderResourceKey &key) const
    {
        std::lock_guard lock(mutex_);
        const auto      id     = MakeId(key);
        ResidencyLevel  result = ResidencyLevel::UNLOADED;
        for (const auto &[pendingKey, entry] : pending_) {
            (void)entry;
            if (pendingKey.first == id && pendingKey.second > result) {
                result = pendingKey.second;
            }
        }
        for (const auto &[upKey, entry] : uploading_) {
            (void)entry;
            if (upKey.first == id && upKey.second > result) {
                result = upKey.second;
            }
        }
        for (const auto &c : completed_) {
            if (MakeId(c.key) == id && c.key.residency > result) {
                result = c.key.residency;
            }
        }
        return result;
    }

    uint64_t WholeTextureResidencyBackend::PendingBytes(const RenderResourceKey &key) const
    {
        std::lock_guard lock(mutex_);
        const auto      id    = MakeId(key);
        uint64_t        bytes = 0;
        for (const auto &[pendingKey, entry] : pending_) {
            if (pendingKey.first == id) {
                bytes += entry.expectedBytes;
            }
        }
        for (const auto &[upKey, entry] : uploading_) {
            if (upKey.first == id) {
                bytes += entry.bytes;
            }
        }
        for (const auto &c : completed_) {
            if (MakeId(c.key) == id) {
                bytes += c.expectedBytes;
            }
        }
        return bytes;
    }

    uint64_t WholeTextureResidencyBackend::TotalPendingBytes() const
    {
        std::lock_guard lock(mutex_);
        uint64_t        bytes = 0;
        for (const auto &[k, entry] : pending_) {
            (void)k;
            bytes += entry.expectedBytes;
        }
        for (const auto &[k, entry] : uploading_) {
            (void)k;
            bytes += entry.bytes;
        }
        for (const auto &c : completed_) {
            bytes += c.expectedBytes;
        }
        return bytes;
    }

    uint64_t WholeTextureResidencyBackend::TotalRetiringBytes() const
    {
        std::lock_guard lock(mutex_);
        uint64_t        bytes = 0;
        for (const auto &[k, entry] : retiring_) {
            (void)k;
            bytes += entry.bytes;
        }
        return bytes;
    }

} // namespace sky::aurora
