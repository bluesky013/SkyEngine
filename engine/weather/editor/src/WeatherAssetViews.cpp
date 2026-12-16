//
// Created on 2026/12/13.
//

#include <weather/editor/WeatherEditor.h>

#include <editor/core/asset/AssetViewData.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <weather/WeatherTypes.h>
#include <weather/assets/WeatherPresetAsset.h>

namespace sky::weather::editor {
    namespace {
        struct WeatherPresetView {
            uint32_t version       = 0;
            uint64_t sourceHash    = 0;
            float    temperature   = 0.f;
            float    humidity      = 0.f;
            Vector3  wind          = {};
            float    rainRate      = 0.f;
            float    snowRate      = 0.f;
            float    cloudCoverage = 0.f;
            float    extinction    = 0.f;
        };

        class WeatherPresetViewDataProvider final : public sky::editor::IAssetViewDataProvider {
        public:
            sky::editor::AssetViewData Build(const Uuid &uuid, const std::string &) override
            {
                auto *manager = AssetManager::Get();
                if (!manager)
                    return {};
                auto asset = manager->LoadAsset<WeatherPresetAsset>(uuid);
                if (!asset)
                    return {};
                asset->BlockUntilLoaded();
                if (!asset->IsLoaded() || !asset->Data().IsLoadValid())
                    return {};
                const auto       &data = asset->Data();
                WeatherPresetView view;
                view.version       = data.version;
                view.sourceHash    = data.sourceHash;
                view.temperature   = data.state.temperature;
                view.humidity      = data.state.humidity;
                view.wind          = data.state.wind;
                view.rainRate      = data.state.rainRate;
                view.snowRate      = data.state.snowRate;
                view.cloudCoverage = data.state.cloudCoverage;
                view.extinction    = data.state.extinction;
                sky::Any any(view);
                auto     node = sky::GetTypeNode(any);
                return sky::editor::AssetViewData{std::move(any), node};
            }
        };

        WeatherPresetViewDataProvider g_weatherPresetViewData;
    } // namespace

    void RegisterWeatherEditorMetadata(SerializationContext *context)
    {
        constexpr auto label     = static_cast<uint32_t>(CommonPropertyKey::LABEL);
        constexpr auto tooltip   = static_cast<uint32_t>(CommonPropertyKey::TOOLTIP);
        constexpr auto order     = static_cast<uint32_t>(CommonPropertyKey::ORDER);
        constexpr auto readOnly  = static_cast<uint32_t>(CommonPropertyKey::READONLY);
        constexpr auto min       = static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN);
        constexpr auto max       = static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX);
        constexpr auto step      = static_cast<uint32_t>(CommonPropertyKey::RANGE_STEP);
        constexpr auto assetType = static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE);

        context->Register<WeatherPresetView>("WeatherPresetView")
            .Member<&WeatherPresetView::version>("version")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::sourceHash>("sourceHash")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::temperature>("temperature")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::humidity>("humidity")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::wind>("wind")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::rainRate>("rainRate")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::snowRate>("snowRate")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::cloudCoverage>("cloudCoverage")
            .Property(readOnly, Any(true))
            .Member<&WeatherPresetView::extinction>("extinction")
            .Property(readOnly, Any(true));

        context->Register<WeatherPreviewControls>("WeatherPreviewControls")
            .Member<&WeatherPreviewControls::timeOfDayHours>("timeOfDayHours")
            .Property(label, Any(std::string_view("Time of Day (h)")))
            .Property(tooltip, Any(std::string_view("Scrub live World weather clock without dirtying the scene")))
            .Property(min, Any(0.f))
            .Property(max, Any(24.f))
            .Property(step, Any(0.25f))
            .Property(order, Any(0))
            .Member<&WeatherPreviewControls::timeScale>("timeScale")
            .Property(label, Any(std::string_view("Time Scale")))
            .Property(min, Any(0.0))
            .Property(max, Any(WeatherLimits::MAX_TIME_SCALE))
            .Property(step, Any(0.5))
            .Property(order, Any(1))
            .Member<&WeatherPreviewControls::paused>("paused")
            .Property(label, Any(std::string_view("Paused")))
            .Property(order, Any(2))
            .Member<&WeatherPreviewControls::presetAsset>("presetAsset")
            .Property(label, Any(std::string_view("Preview Preset")))
            .Property(assetType, Any(std::string_view("WeatherPreset")))
            .Property(order, Any(3))
            .Member<&WeatherPreviewControls::transitionSeconds>("transitionSeconds")
            .Property(label, Any(std::string_view("Fade Duration (s)")))
            .Property(min, Any(0.0))
            .Property(max, Any(60.0))
            .Property(step, Any(0.5))
            .Property(order, Any(4))
            .Member<&WeatherPreviewControls::previewLayerEnabled>("previewLayerEnabled")
            .Property(label, Any(std::string_view("Apply Preview Override Layer")))
            .Property(tooltip, Any(std::string_view("Applies selected WeatherPreset as non-destructive editor.preview layer")))
            .Property(order, Any(5))
            .Member<&WeatherPreviewControls::previewLayerWeight>("previewLayerWeight")
            .Property(label, Any(std::string_view("Preview Layer Weight")))
            .Property(min, Any(0.f))
            .Property(max, Any(1.f))
            .Property(step, Any(0.05f))
            .Property(order, Any(6))
            .Member<&WeatherPreviewControls::activeLayers>("activeLayers")
            .Property(label, Any(std::string_view("Active Layers")))
            .Property(readOnly, Any(true))
            .Property(order, Any(7))
            .Member<&WeatherPreviewControls::activeVolumes>("activeVolumes")
            .Property(label, Any(std::string_view("Active Volumes")))
            .Property(readOnly, Any(true))
            .Property(order, Any(8))
            .Member<&WeatherPreviewControls::sampledCloud>("sampledCloud")
            .Property(label, Any(std::string_view("Global Cloud Coverage")))
            .Property(readOnly, Any(true))
            .Property(order, Any(9))
            .Member<&WeatherPreviewControls::sampledRain>("sampledRain")
            .Property(label, Any(std::string_view("Global Rain (kg/m2/s)")))
            .Property(readOnly, Any(true))
            .Property(order, Any(10))
            .Member<&WeatherPreviewControls::sampledSnow>("sampledSnow")
            .Property(label, Any(std::string_view("Global Snow (kg/m2/s)")))
            .Property(readOnly, Any(true))
            .Property(order, Any(11))
            .Member<&WeatherPreviewControls::status>("status")
            .Property(label, Any(std::string_view("Status")))
            .Property(readOnly, Any(true))
            .Property(order, Any(12));
    }

    void RegisterWeatherAssetViews()
    {
        sky::editor::AssetViewDataRegistry::Get()->Register(std::string(AssetTraits<WeatherPresetAsset>::ASSET_TYPE), &g_weatherPresetViewData);
    }

    void UnregisterWeatherAssetViews()
    {
        sky::editor::AssetViewDataRegistry::Get()->Unregister(std::string(AssetTraits<WeatherPresetAsset>::ASSET_TYPE), &g_weatherPresetViewData);
    }
} // namespace sky::weather::editor
