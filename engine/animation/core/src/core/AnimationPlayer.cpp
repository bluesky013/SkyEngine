#include <animation/core/AnimationPlayer.h>

#include <algorithm>
#include <cmath>

namespace sky {

    void AnimationSequencePlayer::SetClip(const AnimClipPtr &inClip)
    {
        clip        = inClip;
        currentTime = 0.f;
        elapsedTime = 0.0;
        atStartZero = true;
    }

    bool AnimationSequencePlayer::SetPlayRate(float rate) noexcept
    {
        if (!std::isfinite(rate) || rate < 0.f) {
            return false;
        }
        playRate = rate;
        return true;
    }

    void AnimationSequencePlayer::Stop() noexcept
    {
        playing     = false;
        currentTime = 0.f;
        elapsedTime = 0.0;
        atStartZero = true;
    }

    bool AnimationSequencePlayer::Seek(float timeSeconds) noexcept
    {
        if (!clip || !std::isfinite(timeSeconds)) {
            return false;
        }
        const float duration = GetDuration();
        currentTime          = std::clamp(timeSeconds, 0.f, duration);
        elapsedTime          = static_cast<double>(currentTime);
        atStartZero          = (currentTime == 0.f);
        return true;
    }

    AnimPlaybackAdvanceResult AnimationSequencePlayer::Advance(float                      deltaTime,
                                                               float                      weight,
                                                               const Uuid                &sourceId,
                                                               animation::AnimEventQueue *outEvents)
    {
        AnimPlaybackAdvanceResult res;
        res.prevTime = currentTime;
        res.currTime = currentTime;

        if (!clip || !playing || !std::isfinite(deltaTime) || deltaTime <= 0.f) {
            return res;
        }

        const float duration = clip->GetDuration();
        if (duration <= 0.f) {
            playing        = false;
            res.reachedEnd = true;
            return res;
        }
        if (playRate <= 0.f) {
            return res;
        }

        const double step = static_cast<double>(deltaTime) * static_cast<double>(playRate);
        elapsedTime += step;

        const double rawNext = static_cast<double>(currentTime) + step;
        if (loop) {
            const double wrapped = std::fmod(rawNext, static_cast<double>(duration));
            res.loopedWrap       = (rawNext >= static_cast<double>(duration));
            currentTime          = static_cast<float>(wrapped < 0.0 ? wrapped + duration : wrapped);
        } else {
            if (rawNext >= static_cast<double>(duration)) {
                currentTime    = duration;
                playing        = false;
                res.reachedEnd = true;
            } else {
                currentTime = static_cast<float>(rawNext);
            }
        }
        res.currTime = currentTime;

        if (outEvents != nullptr && !clip->GetEvents().empty()) {
            animation::CollectCrossedClipMarkers(
                clip->GetEvents(), res.prevTime, res.currTime, duration, res.loopedWrap, atStartZero, weight, sourceId, *outEvents);
        }
        atStartZero = false;
        return res;
    }

} // namespace sky
