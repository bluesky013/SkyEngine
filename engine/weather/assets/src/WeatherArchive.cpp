//
// Created on 2026/11/10.
//

#include <weather/assets/WeatherArchive.h>

#include <framework/serialization/BinaryArchive.h>

namespace sky::weather {
    namespace {
        constexpr uint32_t PRESET_MAGIC          = 0x57505253;
        constexpr uint32_t CHECKPOINT_MAGIC      = 0x57434b50;
        constexpr uint32_t PRESET_VERSION        = 1;
        constexpr uint32_t CHECKPOINT_VERSION_V1 = 1;
        constexpr uint32_t CHECKPOINT_VERSION    = 2;

        void SaveState(BinaryOutputArchive &archive, const WeatherState &value)
        {
            archive.SaveValue(value.temperature);
            archive.SaveValue(value.humidity);
            archive.SaveValue(value.wind.x);
            archive.SaveValue(value.wind.y);
            archive.SaveValue(value.wind.z);
            archive.SaveValue(value.rainRate);
            archive.SaveValue(value.snowRate);
            archive.SaveValue(value.cloudCoverage);
            archive.SaveValue(value.extinction);
        }
        void LoadState(BinaryInputArchive &archive, WeatherState &value)
        {
            archive.LoadValue(value.temperature);
            archive.LoadValue(value.humidity);
            archive.LoadValue(value.wind.x);
            archive.LoadValue(value.wind.y);
            archive.LoadValue(value.wind.z);
            archive.LoadValue(value.rainRate);
            archive.LoadValue(value.snowRate);
            archive.LoadValue(value.cloudCoverage);
            archive.LoadValue(value.extinction);
        }
        bool ReadHeader(BinaryInputArchive &archive, uint32_t expectedMagic, uint32_t &outVersion)
        {
            uint32_t magic = 0, version = 0;
            archive.LoadValue(magic);
            archive.LoadValue(version);
            if (!archive.IsValid() || magic != expectedMagic)
                return false;
            outVersion = version;
            return true;
        }
        WeatherStatus Invalid(BinaryInputArchive &archive)
        {
            archive.Invalidate();
            return WeatherError{WeatherErrorCode::INCOMPATIBLE, "Invalid, truncated or unsupported Weather payload"};
        }
        WeatherStatus WriteResult(const BinaryOutputArchive &archive)
        {
            if (!archive.IsValid())
                return WeatherError{WeatherErrorCode::INCOMPATIBLE, "Weather archive write failed"};
            return {};
        }
    } // namespace

    WeatherStatus SaveWeatherPreset(BinaryOutputArchive &archive, const WeatherState &value)
    {
        if (const auto error = ValidateWeatherState(value))
            return error;
        archive.SaveValue(PRESET_MAGIC);
        archive.SaveValue(PRESET_VERSION);
        SaveState(archive, value);
        return WriteResult(archive);
    }

    WeatherStatus LoadWeatherPreset(BinaryInputArchive &archive, WeatherState &out)
    {
        uint32_t version = 0;
        if (!ReadHeader(archive, PRESET_MAGIC, version) || version != PRESET_VERSION)
            return Invalid(archive);
        WeatherState value;
        LoadState(archive, value);
        if (!archive.IsValid() || ValidateWeatherState(value))
            return Invalid(archive);
        out = value;
        return {};
    }

    WeatherStatus SaveWeatherCheckpoint(BinaryOutputArchive &archive, const WeatherCheckpoint &value)
    {
        if (const auto error = ValidateWeatherCheckpoint(value))
            return error;
        archive.SaveValue(CHECKPOINT_MAGIC);
        archive.SaveValue(CHECKPOINT_VERSION);
        SaveState(archive, value.config.initial);
        archive.SaveValue(value.config.stepSeconds);
        archive.SaveValue(value.config.daySeconds);
        archive.SaveValue(value.config.timeScale);
        archive.SaveValue(value.config.maxSteps);
        archive.SaveValue(value.config.commandCapacity);
        archive.SaveValue(uint32_t(value.config.paused));
        SaveState(archive, value.source);
        SaveState(archive, value.target);
        archive.SaveValue(value.simulationSeconds);
        archive.SaveValue(value.transitionStart);
        archive.SaveValue(value.transitionDuration);
        archive.SaveValue(value.timeDebt);
        archive.SaveValue(value.timeScale);
        archive.SaveValue(value.tick);
        archive.SaveValue(value.nextCommandId);
        archive.SaveValue(static_cast<uint32_t>(value.layers.size()));
        for (const auto &layer : value.layers) {
            archive.SaveValue(layer.id);
            archive.SaveValue(layer.priority);
            archive.SaveValue(layer.sourceWeight);
            archive.SaveValue(layer.targetWeight);
            archive.SaveValue(layer.fadeStart);
            archive.SaveValue(layer.fadeDuration);
            SaveState(archive, layer.state);
        }
        archive.SaveValue(uint32_t(value.paused));
        return WriteResult(archive);
    }

    WeatherStatus LoadWeatherCheckpoint(BinaryInputArchive &archive, WeatherCheckpoint &out)
    {
        uint32_t version = 0;
        if (!ReadHeader(archive, CHECKPOINT_MAGIC, version) || (version != CHECKPOINT_VERSION_V1 && version != CHECKPOINT_VERSION))
            return Invalid(archive);
        WeatherCheckpoint value;
        uint32_t          initialPaused = 0, paused = 0;
        LoadState(archive, value.config.initial);
        archive.LoadValue(value.config.stepSeconds);
        archive.LoadValue(value.config.daySeconds);
        archive.LoadValue(value.config.timeScale);
        archive.LoadValue(value.config.maxSteps);
        archive.LoadValue(value.config.commandCapacity);
        archive.LoadValue(initialPaused);
        LoadState(archive, value.source);
        LoadState(archive, value.target);
        archive.LoadValue(value.simulationSeconds);
        archive.LoadValue(value.transitionStart);
        archive.LoadValue(value.transitionDuration);
        archive.LoadValue(value.timeDebt);
        archive.LoadValue(value.timeScale);
        archive.LoadValue(value.tick);
        archive.LoadValue(value.nextCommandId);
        if (version == CHECKPOINT_VERSION) {
            uint32_t layerCount = 0;
            archive.LoadValue(layerCount);
            if (!archive.IsValid() || layerCount > WeatherLimits::MAX_LAYERS)
                return Invalid(archive);
            value.layers.resize(layerCount);
            for (auto &layer : value.layers) {
                archive.LoadValue(layer.id);
                archive.LoadValue(layer.priority);
                archive.LoadValue(layer.sourceWeight);
                archive.LoadValue(layer.targetWeight);
                archive.LoadValue(layer.fadeStart);
                archive.LoadValue(layer.fadeDuration);
                LoadState(archive, layer.state);
                if (!archive.IsValid())
                    return Invalid(archive);
            }
        }
        archive.LoadValue(paused);
        if (!archive.IsValid() || initialPaused > 1 || paused > 1 || ValidateWeatherCheckpoint(value))
            return Invalid(archive);
        value.config.paused = initialPaused != 0;
        value.paused        = paused != 0;
        out                 = std::move(value);
        return {};
    }
} // namespace sky::weather
