#include <animation/core/AnimationEvent.h>

#include <algorithm>

namespace sky::animation {

    void CollectCrossedClipMarkers(const std::vector<AnimEventMarker> &markers,
                                   float                               prevTime,
                                   float                               currTime,
                                   float                               duration,
                                   bool                                loopedWrap,
                                   bool                                includeStartAtZero,
                                   float                               weight,
                                   const Uuid                         &sourceId,
                                   AnimEventQueue                     &outQueue)
    {
        if (markers.empty() || duration <= 0.f) {
            return;
        }
        auto emitRange = [&](float fromExclusive, float toInclusive, bool inclusiveLower) {
            for (const auto &m : markers) {
                const bool afterStart = inclusiveLower ? (m.time >= fromExclusive) : (m.time > fromExclusive);
                if (afterStart && m.time <= toInclusive) {
                    AnimFiredEvent ev;
                    ev.kind        = AnimEventKind::ClipMarker;
                    ev.name        = m.name;
                    ev.time        = m.time;
                    ev.weight      = weight;
                    ev.sourceId    = sourceId;
                    ev.payloadJson = m.payloadJson;
                    outQueue.Push(std::move(ev));
                }
            }
        };

        if (loopedWrap) {
            emitRange(prevTime, duration, includeStartAtZero);
            emitRange(0.f, currTime, true);
        } else if (currTime > prevTime || (includeStartAtZero && currTime >= prevTime)) {
            emitRange(prevTime, currTime, includeStartAtZero);
        }
    }

} // namespace sky::animation
