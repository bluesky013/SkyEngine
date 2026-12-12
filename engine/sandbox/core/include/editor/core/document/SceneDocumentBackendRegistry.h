//
// Created on 2026/11/28.
//

#pragma once

#include <core/environment/Singleton.h>
#include <core/util/Uuid.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sky::editor {
    class SceneDocument;

    struct SceneDocumentOpenContext {
        Uuid        sourceId;
        std::string projectDirectory;
        std::string path;
        std::string workspaceId;
        std::string profileId;
    };

    struct SceneDocumentImportSource {
        std::string sourcePath;
        std::string sourceBytes;
    };

    struct SceneDocumentCreateRequest {
        std::string                              projectDirectory;
        std::string                              path;
        std::optional<SceneDocumentImportSource> legacy;
    };

    class PreparedSceneDocument {
    public:
        explicit PreparedSceneDocument(std::vector<std::string> report = {}, std::string initialSourceBytes = {}, std::string defaultProfile = {})
            : report(std::move(report)), initialSourceBytes(std::move(initialSourceBytes)), defaultProfile(std::move(defaultProfile))
        {
        }
        virtual ~PreparedSceneDocument() = default;
        const std::vector<std::string> &GetReport() const
        {
            return report;
        }
        const std::string &GetInitialSourceBytes() const
        {
            return initialSourceBytes;
        }
        const std::string &GetDefaultProfile() const
        {
            return defaultProfile;
        }
        // Main-tick owner thread only. Failure preserves out and may report a source requiring recovery.
        virtual bool Commit(const SceneDocumentOpenContext &context, std::shared_ptr<SceneDocument> &out, std::string &error) = 0;

    protected:
        std::vector<std::string> report;

    private:
        std::string initialSourceBytes;
        std::string defaultProfile;
    };

    class SceneDocumentBackendRegistry final : public Singleton<SceneDocumentBackendRegistry> {
    public:
        using Factory = std::function<std::shared_ptr<SceneDocument>(const SceneDocumentOpenContext &)>;
        using PrepareFactory =
            std::function<std::shared_ptr<PreparedSceneDocument>(const SceneDocumentCreateRequest &, std::vector<std::string> &, std::string &)>;

        bool        Register(std::string type, std::string owner, Factory factory, PrepareFactory prepare = {}, std::string defaultProfile = {});
        bool        Unregister(const std::string &type, const std::string &owner);
        bool        Has(const std::string &type) const;
        bool        CanCreate(const std::string &type) const;
        std::string GetDefaultProfile(const std::string &type) const;
        std::vector<std::string> GetExtensions() const;
        // Factories construct a document; DocumentService calls Load before publishing it.
        std::shared_ptr<SceneDocument> Create(const std::string &type, const SceneDocumentOpenContext &context) const;
        // Preparation never writes the destination. Removing the registration invalidates outstanding preparations.
        std::shared_ptr<PreparedSceneDocument>
        Prepare(const std::string &type, const SceneDocumentCreateRequest &request, std::vector<std::string> &report, std::string &error) const;

    private:
        struct Entry {
            std::string           owner;
            Factory               factory;
            PrepareFactory        prepare;
            std::string           defaultProfile;
            std::shared_ptr<void> lifetime = std::make_shared<char>();
        };
        std::unordered_map<std::string, Entry> factories;
    };
} // namespace sky::editor
