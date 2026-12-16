//
// Created on 2026/12/13.
//

#pragma once

#include <core/environment/Singleton.h>
#include <framework/asset/Asset.h>
#include <framework/world/Component.h>
#include <weather/WeatherSnapshot.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky {
    class AssetLoadRequest;
} // namespace sky

namespace sky::weather {
    struct WeatherVolumeSettings {
        bool               enabled       = true;
        WeatherVolumeShape shape         = WeatherVolumeShape::BOX;
        Vector3            halfExtents   = {10.f, 10.f, 10.f};
        float              radius        = 10.f;
        float              blendDistance = 2.f;
        int32_t            priority      = 0;
        float              weight        = 1.f;
        Uuid               presetAsset;
        WeatherState       state;
    };

    WeatherStatus ValidateWeatherVolumeSettings(const WeatherVolumeSettings &settings);

    class WeatherVolumeComponent final : public ComponentAdaptor<WeatherVolumeSettings> {
    public:
        COMPONENT_RUNTIME_INFO(WeatherVolumeComponent)
        ~WeatherVolumeComponent() override;
        static void                  Reflect(SerializationContext *context);
        void                         LoadJson(JsonInputArchive &archive) override;
        bool                         SetSettings(const WeatherVolumeSettings &value);
        const WeatherVolumeSettings &GetSettings() const
        {
            return data;
        }
        ComponentPreparation PrepareForWorld(World &world, std::string &error) override;
        ComponentPreparation PollWorldPreparation(std::string &error) override;
        void                 CancelPreparation() override;
        bool                 TryAttachToWorld(std::string &error) override;
        void                 OnDetachFromWorld() override;

        // Evaluates this volume into a runtime WeatherVolume using the actor's world transform and optional presetAsset.
        WeatherStatus BuildVolume(WeatherVolume &out) const;

    private:
        enum class PresetResolveState : uint8_t { Ready, Loading, Failed };
        void               ResetPresetCache() const;
        PresetResolveState ResolvePresetAsync(WeatherState &outState, std::string &outError) const;

        Uuid                                        attachedWorld;
        Uuid                                        attachedActor;
        mutable Uuid                                cachedPresetId;
        mutable uint64_t                            cachedProductSerial = 0;
        mutable AssetPtr                            cachedPresetAsset;
        mutable std::shared_ptr<AssetLoadRequest>   pendingPresetRequest;
        mutable bool                                presetLoadFailed = false;
        mutable std::string                         cachedPresetError;
    };

    class WeatherVolumeRegistry final : public Singleton<WeatherVolumeRegistry> {
        friend class Singleton<WeatherVolumeRegistry>;

    public:
        bool Attach(const Uuid &world, const Uuid &actor, const WeatherVolumeComponent &component);
        void Detach(const Uuid &world, const Uuid &actor, const WeatherVolumeComponent &component);
        void CollectVolumes(const Uuid &world, std::vector<WeatherVolume> &out, std::vector<WeatherError> *errors = nullptr) const;

    private:
        std::unordered_map<Uuid, std::unordered_map<Uuid, const WeatherVolumeComponent *>> bindings;
    };
} // namespace sky::weather
