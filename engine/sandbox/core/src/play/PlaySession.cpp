//
// Created on 2026/10/07.
//

#include <editor/core/play/PlaySession.h>

#include <algorithm>
#include <cmath>

namespace sky::editor {

    PlaySession::~PlaySession()
    {
        Stop();
    }

    bool PlaySession::Play()
    {
        if (state == PlayState::Paused) {
            state = PlayState::Playing;
            return true;
        }
        if (state == PlayState::Playing) {
            return false;
        }

        sky::WorldPtr runtime = factory ? factory() : nullptr;
        if (runtime == nullptr) {
            return false;
        }
        world = std::move(runtime);
        world->StartSimulation();
        time  = 0.0f;
        state = PlayState::Playing;
        return true;
    }

    bool PlaySession::Pause()
    {
        if (state != PlayState::Playing) {
            return false;
        }
        state = PlayState::Paused;
        return true;
    }

    bool PlaySession::Stop()
    {
        if (state == PlayState::Editing) {
            return false;
        }
        if (world != nullptr) {
            world->StopSimulation();
        }
        world = nullptr;
        time  = 0.0f;
        state = PlayState::Editing;
        return true;
    }

    bool PlaySession::Step(float seconds, float fixedDt)
    {
        if (!std::isfinite(seconds) || seconds <= 0.0f || seconds > kMaxStepSeconds || !std::isfinite(fixedDt) ||
            fixedDt < kMinStepFixedDt || fixedDt > kMaxStepFixedDt ||
            seconds > fixedDt * static_cast<float>(kMaxStepIterations) + 1e-4f) {
            return false;
        }
        if (state == PlayState::Editing && !Play()) {
            return false;
        }
        if (world == nullptr) {
            return false;
        }
        float    remaining = seconds;
        uint32_t steps     = 0;
        while (remaining > 1e-6f && steps < kMaxStepIterations) {
            const float dt = std::min(fixedDt, remaining);
            time += dt;
            world->Tick(dt);
            remaining -= dt;
            ++steps;
        }
        state = PlayState::Paused;
        return true;
    }

    void PlaySession::Tick(float delta)
    {
        if (state != PlayState::Playing || world == nullptr) {
            return;
        }
        time += delta;
        world->Tick(delta);
    }

} // namespace sky::editor
