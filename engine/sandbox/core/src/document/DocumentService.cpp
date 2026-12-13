//
// Created on 2026/09/21.
//

#include <editor/core/document/DocumentService.h>

#include <algorithm>
#include <editor/core/document/SceneDocument.h>
#include <utility>

namespace sky::editor {
    namespace {
        std::string SceneKey(const SceneDocumentOpenContext &context, const std::string &type)
        {
            std::string result;
            for (const auto &part : {type, context.projectDirectory, context.sourceId ? "id:" + context.sourceId.ToString() : "path:" + context.path,
                                     context.workspaceId, context.profileId}) {
                result += std::to_string(part.size()) + ":" + part;
            }
            return result;
        }
    } // namespace

    std::shared_ptr<SceneDocument> DocumentService::OpenScene(const SceneDocumentOpenContext &context, const std::string &type, std::string &error)
    {
        if (!context.sourceId && context.path.empty()) {
            error = "Scene source identity or path is required";
            return {};
        }
        const auto key   = SceneKey(context, type);
        const auto found = scenes.find(key);
        if (found != scenes.end()) {
            error.clear();
            return found->second;
        }
        auto document = SceneDocumentBackendRegistry::Get()->Create(type, context);
        if (!document) {
            error = "Scene backend is unavailable or could not create the document";
            return {};
        }
        if (!document->Load()) {
            error = document->GetLastError();
            if (error.empty()) {
                error = "Scene document load failed";
            }
            return {};
        }
        scenes.emplace(key, document);
        documents.push_back(document);
        error.clear();
        return document;
    }
    std::shared_ptr<SceneDocument> DocumentService::FindScene(const SceneDocumentOpenContext &context, const std::string &type) const
    {
        const auto found = scenes.find(SceneKey(context, type));
        return found == scenes.end() ? nullptr : found->second;
    }
    bool DocumentService::AdoptScene(const SceneDocumentOpenContext &context,
                                     const std::string              &type,
                                     std::shared_ptr<SceneDocument>  document,
                                     std::string                    &error)
    {
        if ((!context.sourceId && context.path.empty()) || !document || document->GetPath() != context.path || !document->GetWorld() ||
            !SceneDocumentBackendRegistry::Get()->Has(type)) {
            error = "Cannot adopt an uninitialized scene or mismatched backend/path";
            return false;
        }
        const auto key   = SceneKey(context, type);
        const auto found = scenes.find(key);
        if (found != scenes.end()) {
            if (found->second != document) {
                error = "A different scene document already owns this source workspace";
                return false;
            }
            error.clear();
            return true;
        }
        scenes.emplace(key, document);
        documents.push_back(std::move(document));
        error.clear();
        return true;
    }
    bool DocumentService::CloseScene(const SceneDocumentOpenContext &context, const std::string &type)
    {
        const auto found = scenes.find(SceneKey(context, type));
        if (found == scenes.end()) {
            return false;
        }
        const auto *document = found->second.get();
        scenes.erase(found);
        std::erase_if(documents, [document](const auto &entry) { return entry.get() == document; });
        return true;
    }

    void DocumentService::RegisterFactory(std::string type, Factory factory)
    {
        factories[std::move(type)] = std::move(factory);
    }

    Document *DocumentService::Open(const std::string &assetId, const std::string &type)
    {
        auto existing = byAsset.find(assetId);
        if (existing != byAsset.end()) {
            return existing->second.get();
        }

        auto factory = factories.find(type);
        if (factory == factories.end() || !factory->second) {
            return nullptr;
        }

        DocumentPtr document = factory->second(assetId);
        if (!document) {
            return nullptr;
        }

        Document *raw = document.get();
        byAsset.emplace(assetId, document);
        documents.push_back(std::move(document));
        return raw;
    }

    Document *DocumentService::Find(const std::string &assetId) const
    {
        auto iter = byAsset.find(assetId);
        return iter == byAsset.end() ? nullptr : iter->second.get();
    }

    bool DocumentService::Close(const std::string &assetId)
    {
        auto iter = byAsset.find(assetId);
        if (iter == byAsset.end()) {
            return false;
        }

        Document *target = iter->second.get();
        byAsset.erase(iter);
        documents.erase(
            std::remove_if(documents.begin(), documents.end(), [target](const DocumentPtr &document) { return document.get() == target; }),
            documents.end());
        return true;
    }

    void DocumentService::CloseAll()
    {
        byAsset.clear();
        scenes.clear();
        documents.clear();
    }

} // namespace sky::editor
