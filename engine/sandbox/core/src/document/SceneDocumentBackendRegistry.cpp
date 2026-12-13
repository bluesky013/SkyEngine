//
// Created on 2026/11/28.
//

#include <editor/core/document/SceneDocumentBackendRegistry.h>

#include <algorithm>

namespace sky::editor {
    namespace {
        class RegisteredPreparation final : public PreparedSceneDocument {
        public:
            RegisteredPreparation(std::shared_ptr<PreparedSceneDocument> prepared, std::weak_ptr<void> lifetime)
                : PreparedSceneDocument(prepared->GetReport(), prepared->GetInitialSourceBytes(), prepared->GetDefaultProfile())
                , prepared(std::move(prepared))
                , lifetime(std::move(lifetime))
            {
            }
            bool Commit(const SceneDocumentOpenContext &context, std::shared_ptr<SceneDocument> &out, std::string &error) override
            {
                if (lifetime.expired()) {
                    error = "Scene document backend registration is no longer active";
                    return false;
                }
                const bool result = prepared->Commit(context, out, error);
                report            = prepared->GetReport();
                return result;
            }

        private:
            std::shared_ptr<PreparedSceneDocument> prepared;
            std::weak_ptr<void>                    lifetime;
        };
    } // namespace
    bool SceneDocumentBackendRegistry::CanCreate(const std::string &type) const
    {
        const auto found = factories.find(type);
        return found != factories.end() && static_cast<bool>(found->second.prepare);
    }
    std::string SceneDocumentBackendRegistry::GetDefaultProfile(const std::string &type) const
    {
        const auto found = factories.find(type);
        return found == factories.end() ? std::string{} : found->second.defaultProfile;
    }
    std::shared_ptr<PreparedSceneDocument> SceneDocumentBackendRegistry::Prepare(const std::string                &type,
                                                                                 const SceneDocumentCreateRequest &request,
                                                                                 std::vector<std::string>         &report,
                                                                                 std::string                      &error) const
    {
        report.clear();
        const auto found = factories.find(type);
        if (found == factories.end() || !found->second.prepare) {
            error = "Scene backend does not support creating or importing documents";
            return {};
        }
        const auto                callback = found->second.prepare;
        const auto                profile  = found->second.defaultProfile;
        const std::weak_ptr<void> lifetime = found->second.lifetime;
        auto                      result   = callback(request, report, error);
        if (!result) {
            if (error.empty())
                error = "Scene preparation failed";
            return {};
        }
        report = result->GetReport();
        if (lifetime.expired()) {
            error = "Scene document backend was removed during preparation";
            return {};
        }
        if (result->GetDefaultProfile() != profile) {
            error = "Prepared scene default profile does not match its registered backend";
            return {};
        }
        error.clear();
        return std::make_shared<RegisteredPreparation>(std::move(result), lifetime);
    }
    bool
    SceneDocumentBackendRegistry::Register(std::string type, std::string owner, Factory factory, PrepareFactory prepare, std::string defaultProfile)
    {
        if (type.empty() || owner.empty() || !factory || factories.contains(type)) {
            return false;
        }
        factories.emplace(std::move(type), Entry{std::move(owner), std::move(factory), std::move(prepare), std::move(defaultProfile)});
        return true;
    }
    bool SceneDocumentBackendRegistry::Unregister(const std::string &type, const std::string &owner)
    {
        const auto found = factories.find(type);
        if (found == factories.end() || found->second.owner != owner) {
            return false;
        }
        factories.erase(found);
        return true;
    }
    bool SceneDocumentBackendRegistry::Has(const std::string &type) const
    {
        return factories.contains(type);
    }
    std::vector<std::string> SceneDocumentBackendRegistry::GetExtensions() const
    {
        std::vector<std::string> result;
        for (const auto &entry : factories) {
            result.push_back(entry.first);
        }
        std::sort(result.begin(), result.end());
        return result;
    }
    std::shared_ptr<SceneDocument> SceneDocumentBackendRegistry::Create(const std::string &type, const SceneDocumentOpenContext &context) const
    {
        const auto found = factories.find(type);
        return found == factories.end() ? nullptr : found->second.factory(context);
    }
} // namespace sky::editor
