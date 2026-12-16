//
// Created on 2026/10/27.
//

#include <content/builder/WorldBuilder.h>

#include <content/assets/WorldAsset.h>
#include <content/scene/SceneLayer.h>
#include <content/scene/SceneStage.h>
#include <content/scene/SceneWorldCompiler.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>

#include <memory>
#include <string>
#include <unordered_set>
#include <utility>

namespace sky::builder {
    namespace {
        scene::WorldFileKind PeekFileKind(const FileSystemPtr &fs, const FilePath &path)
        {
            if (scene::IsAuxiliarySceneLayerPath(path.GetStr())) {
                return path.GetStr().ends_with(".prefab.world") ? scene::WorldFileKind::LAYERED_PREFAB : scene::WorldFileKind::LAYERED_SUBLAYER;
            }
            if (!fs) {
                return scene::WorldFileKind::UNKNOWN;
            }
            const auto file = fs->OpenFile(path);
            if (!file) {
                return scene::WorldFileKind::UNKNOWN;
            }
            constexpr size_t HEADER_PEEK_BYTES = 4096;
            if (const auto archive = file->ReadAsArchive()) {
                std::string header(HEADER_PEEK_BYTES, '\0');
                auto       &stream = archive->GetStream();
                stream.read(header.data(), static_cast<std::streamsize>(header.size()));
                const auto count = stream.gcount();
                if (count > 0) {
                    return scene::DetectWorldFileKind(std::string_view(header.data(), static_cast<size_t>(count)), path.GetStr());
                }
            }
            return scene::WorldFileKind::UNKNOWN;
        }
    } // namespace

    std::string_view WorldBuilder::QueryType(const std::string &ext) const
    {
        return ext == ".world" ? AssetTraits<World>::ASSET_TYPE : std::string_view{};
    }

    bool WorldBuilder::IsPrimarySource(const FileSystemPtr &fs, const FilePath &path) const
    {
        if (scene::IsAuxiliarySceneLayerPath(path.GetStr())) {
            return false;
        }
        const auto kind = PeekFileKind(fs, path);
        return kind != scene::WorldFileKind::LAYERED_SUBLAYER && kind != scene::WorldFileKind::LAYERED_PREFAB;
    }

    bool WorldBuilder::CollectAdditionalInputFiles(const FileSystemPtr      &fs,
                                                   const FilePath           &path,
                                                   std::vector<std::string> &outAbsolutePaths) const
    {
        if (!fs) {
            return true;
        }
        const auto kind = PeekFileKind(fs, path);
        if (kind != scene::WorldFileKind::LAYERED_ASSEMBLY) {
            return true;
        }
        const std::string                   rootPath = (fs->GetPath() / path).GetStr();
        std::unique_ptr<scene::SceneStage> stage;
        if (!scene::SceneStage::Open(rootPath, stage)) {
            return false;
        }
        stage->CollectAuxiliaryFilePaths(outAbsolutePaths);
        return true;
    }

    void WorldBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.assetInfo->uuid || !request.file) {
            result.error = "World cook requires an identified source file";
            return;
        }

        const auto input = request.file->ReadAsArchive();
        if (!input || !input->IsOpen()) {
            result.error = "World source cannot be opened";
            return;
        }

        // Peek header to distinguish native layered .world scenes from legacy flat .world JSON.
        constexpr size_t HEADER_PEEK_BYTES = 4096;
        std::string      header(HEADER_PEEK_BYTES, '\0');
        auto            &stream = input->GetStream();
        stream.read(header.data(), static_cast<std::streamsize>(header.size()));
        const auto readBytes = stream.gcount();
        stream.clear();
        stream.seekg(0, std::ios::beg);

        const std::string relHint = request.assetInfo->path.GetStr();
        const auto kind =
            readBytes > 0 ? scene::DetectWorldFileKind(std::string_view(header.data(), static_cast<size_t>(readBytes)), relHint)
                          : scene::WorldFileKind::UNKNOWN;

        WorldAssetData cooked;
        if (kind == scene::WorldFileKind::LAYERED_SUBLAYER || kind == scene::WorldFileKind::LAYERED_PREFAB) {
            result.error = "Auxiliary scene sublayer or Prefab cannot be cooked as a standalone World";
            return;
        }
        if (kind == scene::WorldFileKind::LAYERED_ASSEMBLY) {
            std::string sourcePath;
            if (auto *db = AssetDataBase::Get()) {
                db->GetAbsoluteSourcePath(request.assetInfo->uuid, sourcePath);
            }
            if (sourcePath.empty()) {
                sourcePath = request.file->GetPath();
            }
            if (sourcePath.empty()) {
                result.error = "Unable to resolve layered scene source path";
                return;
            }
            std::unique_ptr<scene::SceneStage> stage;
            if (const auto status = scene::SceneStage::Open(sourcePath, stage); !status) {
                result.error = status.message;
                return;
            }
            if (!scene::CompileSceneStageToWorld(*stage, cooked, result.error)) {
                return;
            }
        } else {
            if (!CookWorldJson(*input, cooked, result.error)) {
                return;
            }
        }

        auto      *manager = AssetManager::Get();
        const auto product = manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<World>::ASSET_TYPE.data()));
        if (!product || product->GetType() != Name(AssetTraits<World>::ASSET_TYPE.data())) {
            result.error = "World asset handler is unavailable";
            return;
        }
        auto asset    = std::static_pointer_cast<Asset<World>>(product);
        asset->Data() = std::move(cooked);
        std::unordered_set<Uuid> dependencies;
        for (const auto &root : asset->Data().roots) {
            if (root.uuid == request.assetInfo->uuid) {
                result.error = "World cannot depend on its own product";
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

} // namespace sky::builder
