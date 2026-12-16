//
// Created on 2026/11/10.
//

#include <weather/WeatherSession.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace sky::weather {
    namespace {
        void SortVolumes(std::vector<WeatherVolume> &volumes)
        {
            std::sort(volumes.begin(), volumes.end(), [](const WeatherVolume &lhs, const WeatherVolume &rhs) {
                if (lhs.priority != rhs.priority)
                    return lhs.priority < rhs.priority;
                return lhs.id < rhs.id;
            });
        }

        void PruneClearedLayers(std::vector<WeatherLayerState> &layers, double simulationSeconds)
        {
            std::erase_if(layers, [simulationSeconds](const WeatherLayerState &layer) {
                if (layer.targetWeight > 0.f)
                    return false;
                if (layer.fadeDuration <= 0.0)
                    return true;
                return simulationSeconds >= layer.fadeStart + layer.fadeDuration;
            });
        }
    } // namespace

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
        state.layers.clear();
        volumes.clear();
        stamp.world      = world;
        stamp.generation = generation;
        ready            = true;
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
        } else if (command.type == WeatherCommandType::SET_LAYER) {
            if (command.layerId.empty() || command.layerId.size() > WeatherLimits::MAX_LAYER_ID_LENGTH ||
                command.layerId.find('\0') != std::string::npos)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather layer command requires a valid layer id"};
            if (!std::isfinite(command.weight) || command.weight < 0.f || command.weight > 1.f)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather layer weight must be in [0, 1]"};
            if (command.value > WeatherLimits::MAX_TRANSITION_SECONDS)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather layer fade duration exceeds its supported range"};
            if (const auto error = ValidateWeatherState(command.target))
                return *error;
        } else if (command.type == WeatherCommandType::CLEAR_LAYER) {
            if (command.layerId.empty() || command.layerId.size() > WeatherLimits::MAX_LAYER_ID_LENGTH ||
                command.layerId.find('\0') != std::string::npos)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather clear-layer command requires a valid layer id"};
            if (command.value > WeatherLimits::MAX_TRANSITION_SECONDS)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather layer fade duration exceeds its supported range"};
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
        std::vector<WeatherCommandCompletion> batchCompletions;
        batchCompletions.reserve(pending.size());
        WeatherStatus commandError;
        for (const auto &[id, command] : pending) {
            bool applied = true;
            switch (command.type) {
            case WeatherCommandType::TRANSITION:
                next.source             = EvaluateBaseWeather(next);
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
            case WeatherCommandType::SET_LAYER: {
                auto found = std::find_if(next.layers.begin(), next.layers.end(),
                                          [&](const WeatherLayerState &entry) { return entry.id == command.layerId; });
                if (found != next.layers.end()) {
                    found->sourceWeight = EvaluateWeatherLayerWeight(*found, next.simulationSeconds);
                    found->targetWeight = command.weight;
                    found->fadeStart    = next.simulationSeconds;
                    found->fadeDuration = command.value;
                    found->priority     = command.priority;
                    found->state        = command.target;
                } else {
                    if (next.layers.size() >= WeatherLimits::MAX_LAYERS)
                        PruneClearedLayers(next.layers, next.simulationSeconds);
                    if (next.layers.size() >= WeatherLimits::MAX_LAYERS) {
                        applied = false;
                        if (!commandError)
                            commandError = WeatherError{WeatherErrorCode::CAPACITY, "Weather active layer capacity is exhausted"};
                        break;
                    }
                    WeatherLayerState layer;
                    layer.id           = command.layerId;
                    layer.priority     = command.priority;
                    layer.sourceWeight = command.value > 0.0 ? 0.f : command.weight;
                    layer.targetWeight = command.weight;
                    layer.fadeStart    = next.simulationSeconds;
                    layer.fadeDuration = command.value;
                    layer.state        = command.target;
                    next.layers.push_back(std::move(layer));
                }
                break;
            }
            case WeatherCommandType::CLEAR_LAYER: {
                auto found = std::find_if(next.layers.begin(), next.layers.end(),
                                          [&](const WeatherLayerState &entry) { return entry.id == command.layerId; });
                if (found != next.layers.end()) {
                    found->sourceWeight = EvaluateWeatherLayerWeight(*found, next.simulationSeconds);
                    found->targetWeight = 0.f;
                    found->fadeStart    = next.simulationSeconds;
                    found->fadeDuration = command.value;
                }
                break;
            }
            default: break;
            }
            batchCompletions.push_back({id, applied ? WeatherCommandOutcome::APPLIED : WeatherCommandOutcome::CANCELLED});
        }
        PruneClearedLayers(next.layers, next.simulationSeconds);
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
                PruneClearedLayers(advanced.layers, advanced.simulationSeconds);
                advanceError = ValidateWeatherCheckpoint(advanced);
            }
            if (!advanceError)
                next = std::move(advanced);
        }
        if (advanceError)
            advanceError = WeatherError{WeatherErrorCode::CAPACITY, "Weather time increment exceeds the supported time or tick range"};
        if (advanceError && pending.empty())
            return advanceError;
        state               = std::move(next);
        stamp.clockRevision = nextClock;
        completions.insert(completions.end(), batchCompletions.begin(), batchCompletions.end());
        pending.clear();
        Publish();
        return advanceError ? advanceError : commandError;
    }

    WeatherStatus WeatherSession::SetVolumes(std::vector<WeatherVolume> value)
    {
        return SetVolumes(std::move(value), true);
    }

    WeatherStatus WeatherSession::SetVolumes(std::vector<WeatherVolume> value, bool publish)
    {
        if (!ready || stopped)
            return WeatherError{stopped ? WeatherErrorCode::STOPPED : WeatherErrorCode::NOT_READY, "Weather session cannot update volumes"};
        if (value.size() > WeatherVolumeLimits::MAX_VOLUMES)
            return WeatherError{WeatherErrorCode::CAPACITY, "Weather volume count exceeds supported capacity"};
        for (const auto &volume : value) {
            if (const auto error = ValidateWeatherVolume(volume))
                return error;
        }
        if (value.size() > 1) {
            std::vector<Uuid> ids;
            ids.reserve(value.size());
            for (const auto &volume : value)
                ids.push_back(volume.id);
            std::sort(ids.begin(), ids.end());
            if (std::adjacent_find(ids.begin(), ids.end()) != ids.end())
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather volumes contain duplicate ids"};
        }
        SortVolumes(value);
        volumes = std::move(value);
        if (publish)
            Publish();
        return {};
    }

    void WeatherSession::Publish()
    {
        auto next  = std::make_shared<WeatherSnapshot>();
        stamp.tick = state.tick;
        ++stamp.revision;
        next->stamp             = stamp;
        next->state             = EvaluateWeather(state);
        next->volumes           = volumes;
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

    bool WeatherSession::ConsumeCompletion(uint64_t commandId, WeatherCommandOutcome *outOutcome)
    {
        const auto it = std::find_if(completions.begin(), completions.end(),
                                     [commandId](const WeatherCommandCompletion &entry) { return entry.id == commandId; });
        if (it == completions.end())
            return false;
        if (outOutcome)
            *outOutcome = it->outcome;
        completions.erase(it);
        return true;
    }

    WeatherDiagnostics WeatherSession::GetDiagnostics() const
    {
        return {state.timeDebt,
                static_cast<uint32_t>(pending.size()),
                static_cast<uint32_t>(completions.size()),
                ready,
                stopped,
                static_cast<uint32_t>(state.layers.size()),
                static_cast<uint32_t>(volumes.size())};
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
