//
// Created on 2026/12/13.
//

#pragma once

#include <network/prediction/PredictionTypes.h>
#include <network/prediction/RewindHistoryBuffer.h>

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sky::net {

    struct LagCompVolume {
        enum class Shape : uint8_t {
            Sphere = 0,
            Aabb,
            Count
        };

        Shape          shape       = Shape::Sphere;
        float          radius      = 0.5f;
        PredictionVec3 halfExtents = {0.5f, 1.0f, 0.5f};
    };

    struct LagCompHit {
        ReplicatedEntityId entity         = 0;
        float              distance       = 0.0f;
        PredictionVec3     hitPoint;
        PredictionVec3     rewoundCenter;
        double             rewoundTimeSec = 0.0;
    };

    // Server-side lag compensation query engine over bounded historical entity volumes.
    class LagCompensationSystem {
    public:
        explicit LagCompensationSystem(double maxRewindWindowSec = 0.25);
        explicit LagCompensationSystem(const RewindHistoryBuffer *externalHistory);

        // Binds an external history buffer (e.g. PredictionHost::GetRewindHistory()) to avoid double recording.
        void BindHistory(const RewindHistoryBuffer *externalHistory) { sharedHistory = externalHistory; }

        void   SetMaxRewindWindowSeconds(double seconds);
        double GetMaxRewindWindowSeconds() const { return ActiveHistory().GetMaxWindowSeconds(); }

        void RegisterEntity(ReplicatedEntityId entity, const LagCompVolume &volume);
        void UnregisterEntity(ReplicatedEntityId entity);
        void RecordPose(ReplicatedEntityId entity, double serverTimeSec, const PredictionVec3 &position);

        // Computes clamped rewind timestamp: [serverNowSec - maxWindow, serverNowSec].
        double ComputeRewindTime(double serverNowSec, uint32_t clientRttMs,
                                 double clientInterpDelaySec = 0.0) const;

        bool RaycastRewound(const PredictionVec3 &origin, const PredictionVec3 &direction, float maxDistance,
                            double queryTimeSec, ReplicatedEntityId excludeEntity, LagCompHit &outHit) const;

        size_t SphereOverlapRewound(const PredictionVec3 &center, float radius, double queryTimeSec,
                                    ReplicatedEntityId excludeEntity, std::vector<LagCompHit> &outHits) const;

        const RewindHistoryBuffer &History() const { return ActiveHistory(); }
        void                       Clear();

    private:
        const RewindHistoryBuffer &ActiveHistory() const { return sharedHistory != nullptr ? *sharedHistory : ownedHistory; }

        RewindHistoryBuffer                                  ownedHistory;
        const RewindHistoryBuffer                           *sharedHistory = nullptr;
        std::unordered_map<ReplicatedEntityId, LagCompVolume> volumes;
    };

} // namespace sky::net
