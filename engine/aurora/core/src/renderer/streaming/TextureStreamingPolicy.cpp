#include <aurora/renderer/streaming/TextureStreamingPolicy.h>

#include <core/budget/BudgetPolicy.h>
#include <core/budget/BudgetRegistry.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace sky::aurora {
    namespace {
        using Id = std::tuple<Uuid, uint64_t, uint64_t, uint64_t>;

        Id MakeId(const RenderResourceKey &key)
        {
            return {key.product, key.revision, key.usageVariant, key.deviceEpoch};
        }

        RenderResourceKey MakeKey(const RenderResourceKey &base, ResidencyLevel level)
        {
            auto key      = base;
            key.residency = level;
            return key;
        }

        uint64_t MakeStableEvictionKey(const RenderResourceKey &key) noexcept
        {
            uint64_t h = 14695981039346656037ull;
            for (const uint8_t b : key.product.word) {
                h ^= b;
                h *= 1099511628211ull;
            }
            h ^= key.revision;
            h *= 1099511628211ull;
            h ^= key.usageVariant;
            return h;
        }

        struct RawDesired {
            ResidencyLevel level       = ResidencyLevel::UNLOADED;
            uint32_t       requiredMip = 0;
            uint32_t       priority    = 0;
            float          coverage    = 0.0F;
            bool           visible     = false;
        };

        RawDesired ComputeRawDesired(const TextureStreamingCandidate &texture, const TextureStreamingConfig &config, float extraMipBias)
        {
            RawDesired result;
            result.requiredMip = texture.mipLevels > 0 ? texture.mipLevels - 1 : 0;

            if (texture.alwaysResident || !texture.streamable) {
                result.level       = ResidencyLevel::FULL;
                result.requiredMip = 0;
                result.priority    = std::numeric_limits<uint32_t>::max();
                result.visible     = true;
                return result;
            }
            if (texture.mipLevels == 0 || texture.width == 0 || texture.height == 0 || texture.uvArea <= 0.0F || texture.localSurfaceArea <= 0.0F) {
                return result;
            }

            const float densityScale = texture.texelDensityScale > 0.0F ? texture.texelDensityScale : 1.0F;
            const float texels       = static_cast<float>(texture.width) * static_cast<float>(texture.height) * densityScale * densityScale;
            const float localDensity = std::sqrt(texture.uvArea * texels / texture.localSurfaceArea);
            const float target       = std::max(config.targetTexelsPerPixel, 1e-6F);
            const float totalMipBias = config.mipBias + extraMipBias + (std::isfinite(texture.mipBias) ? texture.mipBias : 0.0F);

            float minMip   = static_cast<float>(texture.mipLevels - 1);
            float coverage = 0.0F;
            bool  visible  = false;
            for (const auto &instance : texture.instances) {
                if (!instance.visible || instance.worldUnitsPerPixel <= 0.0F || instance.scaleFactor <= 0.0F) {
                    continue;
                }
                const float worldDensity = localDensity / instance.scaleFactor;
                const float projected    = worldDensity * instance.worldUnitsPerPixel;
                const float mip          = std::log2(std::max(projected, 1e-9F) / target) + totalMipBias;
                const float clamped      = std::clamp(std::floor(mip), 0.0F, static_cast<float>(texture.mipLevels - 1));
                minMip                   = std::min(minMip, clamped);
                coverage                 = std::max(coverage, std::max(instance.screenCoverage, 0.0F));
                visible                  = true;
            }
            if (!visible) {
                return result;
            }

            result.visible     = true;
            result.coverage    = coverage;
            result.requiredMip = static_cast<uint32_t>(std::max(minMip, 0.0F));
            result.level       = (texture.fallbackMip == 0 || result.requiredMip < texture.fallbackMip) ? ResidencyLevel::FULL : ResidencyLevel::FALLBACK;

            // Mip 0 is sharpest; deficit is how many mips sharper the view needs compared to current residency.
            const uint32_t currentMip = (texture.residentLevel == ResidencyLevel::UNLOADED) ? texture.mipLevels : texture.residentMip;
            const uint32_t deficit    = currentMip > result.requiredMip ? (currentMip - result.requiredMip) : 0u;
            const float    weight     = std::max(texture.priorityWeight, 0.01F);
            const float    priority   = (static_cast<float>(deficit) + 1.0F) * (coverage + 0.01F) * weight * 1000.0F;
            result.priority           = static_cast<uint32_t>(std::min(priority, static_cast<float>(std::numeric_limits<uint32_t>::max() - 1)));
            return result;
        }
    } // namespace

    uint64_t DeriveTextureStreamingCap(const TextureStreamingConfig &config, const DeviceMemoryInfo &memoryInfo)
    {
        if (config.residentCapOverrideBytes > 0) {
            return config.residentCapOverrideBytes;
        }
        if (!memoryInfo.valid) {
            return config.fallbackResidentCapBytes;
        }

        const double   fraction = memoryInfo.isUnifiedMemory ? config.residentFractionUma : config.residentFractionDiscrete;
        const double   bounded  = std::isfinite(fraction) ? std::clamp(fraction, 0.0, 1.0) : 0.0;
        uint64_t       cap      = static_cast<uint64_t>(static_cast<double>(memoryInfo.availableBytes) * bounded);
        const uint64_t maxCap   = config.maxResidentCapBytes > 0 ? config.maxResidentCapBytes : memoryInfo.budgetBytes / 4 * 3;
        if (maxCap > 0) {
            cap = std::min(cap, maxCap);
        }
        cap = std::max(cap, config.minResidentCapBytes);
        cap = std::min(cap, memoryInfo.availableBytes);
        return cap;
    }

    TextureStreamingPolicy::TextureStreamingPolicy(TextureStreamingConfig config) : config_(config)
    {
    }

    TextureStreamingPlan TextureStreamingPolicy::Update(const TextureStreamingFrame               &frame,
                                                        std::span<const TextureStreamingCandidate> textures,
                                                        const DeviceMemoryInfo                    &memoryInfo)
    {
        auto      *reg           = BudgetRegistry::Get();
        const auto pressureState = reg->GetPressureState();
        const auto reclaimTarget = budgetPool_ != INVALID_BUDGET_POOL ? reg->ComputeReclaimTarget(budgetPool_) : BudgetReclaimTarget{};

        float pressureMipBias = 0.0F;
        if (pressureState.vramPressure == BudgetPressureLevel::CRITICAL || reclaimTarget.action >= BudgetReclaimAction::EVICT_UNNEEDED) {
            pressureMipBias = 2.0F;
        } else if (pressureState.vramPressure == BudgetPressureLevel::HIGH || reclaimTarget.action == BudgetReclaimAction::STEP_DOWN_QUALITY) {
            pressureMipBias = 1.0F;
        }

        uint64_t effectiveCap = DeriveTextureStreamingCap(config_, memoryInfo);
        if (config_.residentCapOverrideBytes == 0 && budgetPool_ != INVALID_BUDGET_POOL) {
            if (const auto snap = reg->GetSnapshot(budgetPool_); snap && snap->hardCap > 0) {
                effectiveCap = snap->hardCap;
                if (reclaimTarget.reclaimBytes == 0 && snap->parentId != INVALID_BUDGET_POOL) {
                    if (const auto parentSnap = reg->GetSnapshot(snap->parentId); parentSnap && parentSnap->hardCap > 0) {
                        const uint64_t parentTarget = parentSnap->softCap > 0 ? parentSnap->softCap : parentSnap->hardCap;
                        const uint64_t parentComm   = parentSnap->Committed();
                        if (parentComm < parentTarget) {
                            const uint64_t headroom = parentTarget - parentComm;
                            const uint64_t ownComm  = snap->Committed();
                            effectiveCap =
                                std::max<uint64_t>(effectiveCap, headroom > UINT64_MAX - ownComm ? UINT64_MAX : ownComm + headroom);
                        }
                    }
                }
            }
        }

        TextureStreamingPlan plan;
        plan.stats.residentCapBytes   = effectiveCap;
        plan.stats.reclaimTargetBytes = reclaimTarget.reclaimBytes;
        plan.stats.effectiveMipBias   = config_.mipBias + pressureMipBias;
        plan.stats.budgetBytes        = memoryInfo.budgetBytes;
        plan.stats.usageBytes         = memoryInfo.usageBytes;
        plan.stats.availableBytes     = memoryInfo.availableBytes;
        plan.stats.memorySource       = memoryInfo.valid ? memoryInfo.source : MemoryBudgetSource::CONFIG_FALLBACK;

        struct Need {
            const TextureStreamingCandidate *texture;
            Id                               id;
            ResidencyLevel                   level;
            uint32_t                         requiredMip;
            uint32_t                         priority;
            uint64_t                         delta;
            uint64_t                         readBytes;
            bool                             downgrade = false;
        };

        struct EvictableInfo {
            const TextureStreamingCandidate *texture;
            Id                               id;
            uint32_t                         ageFrames = 0;
            float                            priority  = 0.0F;
            bool                             unneeded  = false;
            bool                             overQual  = false;
        };

        std::vector<Need>          needs;
        std::vector<EvictableInfo> evictable;
        std::set<Id>               needIds;
        std::set<Id>               seenIds;
        std::set<Id>               evicted;
        uint64_t                   residentBytes       = 0;
        uint64_t                   inFlightBytes       = 0;
        uint64_t                   totalResident       = 0;
        uint64_t                   plannedEvictedBytes = 0;
        uint32_t                   residentTextures    = 0;
        uint32_t                   pendingReads     = 0;
        const uint64_t             cap              = plan.stats.residentCapBytes;

        for (const auto &texture : textures) {
            if (texture.streamable && !texture.alwaysResident) {
                if (texture.residentLevel != ResidencyLevel::UNLOADED) {
                    totalResident += texture.residentBytes;
                }
                if (texture.pendingLevel != ResidencyLevel::UNLOADED) {
                    inFlightBytes += texture.pendingBytes;
                }
            }
        }

        for (const auto &texture : textures) {
            const Id id = MakeId(texture.key);
            seenIds.insert(id);
            auto &state = states_[id];

            if (!state.initialized) {
                state.initialized          = true;
                state.lastObservedResident = texture.residentLevel;
                state.residentSinceFrame   = texture.residentLevel != ResidencyLevel::UNLOADED
                                                 ? std::min(texture.lastUsedFrame, frame.frameIndex)
                                                 : frame.frameIndex;
            } else if (texture.residentLevel != state.lastObservedResident) {
                if (texture.residentLevel > state.lastObservedResident) {
                    state.residentSinceFrame = frame.frameIndex;
                }
                state.lastObservedResident = texture.residentLevel;
            }
            const uint32_t ageFrames =
                frame.frameIndex >= state.residentSinceFrame ? static_cast<uint32_t>(std::min<uint64_t>(frame.frameIndex - state.residentSinceFrame, UINT32_MAX)) : 0u;

            const auto raw = ComputeRawDesired(texture, config_, pressureMipBias);

            bool accept = false;
            if (raw.level == ResidencyLevel::UNLOADED) {
                if (state.level == ResidencyLevel::UNLOADED) {
                    accept = true;
                } else if (++state.framesUnloaded >= config_.unloadFrames) {
                    accept = true;
                }
                state.framesAtLower = 0;
            } else {
                state.framesUnloaded = 0;
                if (state.level == ResidencyLevel::UNLOADED) {
                    accept = true;
                } else {
                    const bool better = raw.level > state.level || (raw.level == state.level && raw.requiredMip < state.mip);
                    const bool worse  = raw.level < state.level || (raw.level == state.level && raw.requiredMip > state.mip);
                    if (better) {
                        accept              = true;
                        state.framesAtLower = 0;
                    } else if (worse) {
                        if (++state.framesAtLower >= config_.downgradeFrames) {
                            accept = true;
                        }
                    } else {
                        accept              = true;
                        state.framesAtLower = 0;
                    }
                }
            }
            if (accept) {
                if (state.level == ResidencyLevel::FULL && raw.level == ResidencyLevel::FALLBACK) {
                    ++plan.stats.downgrades;
                }
                state.level          = raw.level;
                state.mip            = raw.requiredMip;
                state.framesAtLower  = 0;
                state.framesUnloaded = 0;
            }

            const bool budgeted          = texture.streamable && !texture.alwaysResident;
            bool       pressureDowngrade = false;
            if (state.level != ResidencyLevel::FALLBACK) {
                state.downgradeArmed = false;
            } else if (texture.fullResident && texture.fallbackMip > 0 && budgeted) {
                if (state.downgradeArmed && texture.pendingLevel == ResidencyLevel::UNLOADED && !texture.fallbackResident) {
                    state.downgradeArmed = false;
                }
                if (texture.fallbackResident && state.downgradeArmed) {
                    plan.evictions.push_back({MakeKey(texture.key, ResidencyLevel::FULL)});
                    evicted.insert(id);
                    plannedEvictedBytes += texture.fullBytes;
                    residentBytes -= std::min(residentBytes, texture.fullBytes);
                    totalResident -= std::min(totalResident, texture.fullBytes);
                    state.downgradeArmed = false;
                    continue;
                }
                const bool highOccupancy = (totalResident + inFlightBytes) * 10 > cap * 9 || reclaimTarget.reclaimBytes > 0;
                if (!texture.fallbackResident && !state.downgradeArmed && texture.pendingLevel == ResidencyLevel::UNLOADED && highOccupancy &&
                    totalResident + inFlightBytes + texture.fallbackBytes <= cap) {
                    pressureDowngrade = true;
                }
            } else if (!texture.fullResident) {
                state.downgradeArmed = false;
            }

            if (texture.residentLevel != ResidencyLevel::UNLOADED) {
                if (budgeted) {
                    residentBytes += texture.residentBytes;
                    evictable.push_back({&texture,
                                         id,
                                         ageFrames,
                                         static_cast<float>(raw.priority),
                                         state.level == ResidencyLevel::UNLOADED,
                                         texture.residentLevel > state.level});
                }
                ++residentTextures;
                const bool fallbackResident = texture.fallbackResident || texture.residentLevel == ResidencyLevel::FALLBACK;
                const bool fullResident     = texture.fullResident || texture.residentLevel == ResidencyLevel::FULL;
                if (fullResident) {
                    plan.stats.residentFullBytes += texture.fullBytes;
                    ++plan.stats.residentFullTextures;
                }
                if (fallbackResident) {
                    plan.stats.residentFallbackBytes += texture.fallbackBytes;
                    ++plan.stats.residentFallbackTextures;
                }
            }
            if (texture.pendingLevel != ResidencyLevel::UNLOADED) {
                ++pendingReads;
            }

            if (state.level == ResidencyLevel::UNLOADED) {
                if (texture.residentLevel != ResidencyLevel::UNLOADED && (!budgeted || ageFrames >= config_.minResidentFrames)) {
                    plan.evictions.push_back({MakeKey(texture.key, texture.residentLevel)});
                    evicted.insert(id);
                    plannedEvictedBytes += texture.residentBytes;
                    residentBytes -= std::min(residentBytes, texture.residentBytes);
                    if (residentTextures > 0) {
                        --residentTextures;
                    }
                }
                continue;
            }

            if (!pressureDowngrade) {
                const bool satisfied = texture.residentLevel >= state.level && texture.residentMip <= state.mip;
                if (satisfied || texture.pendingLevel != ResidencyLevel::UNLOADED) {
                    continue;
                }
            }

            ResidencyLevel requestLevel = state.level;
            uint32_t       requestMip   = state.mip;
            uint64_t       requestCost  = state.level == ResidencyLevel::FULL ? texture.fullBytes : texture.fallbackBytes;
            uint64_t       requestRead =
                state.level == ResidencyLevel::FULL ? (texture.readBytes ? texture.readBytes : texture.fullBytes) : texture.fallbackBytes;
            if (pressureDowngrade) {
                requestLevel = ResidencyLevel::FALLBACK;
                requestMip   = texture.fallbackMip;
                requestCost  = texture.fallbackBytes;
                requestRead  = texture.fallbackBytes;
            } else if (texture.residentLevel == ResidencyLevel::UNLOADED && texture.fallbackMip > 0) {
                requestLevel = ResidencyLevel::FALLBACK;
                requestMip   = texture.fallbackMip;
                requestCost  = texture.fallbackBytes;
                requestRead  = texture.fallbackBytes;
            }
            // During FALLBACK -> FULL upgrades (or in-place downgrades), both versions coexist in VRAM until GPU adopt completes.
            const uint64_t delta = requestCost;
            needs.push_back({&texture, id, requestLevel, requestMip, raw.priority, delta, requestRead, pressureDowngrade});
            needIds.insert(id);
        }

        // Prune stale states for textures no longer present in the scene snapshot.
        if (!textures.empty()) {
            std::erase_if(states_, [&](const auto &entry) { return seenIds.find(entry.first) == seenIds.end(); });
        }

        std::sort(needs.begin(), needs.end(), [](const Need &a, const Need &b) {
            if (a.priority != b.priority) {
                return a.priority > b.priority;
            }
            if (a.requiredMip != b.requiredMip) {
                return a.requiredMip < b.requiredMip;
            }
            return a.id < b.id;
        });

        uint64_t projected = residentBytes + inFlightBytes;
        if (budgetPool_ != INVALID_BUDGET_POOL) {
            if (const auto poolSnap = reg->GetSnapshot(budgetPool_)) {
                // Anchor to BudgetRegistry's live pool occupancy (excluding retiring GPU bytes and evictions already planned this frame).
                const uint64_t pendingReclaim =
                    plannedEvictedBytes > UINT64_MAX - frame.retiringBytes ? UINT64_MAX : frame.retiringBytes + plannedEvictedBytes;
                const uint64_t activeCommitted =
                    poolSnap->Committed() > pendingReclaim ? (poolSnap->Committed() - pendingReclaim) : 0ull;
                projected = std::max<uint64_t>(projected, activeCommitted);
            }
        }
        uint64_t frameReads   = 0;
        uint32_t frameCreates = 0;
        uint32_t admitted     = 0;

        const auto runEvictions = [&](uint64_t neededBytes, bool allowActiveDowngradeEvict) -> uint64_t {
            if (neededBytes == 0 || evictable.empty()) {
                return 0;
            }
            std::vector<EvictionCandidate> candidates;
            std::vector<size_t>            sourceIndex;
            candidates.reserve(evictable.size());
            sourceIndex.reserve(evictable.size());
            for (size_t i = 0; i < evictable.size(); ++i) {
                const auto &e = evictable[i];
                if (evicted.find(e.id) != evicted.end() || e.texture->alwaysResident || !e.texture->streamable ||
                    e.texture->pendingLevel != ResidencyLevel::UNLOADED || e.texture->residentLevel == ResidencyLevel::UNLOADED) {
                    continue;
                }
                if (!allowActiveDowngradeEvict && needIds.find(e.id) != needIds.end()) {
                    continue;
                }
                const bool eligibleOverQuality = e.overQual || (allowActiveDowngradeEvict && e.texture->residentLevel == ResidencyLevel::FULL);
                candidates.push_back({
                    .key            = MakeStableEvictionKey(e.texture->key),
                    .reclaimBytes   = e.texture->residentBytes,
                    .lastUsedFrame  = e.texture->lastUsedFrame,
                    .ageFrames      = e.ageFrames,
                    .priority       = e.priority,
                    .unneeded       = e.unneeded,
                    .overQuality    = eligibleOverQuality,
                    .pinned         = false,
                    .alwaysResident = e.texture->alwaysResident,
                });
                sourceIndex.push_back(i);
            }
            const auto victims   = PlanEvictions(neededBytes, config_.minResidentFrames, candidates);
            uint64_t   reclaimed = 0;
            for (const size_t vi : victims) {
                const auto &e = evictable[sourceIndex[vi]];
                plan.evictions.push_back({MakeKey(e.texture->key, e.texture->residentLevel)});
                evicted.insert(e.id);
                const uint64_t bytes = e.texture->residentBytes;
                projected -= std::min(projected, bytes);
                reclaimed += bytes;
                if (reclaimed >= neededBytes) {
                    break;
                }
            }
            return reclaimed;
        };

        // Proactive VRAM pressure reclaim (Stage 1 slack return / Stage 2 severe shrink).
        if (reclaimTarget.reclaimBytes > 0) {
            const uint64_t reclaimed = runEvictions(reclaimTarget.reclaimBytes, false);
            if (reclaimed < reclaimTarget.reclaimBytes && reclaimTarget.action >= BudgetReclaimAction::EVICT_UNNEEDED) {
                runEvictions(reclaimTarget.reclaimBytes - reclaimed, true);
            }
            if (budgetPool_ != INVALID_BUDGET_POOL && !plan.evictions.empty()) {
                reg->RecordEviction(budgetPool_, static_cast<uint64_t>(plan.evictions.size()));
            }
        }

        const auto fits = [&](uint64_t extra) { return projected <= cap && extra <= cap - projected; };

        for (const auto &need : needs) {
            if (need.texture->alwaysResident || !need.texture->streamable) {
                plan.requests.push_back({MakeKey(need.texture->key, need.level), need.requiredMip, need.priority});
                continue;
            }
            // Under active VRAM reclaim, do not admit new FULL upgrades until pressure clears.
            if (reclaimTarget.reclaimBytes > 0 && need.level == ResidencyLevel::FULL && !need.downgrade) {
                ++plan.stats.deferrals;
                ++plan.stats.fullDeferrals;
                continue;
            }
            const bool readBudgetOk =
                frameReads == 0 || (need.readBytes <= config_.readBytesPerFrame && frameReads <= config_.readBytesPerFrame - need.readBytes);
            if (!readBudgetOk || frameCreates >= config_.createsPerFrame || pendingReads + admitted >= config_.maxConcurrentReads) {
                ++plan.stats.deferrals;
                if (need.level == ResidencyLevel::FULL) {
                    ++plan.stats.fullDeferrals;
                }
                continue;
            }

            if (!fits(need.delta)) {
                const uint64_t deficitBytes = (projected > cap ? (projected - cap) : 0ull) + need.delta - (projected <= cap ? (cap - projected) : 0ull);
                runEvictions(deficitBytes, false);
            }

            if (fits(need.delta)) {
                plan.requests.push_back({MakeKey(need.texture->key, need.level), need.requiredMip, need.priority});
                projected += need.delta;
                frameReads += need.readBytes;
                ++frameCreates;
                ++admitted;
                if (need.level == ResidencyLevel::FALLBACK) {
                    ++plan.stats.fallbackHits;
                } else if (need.texture->residentLevel == ResidencyLevel::FALLBACK) {
                    ++plan.stats.upgrades;
                }
                if (need.downgrade) {
                    states_[need.id].downgradeArmed = true;
                }
            } else {
                ++plan.stats.deferrals;
                if (need.level == ResidencyLevel::FULL) {
                    ++plan.stats.fullDeferrals;
                }
            }
        }

        plan.stats.readBytesThisFrame = frameReads;
        plan.stats.residentBytes      = projected;
        plan.stats.inFlightBytes      = inFlightBytes;
        plan.stats.retiringBytes      = frame.retiringBytes;
        plan.stats.residentTextures   = residentTextures;
        plan.stats.pendingReads       = pendingReads;
        plan.stats.evictions          = plan.evictions.size();
        stats_                        = plan.stats;
        return plan;
    }

    TextureStreamingManager::TextureStreamingManager(TextureStreamingConfig config, std::unique_ptr<ITextureResidencyBackend> backend)
        : policy_(std::move(config)), backend_(std::move(backend))
    {
    }

    void TextureStreamingManager::SetSources(std::span<const StreamingTextureSource> sources)
    {
        if (backend_) {
            backend_->SetSources(sources);
        }
    }

    void TextureStreamingManager::ClearSources()
    {
        if (backend_) {
            backend_->ClearSources();
        }
    }

    void TextureStreamingManager::Drain(std::vector<RenderResourcePayload> &payloads,
                                        std::vector<RenderResourceKey>     &releases,
                                        std::vector<std::string>           &errors)
    {
        if (backend_) {
            backend_->Drain(payloads, releases, errors);
        }
    }

    void TextureStreamingManager::ConfirmAdopted(const RenderResourceKey &key)
    {
        if (backend_) {
            backend_->ConfirmAdopted(key);
        }
    }

    void TextureStreamingManager::ConfirmRetired(const RenderResourceKey &key)
    {
        if (backend_) {
            backend_->ConfirmRetired(key);
        }
    }

    void TextureStreamingManager::NotifyUploadFailed(const RenderResourceKey &key)
    {
        if (backend_) {
            backend_->NotifyUploadFailed(key);
        }
    }

    void TextureStreamingManager::SetBudgetPool(BudgetPoolId poolId)
    {
        policy_.SetBudgetPool(poolId);
        if (backend_) {
            backend_->SetBudgetPool(poolId);
        }
    }

    bool TextureStreamingManager::HasSource(const RenderResourceKey &key) const
    {
        return backend_ != nullptr && backend_->HasSource(key);
    }

    TextureStreamingStats TextureStreamingManager::Update(const TextureStreamingFrame               &frame,
                                                          std::span<const TextureStreamingCandidate> textures,
                                                          const DeviceMemoryInfo                    &memoryInfo)
    {
        if (backend_) {
            backend_->Tick(frame.frameIndex);
        }
        TextureStreamingFrame effectiveFrame = frame;
        if (backend_) {
            effectiveFrame.retiringBytes = backend_->TotalRetiringBytes();
        }
        std::vector<TextureStreamingCandidate> enriched(textures.begin(), textures.end());
        if (backend_) {
            for (auto &texture : enriched) {
                ResidencyLevel level = ResidencyLevel::UNLOADED;
                uint64_t       bytes = 0;
                uint32_t       mip   = 0;
                backend_->QueryResidency(texture.key, level, bytes, mip);
                bool     fallbackResident = false;
                bool     fullResident     = false;
                uint64_t fallbackBytes    = 0;
                uint64_t fullBytes        = 0;
                backend_->QueryLevels(texture.key, fallbackResident, fullResident, fallbackBytes, fullBytes);
                texture.residentLevel    = level;
                texture.fallbackResident = fallbackResident;
                texture.fullResident     = fullResident;
                texture.residentBytes    = fallbackBytes + fullBytes;
                texture.residentMip      = mip;
                texture.pendingLevel     = backend_->PendingLevel(texture.key);
                texture.pendingBytes     = backend_->PendingBytes(texture.key);
                if (texture.readBytes == 0) {
                    texture.readBytes = texture.fullBytes;
                }
            }
        }
        auto plan = policy_.Update(effectiveFrame, enriched, memoryInfo);
        if (backend_) {
            // Release evictions before issuing new requests so reclaimed budget is immediately visible to TryReserve.
            for (const auto &eviction : plan.evictions) {
                backend_->Release(eviction.key);
            }
            for (const auto &request : plan.requests) {
                if (!backend_->Request(request)) {
                    ++plan.stats.deferrals;
                }
            }
            const auto backendStats   = backend_->GetStats();
            plan.stats.granularity    = backend_->GetGranularity();
            plan.stats.pendingReads   = backendStats.pendingReads;
            plan.stats.pendingUploads = backendStats.pendingUploads;
            plan.stats.retiringBytes  = backendStats.retiringBytes;
            plan.stats.inFlightBytes  = backend_->TotalPendingBytes();
        }
        return plan.stats;
    }

} // namespace sky::aurora
