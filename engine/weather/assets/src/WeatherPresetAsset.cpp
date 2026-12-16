//
// Created on 2026/12/13.
//

#include <weather/assets/WeatherPresetAsset.h>

#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/PropertyCommon.h>
#include <weather/assets/WeatherArchive.h>

#include <cmath>
#include <limits>
#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

namespace sky::weather {
    namespace {
        constexpr uint32_t ASSET_MAGIC   = 0x57504153; // "WPAS"
        constexpr uint32_t ASSET_VERSION = 1;

        bool ReadFiniteFloat(const rapidjson::Value &obj, const char *key, float &out, std::string &error)
        {
            const auto it = obj.FindMember(key);
            if (it == obj.MemberEnd()) {
                return true;
            }
            if (!it->value.IsNumber() || it->value.IsBool()) {
                error = std::string("Invalid WeatherPreset float field: ") + key;
                return false;
            }
            const double raw = it->value.GetDouble();
            if (!std::isfinite(raw) || std::abs(raw) > static_cast<double>(std::numeric_limits<float>::max())) {
                error = std::string("Non-finite or out-of-range WeatherPreset float field: ") + key;
                return false;
            }
            out = static_cast<float>(raw);
            return true;
        }

        bool ReadWind(const rapidjson::Value &obj, Vector3 &out, std::string &error)
        {
            const auto it = obj.FindMember("wind");
            if (it == obj.MemberEnd()) {
                return true;
            }
            if (it->value.IsArray() && it->value.Size() == 3) {
                for (uint32_t i = 0; i < 3; ++i) {
                    if (!it->value[i].IsNumber() || it->value[i].IsBool()) {
                        error = "Invalid WeatherPreset wind array element";
                        return false;
                    }
                    const double raw = it->value[i].GetDouble();
                    if (!std::isfinite(raw) || std::abs(raw) > static_cast<double>(std::numeric_limits<float>::max())) {
                        error = "Invalid WeatherPreset wind array element";
                        return false;
                    }
                    out.v[i] = static_cast<float>(raw);
                }
                return true;
            }
            if (it->value.IsObject()) {
                Vector3 parsed = out;
                if (!ReadFiniteFloat(it->value, "x", parsed.x, error) || !ReadFiniteFloat(it->value, "y", parsed.y, error) ||
                    !ReadFiniteFloat(it->value, "z", parsed.z, error)) {
                    return false;
                }
                out = parsed;
                return true;
            }
            error = "Invalid WeatherPreset field: wind";
            return false;
        }
    } // namespace

    void WeatherPresetAssetData::Save(BinaryOutputArchive &archive) const
    {
        if (version != WEATHER_PRESET_SOURCE_VERSION) {
            archive.Invalidate();
            return;
        }
        archive.SaveValue(ASSET_MAGIC);
        archive.SaveValue(ASSET_VERSION);
        archive.SaveValue(version);
        archive.SaveValue(sourceHash);
        if (SaveWeatherPreset(archive, state) || !archive.IsValid()) {
            archive.Invalidate();
        }
    }

    void WeatherPresetAssetData::Load(BinaryInputArchive &archive)
    {
        valid          = false;
        uint32_t magic = 0, fileVersion = 0, payloadVersion = 0;
        uint64_t hash = 0;
        archive.LoadValue(magic);
        archive.LoadValue(fileVersion);
        archive.LoadValue(payloadVersion);
        archive.LoadValue(hash);
        if (!archive.IsValid() || magic != ASSET_MAGIC || fileVersion != ASSET_VERSION || payloadVersion != WEATHER_PRESET_SOURCE_VERSION) {
            archive.Invalidate();
            return;
        }
        WeatherState decoded;
        if (LoadWeatherPreset(archive, decoded) || !archive.IsValid()) {
            archive.Invalidate();
            return;
        }
        version    = payloadVersion;
        sourceHash = hash;
        state      = decoded;
        valid      = true;
    }

