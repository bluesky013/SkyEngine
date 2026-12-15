//
// Created on 2026/12/14.
//

#pragma once

#include <core/environment/Singleton.h>
#include <script/IScriptBackend.h>

#include <atomic>
#include <cstdint>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::script {

    // Process-wide registry shared across module DLLs via Environment.
    class ScriptBackendRegistry : public Singleton<ScriptBackendRegistry> {
    public:
        static ScriptBackendRegistry &Get();

        ~ScriptBackendRegistry() override = default;

        // Non-owning: the registering module must Unregister before shutting down or destroying the backend.
        bool Register(std::string_view languageId, IScriptBackend *backend);
        void Unregister(std::string_view languageId);

        IScriptBackend *Find(std::string_view languageId) const;
        IScriptBackend *FindByExtension(std::string_view extension) const;
        bool            Has(std::string_view languageId) const;

        std::vector<std::string> GetLanguageIds() const;
        uint64_t                 GetGeneration() const;

        // Test-only helper.
        void Clear();

    private:
        friend class Singleton<ScriptBackendRegistry>;

        ScriptBackendRegistry() = default;

        mutable std::shared_mutex                         registryMutex;
        std::unordered_map<std::string, IScriptBackend *> backends;
        std::atomic<uint64_t>                             generation{1};
    };

} // namespace sky::script
