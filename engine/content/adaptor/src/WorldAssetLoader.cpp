#include <content/world/WorldAssetLoader.h>

#include <content/assets/WorldAsset.h>
#include <framework/asset/AssetManager.h>

namespace sky::content {
    namespace {
        class WorldAssetLoader final : public IWorldAssetLoader {
        public:
            bool Load(std::string_view path, WorldPtr &out, std::string &error) const override
            {
                error.clear();
                if (path.empty()) {
                    error = "World product path is empty";
                    return false;
                }
                const auto product = AssetManager::Get()->LoadAssetFromPath<World>(std::string(path), AssetLoadPolicy::ProductsOnly);
                if (!product) {
                    error = "World product is missing or has the wrong type: " + std::string(path);
                    return false;
                }
                product->BlockUntilLoaded();
                if (!product->IsLoaded() || !product->Data().IsLoadValid()) {
                    error = "World product is invalid: " + product->Data().GetLoadError();
                    return false;
                }
                return InstantiateWorldAsset(product->Data(), out, error);
            }
        };
    } // namespace

    std::unique_ptr<IWorldAssetLoader> CreateWorldAssetLoader()
    {
        return std::make_unique<WorldAssetLoader>();
    }
} // namespace sky::content