    bool ParseWeatherPresetSource(std::string_view text, WeatherPresetSourceData &out, std::string &error)
    {
        if (text.empty() || text.size() > MAX_WEATHER_PRESET_SOURCE_BYTES) {
            error = "WeatherPreset source is empty or exceeds size limit";
            return false;
        }
        rapidjson::Document doc;
        doc.Parse(text.data(), text.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            error = "WeatherPreset source is not valid JSON";
            return false;
        }
        WeatherPresetSourceData parsed;
        if (const auto ver = doc.FindMember("version"); ver != doc.MemberEnd()) {
            if (!ver->value.IsUint() || ver->value.GetUint() != WEATHER_PRESET_SOURCE_VERSION) {
                error = "Unsupported WeatherPreset source version";
                return false;
            }
            parsed.version = ver->value.GetUint();
        }
        const rapidjson::Value *stateObj = &doc;
        if (const auto stateIt = doc.FindMember("state"); stateIt != doc.MemberEnd()) {
            if (!stateIt->value.IsObject()) {
                error = "WeatherPreset field 'state' must be an object";
                return false;
            }
            stateObj = &stateIt->value;
        }
        if (!ReadFiniteFloat(*stateObj, "temperature", parsed.state.temperature, error) ||
            !ReadFiniteFloat(*stateObj, "humidity", parsed.state.humidity, error) || !ReadWind(*stateObj, parsed.state.wind, error) ||
            !ReadFiniteFloat(*stateObj, "rainRate", parsed.state.rainRate, error) ||
            !ReadFiniteFloat(*stateObj, "snowRate", parsed.state.snowRate, error) ||
            !ReadFiniteFloat(*stateObj, "cloudCoverage", parsed.state.cloudCoverage, error) ||
            !ReadFiniteFloat(*stateObj, "extinction", parsed.state.extinction, error)) {
            return false;
        }
        if (const auto status = ValidateWeatherState(parsed.state)) {
            error = status->message;
            return false;
        }
        out = parsed;
        error.clear();
        return true;
    }

    bool WriteWeatherPresetSource(const WeatherPresetSourceData &in, std::string &out)
    {
        if (in.version != WEATHER_PRESET_SOURCE_VERSION || ValidateWeatherState(in.state)) {
            return false;
        }
        rapidjson::StringBuffer                          buffer;
        rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
        writer.SetIndent(' ', 2);
        writer.StartObject();
        writer.Key("version");
        writer.Uint(in.version);
        writer.Key("state");
        writer.StartObject();
        writer.Key("temperature");
        writer.Double(in.state.temperature);
        writer.Key("humidity");
        writer.Double(in.state.humidity);
        writer.Key("wind");
        writer.StartArray();
        writer.Double(in.state.wind.x);
        writer.Double(in.state.wind.y);
        writer.Double(in.state.wind.z);
        writer.EndArray();
        writer.Key("rainRate");
        writer.Double(in.state.rainRate);
        writer.Key("snowRate");
        writer.Double(in.state.snowRate);
        writer.Key("cloudCoverage");
        writer.Double(in.state.cloudCoverage);
        writer.Key("extinction");
        writer.Double(in.state.extinction);
        writer.EndObject();
        writer.EndObject();
        out.assign(buffer.GetString(), buffer.GetSize());
        return true;
    }

    void RegisterWeatherAssets(SerializationContext *context)
    {
        constexpr auto label    = static_cast<uint32_t>(CommonPropertyKey::LABEL);
        constexpr auto readOnly = static_cast<uint32_t>(CommonPropertyKey::READONLY);
        constexpr auto order    = static_cast<uint32_t>(CommonPropertyKey::ORDER);
        context->Register<WeatherPresetSourceData>("WeatherPresetSourceData")
            .Member<&WeatherPresetSourceData::version>("version")
            .Property(label, Any(std::string_view("Format Version")))
            .Property(readOnly, Any(true))
            .Property(order, Any(0))
            .Member<&WeatherPresetSourceData::state>("state")
            .Property(label, Any(std::string_view("Weather State")))
            .Property(order, Any(1));
        context->Register<WeatherPresetAssetData>("WeatherPresetAssetData")
            .BinLoad<&WeatherPresetAssetData::Load>()
            .BinSave<&WeatherPresetAssetData::Save>();
        AssetManager::Get()->RegisterAssetHandler<WeatherPresetAsset>();
    }

    bool LoadWeatherPresetAsset(const Uuid &id, WeatherState &out, std::string &error)
    {
        if (!id) {
            error = "WeatherPreset asset UUID is empty";
            return false;
        }
        auto *manager = AssetManager::Get();
        if (!manager) {
            error = "AssetManager is unavailable";
            return false;
        }
        auto asset = manager->LoadAsset<WeatherPresetAsset>(id);
        if (!asset) {
            error = "WeatherPreset asset could not be loaded";
            return false;
        }
        asset->BlockUntilLoaded();
        if (!asset->IsLoaded() || !asset->Data().IsLoadValid()) {
            error = "WeatherPreset asset product is invalid or incomplete";
            return false;
        }
        if (const auto status = ValidateWeatherState(asset->Data().state)) {
            error = status->message;
            return false;
        }
        out = asset->Data().state;
        error.clear();
        return true;
    }
} // namespace sky::weather
