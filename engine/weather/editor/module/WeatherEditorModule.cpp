//
// Created on 2026/12/13.
//

#include <editor/ui/AssetViewProvider.h>
#include <editor/ui/EditorPanelProvider.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <weather/assets/WeatherPresetAsset.h>
#include <weather/editor/WeatherEditor.h>

namespace sky::weather::editor {
    class WeatherEditorModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterWeatherEditorMetadata(SerializationContext::Get());
        }

        bool Init(const StartArguments &) override
        {
            const std::string assetType(AssetTraits<WeatherPresetAsset>::ASSET_TYPE);
            if (viewProvider || sky::editor::AssetViewProviderRegistry::Get()->Find(assetType) ||
                sky::editor::EditorPanelProviderRegistry::Get()->Find(WeatherPreviewPanelProvider::PANEL_ID)) {
                return false;
            }
            viewProvider  = CreateWeatherPresetViewProvider();
            panelProvider = CreateWeatherPreviewPanelProvider();
            if (!viewProvider || !panelProvider) {
                viewProvider.reset();
                panelProvider.reset();
                return false;
            }
            sky::editor::AssetViewProviderRegistry::Get()->Register(assetType, viewProvider.get());
            RegisterWeatherAssetViews();
            if (!sky::editor::EditorPanelProviderRegistry::Get()->Register(panelProvider.get())) {
                UnregisterWeatherAssetViews();
                sky::editor::AssetViewProviderRegistry::Get()->Unregister(assetType, viewProvider.get());
                viewProvider.reset();
                panelProvider.reset();
                return false;
            }
            return true;
        }

        void Shutdown() override
        {
            if (panelProvider) {
                panelProvider->ClearActivePreviewLayer();
                sky::editor::EditorPanelProviderRegistry::Get()->Unregister(WeatherPreviewPanelProvider::PANEL_ID, panelProvider.get());
                panelProvider.reset();
            }
            if (viewProvider) {
                UnregisterWeatherAssetViews();
                sky::editor::AssetViewProviderRegistry::Get()->Unregister(std::string(AssetTraits<WeatherPresetAsset>::ASSET_TYPE),
                                                                          viewProvider.get());
                viewProvider.reset();
            }
        }

    private:
        std::unique_ptr<sky::editor::IAssetViewProvider> viewProvider;
        std::unique_ptr<WeatherPreviewPanelProvider>     panelProvider;
    };
} // namespace sky::weather::editor
REGISTER_MODULE_TAGGED(sky::weather::editor::WeatherEditorModule)
