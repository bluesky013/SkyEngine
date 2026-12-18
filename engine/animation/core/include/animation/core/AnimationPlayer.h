#pragma once

#include <animation/core/AnimationClip.h>
#include <animation/core/AnimationEvent.h>
#include <core/util/Uuid.h>

namespace sky {

    struct AnimPlaybackAdvanceResult {
        float prevTime   = 0.f;
        float currTime   = 0.f;
        bool  loopedWrap = false;
        bool  reachedEnd = false;
    };

    class AnimationSequencePlayer {
    public:
        AnimationSequencePlayer() = default;

        void               SetClip(const AnimClipPtr &inClip);
        const AnimClipPtr &GetClip() const noexcept { return clip; }

        void  SetPlaying(bool inPlaying) noexcept { playing = inPlaying; }
        bool  IsPlaying() const noexcept { return playing; }
        void  SetLoop(bool inLoop) noexcept { loop = inLoop; }
        bool  IsLoop() const noexcept { return loop; }
        bool  SetPlayRate(float rate) noexcept;
        float GetPlayRate() const noexcept { return playRate; }

        float  GetCurrentTime() const noexcept { return currentTime; }
        double GetElapsedTime() const noexcept { return elapsedTime; }
        float  GetDuration() const noexcept { return clip ? clip->GetDuration() : 0.f; }

        void Stop() noexcept;
        bool Seek(float timeSeconds) noexcept;

        // Advances playback clock, optionally collecting crossed clip markers into outEvents.
        AnimPlaybackAdvanceResult Advance(float                     deltaTime,
                                          float                     weight    = 1.f,
                                          const Uuid               &sourceId  = {},
                                          animation::AnimEventQueue *outEvents = nullptr);

    private:
        AnimClipPtr clip;
        float       currentTime = 0.f;
        double      elapsedTime = 0.0;
        float       playRate    = 1.f;
        bool        playing     = true;
        bool        loop        = true;
        bool        atStartZero = true;
    };

} // namespace sky
