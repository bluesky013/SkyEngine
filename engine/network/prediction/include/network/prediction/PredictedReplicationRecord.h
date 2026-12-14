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
        using ClockFn = std::function<double()>;

        PredictedReplicationRecord(ReplicatedEntityId entityId, ReplicationTypeId typeId, PredictionHost &prediction,
                                   IPredictedEntity &target, ClockFn clock = nullptr,
                                   const AdaptiveInterpolationBuffer::Config &interpConfig = {})
            : entity(entityId), type(typeId), predictionHost(prediction), targetEntity(target),
              clockFn(std::move(clock)), interpBuffer(interpConfig)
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

        void Apply(std::span<const uint8_t> data) override
        {
            InputSequence            lastInput = 0;
            std::span<const uint8_t> state;
            if (!PredictionCodec::DecodeSnapshotRecord(data, lastInput, state)) {
                return;
            }
            if (predictionHost.IsLocallyPredicted(entity)) {
                // Locally controlled entity: reconcile and explicitly bypass interpolation.
                predictionHost.OnAuthoritativeSnapshot(entity, lastInput, state);
                return;
            }
            // Remote entity: push to adaptive interpolation buffer and never predict locally.
            const double now = clockFn ? clockFn() : (++fallbackClockTicks * predictionHost.GetConfig().fixedDeltaSeconds);
            interpBuffer.Push(now, state);
            targetEntity.RestorePredictedState(state);
            ++remoteSamplesApplied;
        }

        const AdaptiveInterpolationBuffer &InterpolationBuffer() const { return interpBuffer; }
        uint64_t RemoteSamplesApplied() const { return remoteSamplesApplied; }

    private:
        ReplicatedEntityId          entity = 0;
        ReplicationTypeId           type   = 0;
        PredictionHost             &predictionHost;
        IPredictedEntity           &targetEntity;
        ClockFn                     clockFn;
        AdaptiveInterpolationBuffer interpBuffer;
        uint32_t                    revision             = 0;
        uint64_t                    fallbackClockTicks   = 0;
        uint64_t                    remoteSamplesApplied = 0;
    };

} // namespace sky::net
