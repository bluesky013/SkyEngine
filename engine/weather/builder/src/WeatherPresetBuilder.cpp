//
// Created on 2026/12/13.
//

#include <weather/builder/WeatherPresetBuilder.h>

#include <core/hash/Fnv1a.h>
#include <framework/asset/AssetBuilder.h>
#include <framework/asset/AssetBuilderManager.h>
#include <weather/assets/WeatherPresetAsset.h>

namespace sky::weather {
    class WeatherPresetBuilder final : public AssetBuilder {
    public:
        const std::vector<std::string> &GetExtensions() const override
        {
            static const std::vector<std::string> extensions{".wpreset"};
            return extensions;
        }

        std::string_view QueryType(const std::string &) const override
        {
            return AssetTraits<WeatherPresetAsset>::ASSET_TYPE;
        }

        void Request(const AssetBuildRequest &request, AssetBuildResult &result) override
        {
            std::string text;
            if (!request.file || !request.file->ReadString(text)) {
                result.error = "WeatherPreset source cannot be read";
                return;
            }
            WeatherPresetSourceData source;
            std::string             error;
            if (!ParseWeatherPresetSource(text, source, error)) {
                result.error = std::move(error);
                return;
            }
            auto asset = CreateProduct<WeatherPresetAsset>(request, result);
            if (!asset) {
                return;
            }
            asset->Data().version    = source.version;
            asset->Data().sourceHash = Fnv1a64(text);
            asset->Data().state      = source.state;
            asset->Data().valid      = true;
            FinishProduct(asset, request, result);
        }
    };

    void RegisterWeatherBuilder()
    {
        AssetBuilderManager::Get()->RegisterBuilder(new WeatherPresetBuilder());
    }
} // namespace sky::weather
