//
// Created on 2026/11/10.
//

#include <weather/WeatherSession.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace sky::weather {
    WeatherStatus WeatherSession::Init(const WeatherConfig &config, const Uuid &world, uint64_t generation)
    {
        if (ready)
            return WeatherError{WeatherErrorCode::BUSY, "A Weather session cannot be initialized twice"};
        if (const auto error = ValidateWeatherConfig(config))
            return error;
        if (!world || generation == 0)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather requires a World identity and nonzero generation"};
        state.config = config;
        state.source = state.target = config.initial;
        state.timeScale             = config.timeScale;
        state.paused                = config.paused;
        stamp.world                 = world;
        stamp.generation            = generation;
        ready                       = true;
        Publish();
        return {};
    }

    WeatherResult<uint64_t> WeatherSession::Enqueue(const WeatherCommand &command)
    {
        if (!ready || stopped)
            return WeatherError{stopped ? WeatherErrorCode::STOPPED : WeatherErrorCode::NOT_READY, "Weather session is not accepting commands"};
        if (static_cast<uint32_t>(command.type) >= static_cast<uint32_t>(WeatherCommandType::END) || !std::isfinite(command.value) ||
            command.value < 0.0)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid Weather command type or value"};
        if (command.type == WeatherCommandType::TRANSITION) {
            if (const auto error = ValidateWeatherState(command.target))
                return *error;
            if (command.value > WeatherLimits::MAX_TRANSITION_SECONDS)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather transition duration exceeds its supported range"};
        }
        if ((command.type == WeatherCommandType::SEEK && command.value > WeatherLimits::MAX_SIMULATION_SECONDS) ||
            (command.type == WeatherCommandType::SET_TIME_SCALE && command.value > WeatherLimits::MAX_TIME_SCALE))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather command value exceeds its supported range"};
        if (pending.size() + completions.size() >= state.config.commandCapacity || state.nextCommandId >= WeatherLimits::MAX_COMMAND_ID)
            return WeatherError{WeatherErrorCode::CAPACITY, "Weather command or completion capacity is exhausted"};
        const auto id = state.nextCommandId++;
        pending.emplace_back(id, command);
        return id;
    }

    WeatherStatus WeatherSession::Advance(double elapsedSeconds, bool advanceTime)
    {
        if (!ready || stopped)
            return WeatherError{stopped ? WeatherErrorCode::STOPPED : WeatherErrorCode::NOT_READY, "Weather session cannot advance"};
        if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0.0 || elapsedSeconds > WeatherLimits::MAX_ELAPSED_SECONDS)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather elapsed time must be finite and between zero and 1000000 seconds"};
        auto next      = state;
        auto nextClock = stamp.clockRevision;
        for (const auto &[id, command] : pending) {
            switch (command.type) {
            case WeatherCommandType::TRANSITION:
                next.source             = EvaluateWeather(next);
                next.target             = command.target;
                next.transitionStart    = next.simulationSeconds;
                next.transitionDuration = command.value;
                break;
            case WeatherCommandType::PAUSE: next.paused = true; break;
            case WeatherCommandType::RESUME: next.paused = false; break;
            case WeatherCommandType::SET_TIME_SCALE: next.timeScale = command.value; break;
            case WeatherCommandType::SEEK:
                next.simulationSeconds = command.value;
                next.timeDebt          = 0.0;
                ++nextClock;
                break;
            default: break;
            }
        }
        if (const auto error = ValidateWeatherCheckpoint(next))
            return error;

        WeatherStatus advanceError;
        if (advanceTime && !next.paused) {
            auto advanced = next;
            advanced.timeDebt += elapsedSeconds * advanced.timeScale;
            advanceError = ValidateWeatherCheckpoint(advanced);
            if (!advanceError) {
                uint32_t   steps         = 0;
                const auto stepTolerance = advanced.config.stepSeconds * 8.0 * std::numeric_limits<double>::epsilon();
                while (steps < advanced.config.maxSteps && advanced.timeDebt >= advanced.config.stepSeconds - stepTolerance) {
                    advanced.timeDebt = std::max(0.0, advanced.timeDebt - advanced.config.stepSeconds);
                    advanced.simulationSeconds += advanced.config.stepSeconds;
                    ++advanced.tick;
                    ++steps;
                }
                advanceError = ValidateWeatherCheckpoint(advanced);
            }
            if (!advanceError)
                next = std::move(advanced);
        }
        if (advanceError)
            advanceError = WeatherError{WeatherErrorCode::CAPACITY, "Weather time increment exceeds the supported time or tick range"};
        if (advanceError && pending.empty())
            return advanceError;
        state               = next;
        stamp.clockRevision = nextClock;
        for (const auto &[id, command] : pending)
            completions.push_back({id, WeatherCommandOutcome::APPLIED});
        pending.clear();
        Publish();
        return advanceError;
    }

    void WeatherSession::Publish()
    {
        auto next  = std::make_shared<WeatherSnapshot>();
        stamp.tick = state.tick;
        ++stamp.revision;
        next->stamp             = stamp;
        next->state             = EvaluateWeather(state);
        next->simulationSeconds = state.simulationSeconds;
        next->day               = static_cast<uint64_t>(state.simulationSeconds / state.config.daySeconds);
        next->daySeconds        = state.config.daySeconds;
        next->secondsWithinDay  = std::fmod(state.simulationSeconds, state.config.daySeconds);
        next->paused            = state.paused;
        next->stopped           = stopped;
        std::shared_ptr<const WeatherSnapshot> nextSnapshot = std::move(next);
        {
            std::lock_guard<std::mutex> lock(publishedMutex);
            published.swap(nextSnapshot);
        }
    }

    void WeatherSession::Stop()
    {
        if (!ready || stopped)
            return;
        stopped = true;
        for (const auto &[id, command] : pending)
            completions.push_back({id, WeatherCommandOutcome::CANCELLED});
        pending.clear();
        Publish();
    }

    std::shared_ptr<const WeatherSnapshot> WeatherSession::AcquireSnapshot() const
    {
        std::lock_guard<std::mutex> lock(publishedMutex);
        return published;
    }

    std::vector<WeatherCommandCompletion> WeatherSession::DrainCompletions()
    {
        std::vector<WeatherCommandCompletion> result;
        result.swap(completions);
        return result;
    }

    WeatherDiagnostics WeatherSession::GetDiagnostics() const
    {
        return {state.timeDebt, static_cast<uint32_t>(pending.size()), static_cast<uint32_t>(completions.size()), ready, stopped};
    }

    WeatherStatus WeatherSession::Save(WeatherCheckpoint &out) const
    {
        if (!ready || stopped)
            return WeatherError{WeatherErrorCode::NOT_READY, "Weather checkpoint requires a live initialized session"};
        if (!pending.empty() || !completions.empty())
            return WeatherError{WeatherErrorCode::BUSY, "Drain Weather commands and completions before checkpointing"};
        out = state;
        return {};
    }

    WeatherStatus WeatherSession::Restore(const WeatherCheckpoint &value)
    {
        if (!ready || stopped)
            return WeatherError{WeatherErrorCode::NOT_READY, "Weather restore requires a live initialized session"};
        if (!pending.empty() || !completions.empty())
            return WeatherError{WeatherErrorCode::BUSY, "Drain Weather commands and completions before restoring"};
        if (const auto error = ValidateWeatherCheckpoint(value))
            return error;
        const auto nextId   = std::max(state.nextCommandId, value.nextCommandId);
        state               = value;
        state.nextCommandId = nextId;
        ++stamp.clockRevision;
        Publish();
        return {};
    }
} // namespace sky::weather
