//
// Created on 2026/12/13.
//

#pragma once

#include <network/prediction/AdaptiveInterpolation.h>
#include <network/prediction/IPredictedEntity.h>
#include <network/prediction/PredictionHost.h>
#include <network/replication/IReplicationSource.h>

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace sky::net {

    // Embeds lastProcessedInputSeq into snapshots, routing local entities to PredictionHost and remote ones to interpolation.
    class PredictedReplicationRecord final : public IReplicationRecord {
    public:
        using ClockFn       = std::function<double()>;
        using InterpolateFn = std::function<bool(std::span<const uint8_t>, std::span<const uint8_t>, double,
                                                 IPredictedEntity &)>;

        PredictedReplicationRecord(ReplicatedEntityId entityId, ReplicationTypeId typeId, PredictionHost &prediction,
                                   IPredictedEntity &target, ClockFn clock = nullptr,
                                   const AdaptiveInterpolationBuffer::Config &interpConfig = {},
                                   InterpolateFn                              interpolator = nullptr)
            : entity(entityId), type(typeId), predictionHost(prediction), targetEntity(target),
              clockFn(std::move(clock)), interpBuffer(interpConfig), interpolateFn(std::move(interpolator))
        {
        }

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return type; }
        uint32_t           FieldCount() const override { return 0; }
        uint32_t           Revision() const override { return revision; }

        void MarkDirty() { ++revision; }

        void Encode(std::vector<uint8_t> &out) const override
        {
            std::vector<uint8_t> state;
            targetEntity.CapturePredictedState(state);
            const InputSequence lastInput = predictionHost.GetLastProcessedInput(entity);
            PredictionCodec::EncodeSnapshotRecord(lastInput, state, out);
        }

        void Apply(std::span<const uint8_t> data) override { (void)TryApply(data); }

        bool TryApply(std::span<const uint8_t> data) override
        {
            InputSequence            lastInput = 0;
            std::span<const uint8_t> state;
            if (!PredictionCodec::DecodeSnapshotRecord(data, lastInput, state)) {
                return false;
            }
            if (predictionHost.IsLocallyPredicted(entity)) {
                return predictionHost.OnAuthoritativeSnapshot(entity, lastInput, state);
            }
            const double now = clockFn ? clockFn()
                                       : (static_cast<double>(++fallbackClockTicks) *
                                          predictionHost.GetConfig().fixedDeltaSeconds);
            interpBuffer.Push(now, state);
            if (!ApplyRemoteInterpolation(now)) {
                return false;
            }
            ++remoteSamplesApplied;
            return true;
        }

        // Applies interpolated remote state for render time nowSeconds using previous/current snapshots.
        bool ApplyRemoteInterpolation(double nowSeconds)
        {
            if (predictionHost.IsLocallyPredicted(entity) || !interpBuffer.HasCurrent()) {
                return false;
            }
            if (!interpBuffer.HasPrevious()) {
                return targetEntity.RestorePredictedState(interpBuffer.Current());
            }
            const double alpha = interpBuffer.Alpha(nowSeconds);
            if (interpolateFn) {
                return interpolateFn(interpBuffer.Previous(), interpBuffer.Current(), alpha, targetEntity);
            }
            return targetEntity.RestorePredictedState(alpha < 0.5 ? interpBuffer.Previous() : interpBuffer.Current());
        }

        const AdaptiveInterpolationBuffer &InterpolationBuffer() const { return interpBuffer; }
        uint64_t                           RemoteSamplesApplied() const { return remoteSamplesApplied; }

    private:
        ReplicatedEntityId          entity = 0;
        ReplicationTypeId           type   = 0;
        PredictionHost             &predictionHost;
        IPredictedEntity           &targetEntity;
        ClockFn                     clockFn;
        AdaptiveInterpolationBuffer interpBuffer;
        InterpolateFn               interpolateFn;
        uint32_t                    revision             = 0;
        uint64_t                    fallbackClockTicks   = 0;
        uint64_t                    remoteSamplesApplied = 0;
    };

} // namespace sky::net
