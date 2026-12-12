#include <usd/UsdSceneBuilder.h>

#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <content/assets/WorldAsset.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdWorldCompiler.h>

#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace sky::usd {
    namespace {
        namespace fs = std::filesystem;

        bool IsSubLayerPathConvention(const FilePath &path)
        {
            const std::string normalized = path.GetStr();
            if (normalized.ends_with(".layer.usda") || normalized.ends_with(".layer.usd"))
                return true;
            for (const auto &part : fs::path(normalized)) {
                if (part == "layers")
                    return true;
            }
            return false;
        }
    } // namespace

    const std::vector<std::string> &UsdSceneBuilder::GetExtensions() const
    {
        static const std::vector<std::string> extensions{".usda", ".usd"};
        return extensions;
    }

    std::string_view UsdSceneBuilder::QueryType(const std::string &ext) const
    {
        return (ext == ".usda" || ext == ".usd") ? AssetTraits<World>::ASSET_TYPE : std::string_view{};
    }

    bool UsdSceneBuilder::IsPrimarySource(const FileSystemPtr &fsPtr, const FilePath &path) const
    {
        if (IsSubLayerPathConvention(path))
            return false;
        if (!fsPtr)
            return true;
        const auto file = fsPtr->OpenFile(path);
        if (!file)
            return true;
        // Read only the file header prefix to avoid loading entire large scene files during asset scanning.
        constexpr size_t HEADER_PEEK_BYTES = 4096;
        if (const auto archive = file->ReadAsArchive()) {
            std::string header(HEADER_PEEK_BYTES, '\0');
            auto       &stream = archive->GetStream();
            stream.read(header.data(), static_cast<std::streamsize>(header.size()));
            const auto count = stream.gcount();
            if (count > 0 && UsdSceneStage::IsSubLayerHeader(std::string_view(header.data(), static_cast<size_t>(count))))
                return false;
        }
        return true;
    }

    bool UsdSceneBuilder::CollectAdditionalInputFiles(const FileSystemPtr &fsPtr,
                                                      const FilePath      &path,
                                                      std::vector<std::string> &outAbsolutePaths) const
    {
        if (!fsPtr)
            return true;
        const std::string              rootPath = (fsPtr->GetPath() / path).GetStr();
        std::unique_ptr<UsdSceneStage> stage;
        if (!UsdSceneStage::Open(rootPath, stage))
            return false;
        const std::string resolvedRoot = stage->GetRootLayerPath();
        for (const auto &layerPath : stage->GetLocalLayerPaths()) {
            if (!layerPath.empty() && layerPath != resolvedRoot) {
                outAbsolutePaths.push_back(layerPath);
            }
        }
        return true;
    }

    void UsdSceneBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();

        if (!request.assetInfo || !request.assetInfo->uuid) {
            result.error = "USD World cook requires an identified source asset";
            return;
        }

        std::string sourcePath;
        if (auto *db = AssetDataBase::Get()) {
            db->GetAbsoluteSourcePath(request.assetInfo->uuid, sourcePath);
        }
        if (sourcePath.empty() && request.file) {
            sourcePath = request.file->GetPath();
        }
        if (sourcePath.empty()) {
            result.error = "Unable to resolve USD scene source path";
            return;
        }

        std::unique_ptr<UsdSceneStage> stage;
        if (const auto status = UsdSceneStage::Open(sourcePath, stage); !status) {
            result.error = status.message;
            return;
        }

        WorldAssetData cooked;
        if (!CompileUsdStageToWorld(*stage, cooked, result.error)) {
            return;
        }

        auto      *manager = AssetManager::Get();
        const auto product = manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<World>::ASSET_TYPE.data()));
        if (!product || product->GetType() != Name(AssetTraits<World>::ASSET_TYPE.data())) {
            result.error = "World asset handler is unavailable";
            return;
        }
        const auto asset = std::static_pointer_cast<Asset<World>>(product);
        asset->Data()    = std::move(cooked);

        std::unordered_set<Uuid> dependencies;
        for (const auto &root : asset->Data().roots) {
            if (root.uuid == request.assetInfo->uuid) {
                result.error = "USD World cannot depend on its own product";
                return;
            }
            if (dependencies.insert(root.uuid).second) {
                AddAssetDependency(asset, request, root.uuid);
            }
        }

        const auto saved = manager->SaveAsset(asset, request.bundle, request.publication);
        if (!saved) {
            result.error = saved.Describe();
            return;
        }
        result.retCode = AssetBuildRetCode::SUCCESS;
    }

} // namespace sky::usd
