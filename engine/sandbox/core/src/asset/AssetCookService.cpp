//
// Cook orchestration split out of EditorAssetCatalog (see AssetCookService.h).
//

#include <editor/core/asset/AssetCookService.h>

#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>

#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetExecutor.h>
#include <framework/asset/CookConfig.h>

namespace sky::editor {

    void AssetCookService::RequestCook(const Uuid &uuid)
    {
        std::lock_guard<std::mutex> lock(mutex);
        pending.insert(uuid);
    }

    void AssetCookService::RequestCookAll()
    {
        std::lock_guard<std::mutex> lock(mutex);
        cookAllPending = true;
    }

    void AssetCookService::Drain()
    {
        std::unordered_set<Uuid> batch;
        bool                     all = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            batch.swap(pending);
            all            = cookAllPending;
            cookAllPending = false;
        }

        for (const auto &uuid : batch) {
            CookOne(uuid);
        }
        if (all) {
            CookAll();
        }
    }

    void AssetCookService::CookOne(const Uuid &uuid)
    {
        auto *db = sky::AssetDataBase::Get();
        if (db == nullptr) {
            return;
        }
        Uuid owner;
        if (!db->GetOwner(uuid, owner)) {
            return;
        }
        auto source = db->FindAsset(owner);
        if (!source) {
            return;
        }

        auto      *builders = sky::AssetBuilderManager::Get();
        const auto cookCfg  = builders->GetCookConfig();
        const auto targets  = cookCfg.GetTargets(db->GetCookJson(owner), cookCfg.GetActivePlatform());

        if (SceneDocumentBackendRegistry::Get()->Has(source->ext) && !builders->HasBuilder(source->ext)) {
            if (targets.empty()) {
                EditorAssetCatalog::Get()->OnBuildFinished(uuid, {}, false, "Scene sources require Export Current World from the editor");
            }
            for (const auto &target : targets) {
                EditorAssetCatalog::Get()->OnBuildFinished(uuid, target, false, "Scene sources require Export Current World from the editor");
            }
            return;
        }

        EditorAssetCatalog::Get()->BeginCook(uuid, targets);
        if (targets.empty()) {
            return;
        }

        // Offload source I/O, manifest lock acquisition, and cook submission onto cookPool so the UI thread never blocks.
        const std::string submitKey = "editor-cook-submit#" + uuid.ToString() + "#" + Uuid::Create().ToString();
        sky::AssetExecutor::Get()->PushCookTask(submitKey, [uuid, targets]() {
            auto *mgr = sky::AssetBuilderManager::Get();
            for (const auto &target : targets) {
                mgr->RequestCook(uuid, target);
            }
        });
    }

    void AssetCookService::CookAll()
    {
        auto *db = sky::AssetDataBase::Get();
        if (db == nullptr) {
            return;
        }
        auto *builders = sky::AssetBuilderManager::Get();
        db->ForEachSource([&](const sky::AssetSourcePtr &source) {
            if (source != nullptr && (builders->HasBuilder(source->ext) || SceneDocumentBackendRegistry::Get()->Has(source->ext))) {
                CookOne(source->uuid);
            }
        });
    }

} // namespace sky::editor
