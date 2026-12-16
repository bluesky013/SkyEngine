//
// Created on 2026/12/13.
//

#pragma once

#include <framework/asset/Asset.h>
#include <framework/serialization/SerializationContext.h>
#include <weather/WeatherSnapshot.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace sky::weather {
    inline constexpr uint32_t WEATHER_PRESET_SOURCE_VERSION   = 1;
    inline constexpr size_t   MAX_WEATHER_PRESET_SOURCE_BYTES = 256u * 1024u;

    struct WeatherPresetSourceData {
        uint32_t     version = WEATHER_PRESET_SOURCE_VERSION;
        WeatherState state;
    };

    struct WeatherPresetAssetData {
        uint32_t     version    = WEATHER_PRESET_SOURCE_VERSION;
        uint64_t     sourceHash = 0;
        WeatherState state;
        bool         valid = false;

        void Save(BinaryOutputArchive &archive) const;
        void Load(BinaryInputArchive &archive);
        bool IsLoadValid() const noexcept
        {
            return valid;
        }
    };

    class WeatherPresetAsset final : public RefObject {};

    bool ParseWeatherPresetSource(std::string_view text, WeatherPresetSourceData &out, std::string &error);
    bool WriteWeatherPresetSource(const WeatherPresetSourceData &in, std::string &out);

    void RegisterWeatherAssets(SerializationContext *context);

    // Loads a cooked WeatherPresetAsset product via AssetManager; never overwrites `out` on failure.
    bool LoadWeatherPresetAsset(const Uuid &id, WeatherState &out, std::string &error);
} // namespace sky::weather

namespace sky {
    template <>
    struct AssetTraits<weather::WeatherPresetAsset> {
        using DataType                                   = weather::WeatherPresetAssetData;
        static constexpr std::string_view ASSET_TYPE     = "WeatherPreset";
        static constexpr SerializeType    SERIALIZE_TYPE = SerializeType::BIN;
    };
} // namespace sky
