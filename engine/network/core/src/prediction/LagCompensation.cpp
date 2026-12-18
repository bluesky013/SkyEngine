//
// Created on 2026/12/13.
//

#include <network/prediction/LagCompensation.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace sky::net {

    namespace {

        bool IsFiniteVec(const PredictionVec3 &v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        float Dot(const PredictionVec3 &a, const PredictionVec3 &b)
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        bool IntersectRaySphere(const PredictionVec3 &origin, const PredictionVec3 &dirUnit, float maxDist,
                                const PredictionVec3 &center, float radius, float &outT)
        {
            if (!std::isfinite(radius) || radius <= 0.0f || !IsFiniteVec(center)) {
                return false;
            }
            const PredictionVec3 oc = origin - center;
            const float          b  = Dot(oc, dirUnit);
            const float          c  = Dot(oc, oc) - radius * radius;
            if (c <= 0.0f) {
                outT = 0.0f;
                return true;
            }
            const float disc = b * b - c;
            if (!std::isfinite(disc) || disc < 0.0f) {
                return false;
            }
            const float sqrtDisc = std::sqrt(disc);
            const float t        = -b - sqrtDisc;
            if (!std::isfinite(t) || t < 0.0f || t > maxDist) {
                return false;
            }
            outT = t;
            return true;
        }

        bool IntersectRayAabb(const PredictionVec3 &origin, const PredictionVec3 &dirUnit, float maxDist,
                              const PredictionVec3 &center, const PredictionVec3 &halfExtents, float &outT)
        {
            if (!IsFiniteVec(center) || !IsFiniteVec(halfExtents)) {
                return false;
            }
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
                float       t0   = (lo - o[axis]) * invD;
                float       t1   = (hi - o[axis]) * invD;
                if (t0 > t1) {
                    std::swap(t0, t1);
                }
                tMin = std::max(tMin, t0);
                tMax = std::min(tMax, t1);
                if (tMin > tMax) {
                    return false;
                }
            }
            if (!std::isfinite(tMin)) {
                return false;
            }
            outT = tMin;
            return true;
        }

        float DistanceSqPointToAabb(const PredictionVec3 &point, const PredictionVec3 &center,
                                    const PredictionVec3 &halfExtents, PredictionVec3 &closestOut)
        {
            const float ex = std::max(0.0f, std::isfinite(halfExtents.x) ? halfExtents.x : 0.0f);
            const float ey = std::max(0.0f, std::isfinite(halfExtents.y) ? halfExtents.y : 0.0f);
            const float ez = std::max(0.0f, std::isfinite(halfExtents.z) ? halfExtents.z : 0.0f);
            closestOut.x   = std::clamp(point.x, center.x - ex, center.x + ex);
            closestOut.y   = std::clamp(point.y, center.y - ey, center.y + ey);
            closestOut.z   = std::clamp(point.z, center.z - ez, center.z + ez);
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
        if (sharedHistory != nullptr) {
            return;
        }
        ownedHistory.Record(entity, serverTimeSec, position);
    }

    double LagCompensationSystem::ComputeRewindTime(double serverNowSec, uint32_t clientRttMs,
                                                    double clientInterpDelaySec) const
    {
        if (!std::isfinite(serverNowSec)) {
            return 0.0;
        }
        const double halfRttSec = 0.5 * static_cast<double>(clientRttMs) / 1000.0;
        const double interpSec  = (std::isfinite(clientInterpDelaySec) && clientInterpDelaySec > 0.0)
                                      ? clientInterpDelaySec
                                      : 0.0;
        const double rawTarget  = serverNowSec - halfRttSec - interpSec;
        const double minAllowed = serverNowSec - ActiveHistory().GetMaxWindowSeconds();
        return std::clamp(rawTarget, minAllowed, serverNowSec);
    }

    bool LagCompensationSystem::RaycastRewound(const PredictionVec3 &origin, const PredictionVec3 &direction,
                                               float maxDistance, double queryTimeSec,
                                               ReplicatedEntityId excludeEntity, LagCompHit &outHit) const
    {
        if (!IsFiniteVec(origin) || !IsFiniteVec(direction) || !std::isfinite(maxDistance) || maxDistance <= 0.0f ||
            !std::isfinite(queryTimeSec)) {
            return false;
        }
        const float dirLen = direction.Length();
        if (!std::isfinite(dirLen) || dirLen <= 1e-6f) {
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
        if (!IsFiniteVec(center) || !std::isfinite(radius) || radius < 0.0f || !std::isfinite(queryTimeSec)) {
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
                const float volR     = std::isfinite(volume.radius) ? std::max(0.0f, volume.radius) : 0.0f;
                const float combined = radius + volR;
                const float distSq   = (rewoundCenter - center).LengthSquared();
                if (std::isfinite(distSq) && distSq <= combined * combined) {
                    overlapped = true;
                    dist       = std::sqrt(distSq);
                    hitPt      = rewoundCenter;
                }
            } else if (volume.shape == LagCompVolume::Shape::Aabb) {
                const float distSq = DistanceSqPointToAabb(center, rewoundCenter, volume.halfExtents, hitPt);
                if (std::isfinite(distSq) && distSq <= radius * radius) {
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
