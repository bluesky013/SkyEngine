#pragma once

#include <core/name/Name.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sky::animation {

    enum class AnimEventKind : uint8_t {
        ClipMarker = 0,
        StateEnter,
        StateExit,
        TransitionStart,
        END
    };

    constexpr bool IsValidAnimEventKind(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimEventKind::END);
    }

    // Authored time-keyed event marker on an AnimationClip.
    struct AnimEventMarker {
        float       time = 0.f;
        Name        name;
        std::string payloadJson;
    };

    // Runtime fired animation event collected deterministically per instance.
    struct AnimFiredEvent {
        AnimEventKind kind = AnimEventKind::ClipMarker;
        Name          name;
        float         time   = 0.f;
        float         weight = 1.f;
        Uuid          sourceId;
        std::string   payloadJson;
    };

    // Reusable per-instance event buffer (cleared each tick, zero reallocation in steady state).
    struct AnimEventQueue {
        std::vector<AnimFiredEvent> events;

        void Clear() noexcept
        {
            events.clear();
        }
        void Push(AnimFiredEvent ev)
        {
            events.push_back(std::move(ev));
        }
        bool Empty() const noexcept
        {
            return events.empty();
        }
    };

    // Collect markers crossed in (prevTime, currTime] handling loop wrap when looping && currTime < prevTime.
    void CollectCrossedClipMarkers(const std::vector<AnimEventMarker> &markers,
                                   float                               prevTime,
                                   float                               currTime,
                                   float                               duration,
                                   bool                                loopedWrap,
                                   bool                                includeStartAtZero,
                                   float                               weight,
                                   const Uuid                         &sourceId,
                                   AnimEventQueue                     &outQueue);

} // namespace sky::animation
