#include <core/budget/BudgetPolicy.h>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace sky {
    namespace {
        struct ClassBand {
            float minScore;
            float maxScore;
        };

        ClassBand BandForClass(SignificanceClass priorityClass) noexcept
        {
            switch (priorityClass) {
            case SignificanceClass::CRITICAL:   return {0.90F, 1.00F};
            case SignificanceClass::HERO:       return {0.70F, 0.89F};
            case SignificanceClass::GAMEPLAY:   return {0.40F, 0.69F};
            case SignificanceClass::AMBIENT:    return {0.15F, 0.39F};
            case SignificanceClass::BACKGROUND: return {0.00F, 0.14F};
            case SignificanceClass::END:        break;
            }
            return {0.00F, 0.14F};
        }

        uint32_t CostForTier(uint32_t fullCostUs, DetailTier tier) noexcept
        {
            switch (tier) {
            case DetailTier::FULL:    return fullCostUs;
            case DetailTier::REDUCED: return std::max<uint32_t>(1u, fullCostUs / 3u);
            case DetailTier::MINIMAL: return std::max<uint32_t>(1u, fullCostUs / 8u);
            case DetailTier::FROZEN:  return 0u;
            case DetailTier::END:     break;
            }
            return 0u;
        }

        uint8_t IntervalForTier(DetailTier tier) noexcept
        {
            switch (tier) {
            case DetailTier::FULL:    return 1u;
            case DetailTier::REDUCED: return 2u;
            case DetailTier::MINIMAL: return 4u;
            case DetailTier::FROZEN:  return 0u;
            case DetailTier::END:     break;
            }
            return 0u;
        }
    } // namespace

    float ComputeSignificance(const SignificanceInput &input) noexcept
    {
        const ClassBand band = BandForClass(input.priorityClass);

        const float coverage   = std::isfinite(input.screenCoverage) ? std::clamp(input.screenCoverage, 0.0F, 1.0F) : 0.0F;
        const float maxDist    = (std::isfinite(input.maxDistance) && input.maxDistance > 1e-4F) ? input.maxDistance : 250.0F;
        const float dist       = (std::isfinite(input.distance) && input.distance > 0.0F) ? input.distance : 0.0F;
        const float distFactor = std::clamp(1.0F - dist / maxDist, 0.0F, 1.0F);
        const float weight     = (std::isfinite(input.userWeight) && input.userWeight > 0.0F) ? std::clamp(input.userWeight, 0.1F, 2.0F) : 1.0F;

        float local = (0.65F * coverage + 0.35F * distFactor) * (0.5F + 0.5F * std::min(weight, 1.0F));
        if (!input.visible) {
            local *= 0.25F;
        }
        local = std::clamp(local, 0.0F, 1.0F);
        return band.minScore + local * (band.maxScore - band.minScore);
    }

    std::vector<size_t> PlanEvictions(uint64_t                           neededBytes,
                                      uint32_t                           minResidentFrames,
                                      std::span<const EvictionCandidate> candidates)
    {
        std::vector<size_t> result;
        if (neededBytes == 0 || candidates.empty()) {
            return result;
        }

        std::vector<size_t> eligible;
        eligible.reserve(candidates.size());
        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto &c = candidates[i];
            if (c.pinned || c.alwaysResident || c.reclaimBytes == 0) {
                continue;
            }
            if (!c.unneeded && !c.overQuality) {
                continue;
            }
            if (c.ageFrames < minResidentFrames) {
                continue;
            }
            eligible.push_back(i);
        }

        std::sort(eligible.begin(), eligible.end(), [&](size_t lhs, size_t rhs) {
            const auto &a = candidates[lhs];
            const auto &b = candidates[rhs];
            if (a.unneeded != b.unneeded) {
                return a.unneeded && !b.unneeded;
            }
            if (a.priority != b.priority) {
                return a.priority < b.priority;
            }
            if (a.lastUsedFrame != b.lastUsedFrame) {
                return a.lastUsedFrame < b.lastUsedFrame;
            }
            if (a.reclaimBytes != b.reclaimBytes) {
                return a.reclaimBytes > b.reclaimBytes;
            }
            return a.key < b.key;
        });

        uint64_t reclaimed = 0;
        for (const size_t idx : eligible) {
            result.push_back(idx);
            const uint64_t bytes = candidates[idx].reclaimBytes;
            reclaimed            = bytes > UINT64_MAX - reclaimed ? UINT64_MAX : reclaimed + bytes;
            if (reclaimed >= neededBytes) {
                break;
            }
        }
        return result;
    }

    uint32_t DefaultFeatureMaskForTier(DetailTier tier, SignificanceClass priorityClass) noexcept
    {
        switch (tier) {
        case DetailTier::FULL:
            return DetailFeatureBit::ALL;
        case DetailTier::REDUCED: {
            uint32_t mask = DetailFeatureBit::PRIMARY | DetailFeatureBit::SECONDARY_LAYERS | DetailFeatureBit::ADDITIVE_BLENDS |
                            DetailFeatureBit::CONSTRAINTS_IK;
            if (priorityClass == SignificanceClass::CRITICAL || priorityClass == SignificanceClass::HERO) {
                mask |= DetailFeatureBit::MOTION_MATCHING;
            }
            return mask;
        }
        case DetailTier::MINIMAL:
            return DetailFeatureBit::PRIMARY;
        case DetailTier::FROZEN:
            return 0u;
        case DetailTier::END:
            break;
        }
        return 0u;
    }

    uint8_t DefaultBoneLodForTier(DetailTier tier) noexcept
    {
        switch (tier) {
        case DetailTier::FULL:    return 0u;
        case DetailTier::REDUCED: return 1u;
        case DetailTier::MINIMAL: return 2u;
        case DetailTier::FROZEN:  return 3u;
        case DetailTier::END:     break;
        }
        return 3u;
    }

    std::vector<DetailAssignment> PlanDetailAssignments(const DetailBudgetPlanParams        &params,
                                                        std::span<const DetailInstanceInput> instances)
    {
        std::vector<DetailAssignment> out(instances.size());
        if (instances.empty()) {
            return out;
        }

        const float    scale        = std::isfinite(params.throttleScale) ? std::clamp(params.throttleScale, 0.1F, 1.0F) : 1.0F;
        const uint64_t effBudgetUs  = static_cast<uint64_t>(static_cast<double>(params.cpuBudgetUs) * static_cast<double>(scale));
        const uint32_t effFullCount = std::max<uint32_t>(1u, static_cast<uint32_t>(static_cast<float>(params.maxFullRateCount) * scale));
        const auto     minFloorTier = params.forcedMinTier < static_cast<uint8_t>(DetailTier::END)
                                          ? static_cast<DetailTier>(params.forcedMinTier)
                                          : DetailTier::MINIMAL;

        std::vector<size_t> order(instances.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::sort(order.begin(), order.end(), [&](size_t lhs, size_t rhs) {
            const auto &a = instances[lhs];
            const auto &b = instances[rhs];
            if (a.significance != b.significance) {
                return a.significance > b.significance;
            }
            return a.stableKey < b.stableKey;
        });

        uint64_t usedBudgetUs = 0;
        uint32_t fullAssigned = 0;

        for (const size_t idx : order) {
            const auto &in = instances[idx];
            if (in.exemptFromThrottling) {
                DetailAssignment assign;
                assign.stableKey          = in.stableKey;
                assign.tier               = DetailTier::FULL;
                assign.tickInterval       = 1u;
                assign.tickPhase          = 0u;
                assign.boneLodLevel       = 0u;
                assign.shouldTickNow      = true;
                assign.interpolateSkipped = false;
                assign.advanceClockOnly   = false;
                assign.enabledFeatureMask = DetailFeatureBit::ALL;
                out[idx]                  = assign;
                continue;
            }

            const DetailTier maxDeg = in.maxAllowedDegradation < DetailTier::END ? in.maxAllowedDegradation : DetailTier::FROZEN;
            DetailTier       tier   = DetailTier::FULL;

            if (!in.visible && in.priorityClass != SignificanceClass::CRITICAL) {
                tier = std::min(DetailTier::FROZEN, maxDeg);
            } else {
                DetailTier startTier = DetailTier::FULL;
                if (in.priorityClass != SignificanceClass::CRITICAL && minFloorTier > startTier) {
                    startTier = std::min(minFloorTier, maxDeg);
                }

                tier = maxDeg;
                for (uint8_t t = static_cast<uint8_t>(startTier); t <= static_cast<uint8_t>(maxDeg); ++t) {
                    const auto     candidateTier = static_cast<DetailTier>(t);
                    const uint32_t cost          = CostForTier(in.fullCostUs, candidateTier);
                    const bool     fullAllowed   = candidateTier != DetailTier::FULL || fullAssigned < effFullCount ||
                                                 in.priorityClass == SignificanceClass::CRITICAL;
                    const bool     budgetOk      = (effBudgetUs == 0) || (usedBudgetUs + cost <= effBudgetUs) ||
                                                 in.priorityClass == SignificanceClass::CRITICAL;
                    if (fullAllowed && budgetOk) {
                        tier = candidateTier;
                        break;
                    }
                }
            }

            const uint32_t assignedCost = CostForTier(in.fullCostUs, tier);
            usedBudgetUs += assignedCost;
            if (tier == DetailTier::FULL) {
                ++fullAssigned;
            }

            DetailAssignment assign;
            assign.stableKey          = in.stableKey;
            assign.tier               = tier;
            assign.tickInterval       = IntervalForTier(tier);
            assign.boneLodLevel       = DefaultBoneLodForTier(tier);
            assign.enabledFeatureMask = DefaultFeatureMaskForTier(tier, in.priorityClass);
            if (assign.tickInterval == 0u) {
                assign.tickPhase          = 0u;
                assign.shouldTickNow      = false;
                assign.interpolateSkipped = false;
                assign.advanceClockOnly   = in.keepClockWhenFrozen;
            } else {
                assign.tickPhase          = static_cast<uint8_t>(in.stableKey % assign.tickInterval);
                assign.shouldTickNow      = ((params.frameIndex + assign.tickPhase) % assign.tickInterval) == 0u;
                assign.interpolateSkipped = (tier == DetailTier::REDUCED) &&
                                            (in.priorityClass == SignificanceClass::CRITICAL || in.priorityClass == SignificanceClass::HERO ||
                                             in.priorityClass == SignificanceClass::GAMEPLAY);
                assign.advanceClockOnly   = false;
            }
            out[idx] = assign;
        }

        return out;
    }

} // namespace sky
