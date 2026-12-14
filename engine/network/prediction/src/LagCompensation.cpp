//
// Created on 2026/12/13.
//

#include <network/prediction/LagCompensation.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace sky::net {

    namespace {

        float Dot(const PredictionVec3 &a, const PredictionVec3 &b)
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        bool IntersectRaySphere(const PredictionVec3 &origin, const PredictionVec3 &dirUnit, float maxDist,
                                const PredictionVec3 &center, float radius, float &outT)
        {
            if (radius <= 0.0f) {
                return false;
            }
            const PredictionVec3 oc = origin - center;
            const float b = Dot(oc, dirUnit);
            const float c = Dot(oc, oc) - radius * radius;
            if (c <= 0.0f) {
                // Origin is inside the sphere; match IntersectRayAabb by reporting immediate hit at t = 0.
                outT = 0.0f;
                return true;
            }
            const float disc = b * b - c;
            if (disc < 0.0f) {
                return false;
            }
            const float sqrtDisc = std::sqrt(disc);
            const float t = -b - sqrtDisc;
            if (t < 0.0f || t > maxDist) {
                return false;
            }
            outT = t;
            return true;
        }

        bool IntersectRayAabb(const PredictionVec3 &origin, const PredictionVec3 &dirUnit, float maxDist,
                              const PredictionVec3 &center, const PredictionVec3 &halfExtents, float &outT)
        {
            float tMin = 0.0f;
            float tMax = maxDist;

            const float o[3] = {origin.x, origin.y, origin.z};
            const float d[3] = {dirUnit.x, dirUnit.y, dirUnit.z};
            const float c[3] = {center.x, center.y, center.z};
            const float e[3] = {std::max(0.0f, halfExtents.x), std::max(0.0f, halfExtents.y),
                                std::max(0.0f, halfExtents.z)};

            for (int axis = 0; axis < 3; ++axis) {
                const float lo = c[axis] - e[axis];
                const float hi = c[axis] + e[axis];
                if (std::fabs(d[axis]) < 1e-7f) {
                    if (o[axis] < lo || o[axis] > hi) {
                        return false;
                    }
                    continue;
                }
                const float invD = 1.0f / d[axis];
                float t0 = (lo - o[axis]) * invD;
                float t1 = (hi - o[axis]) * invD;
                if (t0 > t1) {
                    std::swap(t0, t1);
                }
                tMin = std::max(tMin, t0);
                tMax = std::min(tMax, t1);
                if (tMin > tMax) {
                    return false;
                }
            }
            outT = tMin;
            return true;
        }

        float DistanceSqPointToAabb(const PredictionVec3 &point, const PredictionVec3 &center,
                                    const PredictionVec3 &halfExtents, PredictionVec3 &closestOut)
        {
            closestOut.x = std::clamp(point.x, center.x - halfExtents.x, center.x + halfExtents.x);
            closestOut.y = std::clamp(point.y, center.y - halfExtents.y, center.y + halfExtents.y);
            closestOut.z = std::clamp(point.z, center.z - halfExtents.z, center.z + halfExtents.z);
            const PredictionVec3 diff = point - closestOut;
            return diff.LengthSquared();
        }

    } // namespace

    LagCompensationSystem::LagCompensationSystem(double maxRewindWindowSec) : ownedHistory(maxRewindWindowSec) {}

    LagCompensationSystem::LagCompensationSystem(const RewindHistoryBuffer *externalHistory)
        : sharedHistory(externalHistory)
    {
    }

    void LagCompensationSystem::SetMaxRewindWindowSeconds(double seconds)
    {
        ownedHistory.SetMaxWindowSeconds(seconds);
    }

    void LagCompensationSystem::RegisterEntity(ReplicatedEntityId entity, const LagCompVolume &volume)
    {
        volumes[entity] = volume;
    }

    void LagCompensationSystem::UnregisterEntity(ReplicatedEntityId entity)
    {
        volumes.erase(entity);
        ownedHistory.RemoveEntity(entity);
    }

    void LagCompensationSystem::RecordPose(ReplicatedEntityId entity, double serverTimeSec,
                                           const PredictionVec3 &position)
    {
        ownedHistory.Record(entity, serverTimeSec, position);
    }

    double LagCompensationSystem::ComputeRewindTime(double serverNowSec, uint32_t clientRttMs,
                                                    double clientInterpDelaySec) const
    {
        const double halfRttSec = 0.5 * static_cast<double>(clientRttMs) / 1000.0;
        const double interpSec  = clientInterpDelaySec > 0.0 ? clientInterpDelaySec : 0.0;
        const double rawTarget  = serverNowSec - halfRttSec - interpSec;
        const double minAllowed = serverNowSec - ActiveHistory().GetMaxWindowSeconds();
        return std::clamp(rawTarget, minAllowed, serverNowSec);
    }

    bool LagCompensationSystem::RaycastRewound(const PredictionVec3 &origin, const PredictionVec3 &direction,
                                               float maxDistance, double queryTimeSec,
                                               ReplicatedEntityId excludeEntity, LagCompHit &outHit) const
    {
        const float dirLen = direction.Length();
        if (dirLen <= 1e-6f || maxDistance <= 0.0f) {
            return false;
        }
        const PredictionVec3 dirUnit = direction * (1.0f / dirLen);

        bool       foundBest = false;
        LagCompHit bestHit;
        bestHit.distance = std::numeric_limits<float>::max();

        for (const auto &[entity, volume] : volumes) {
            if (entity == excludeEntity) {
                continue;
            }
            PredictionVec3 rewoundCenter;
            if (!ActiveHistory().SamplePositionAt(entity, queryTimeSec, rewoundCenter)) {
                continue;
            }
            float hitT = 0.0f;
            bool  hit  = false;
            if (volume.shape == LagCompVolume::Shape::Sphere) {
                hit = IntersectRaySphere(origin, dirUnit, maxDistance, rewoundCenter, volume.radius, hitT);
            } else if (volume.shape == LagCompVolume::Shape::Aabb) {
                hit = IntersectRayAabb(origin, dirUnit, maxDistance, rewoundCenter, volume.halfExtents, hitT);
            }
            if (hit && (!foundBest || hitT < bestHit.distance || (hitT == bestHit.distance && entity < bestHit.entity))) {
                foundBest              = true;
                bestHit.entity         = entity;
                bestHit.distance       = hitT;
                bestHit.hitPoint       = origin + dirUnit * hitT;
                bestHit.rewoundCenter  = rewoundCenter;
                bestHit.rewoundTimeSec = queryTimeSec;
            }
        }

        if (!foundBest) {
            return false;
        }
        outHit = bestHit;
        return true;
    }

    size_t LagCompensationSystem::SphereOverlapRewound(const PredictionVec3 &center, float radius, double queryTimeSec,
                                                       ReplicatedEntityId excludeEntity,
                                                       std::vector<LagCompHit> &outHits) const
    {
        outHits.clear();
        if (radius < 0.0f) {
            return 0u;
        }
        for (const auto &[entity, volume] : volumes) {
            if (entity == excludeEntity) {
                continue;
            }
            PredictionVec3 rewoundCenter;
            if (!ActiveHistory().SamplePositionAt(entity, queryTimeSec, rewoundCenter)) {
                continue;
            }
            bool           overlapped = false;
            float          dist       = 0.0f;
            PredictionVec3 hitPt      = rewoundCenter;

            if (volume.shape == LagCompVolume::Shape::Sphere) {
                const float combined = radius + std::max(0.0f, volume.radius);
                const float distSq   = (rewoundCenter - center).LengthSquared();
                if (distSq <= combined * combined) {
                    overlapped = true;
                    dist       = std::sqrt(distSq);
                    hitPt      = rewoundCenter;
                }
            } else if (volume.shape == LagCompVolume::Shape::Aabb) {
                const float distSq = DistanceSqPointToAabb(center, rewoundCenter, volume.halfExtents, hitPt);
                if (distSq <= radius * radius) {
                    overlapped = true;
                    dist       = std::sqrt(distSq);
                }
            }
            if (overlapped) {
                LagCompHit hit;
                hit.entity         = entity;
                hit.distance       = dist;
                hit.hitPoint       = hitPt;
                hit.rewoundCenter  = rewoundCenter;
                hit.rewoundTimeSec = queryTimeSec;
                outHits.push_back(hit);
            }
        }
        std::sort(outHits.begin(), outHits.end(), [](const LagCompHit &a, const LagCompHit &b) {
            return a.distance != b.distance ? a.distance < b.distance : a.entity < b.entity;
        });
        return outHits.size();
    }

    void LagCompensationSystem::Clear()
    {
        volumes.clear();
        ownedHistory.Clear();
    }

} // namespace sky::net
