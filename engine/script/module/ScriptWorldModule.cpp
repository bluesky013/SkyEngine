//
// Created on 2026/12/15.
//

#include <framework/application/ModuleManager.h>
#include <framework/interface/IModule.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <script/ScriptWorldSubSystem.h>

namespace sky::script {

    // Process-unique WorldSubSystem owner for ScriptWorldSubSystem.
    class ScriptWorldModule final : public IModule {
    public:
        bool Init(const StartArguments &) override
        {
            if (registered) {
                return true;
            }
            const auto *system  = Interface<ISystemNotify>::Get()->GetApi();
            const auto *manager = system != nullptr ? system->GetModuleManager() : nullptr;
            if (manager == nullptr || !manager->IsModuleInitialized("Script.Metadata")) {
                return false;
            }
            ScriptWorldSubSystem::RegisterWorldSubSystem();
            registered = true;
            return true;
        }

        void Shutdown() override
        {
            if (!registered) {
                return;
            }
            ScriptWorldSubSystem::UnregisterWorldSubSystem();
            registered = false;
        }

    private:
        bool registered = false;
    };

} // namespace sky::script

REGISTER_MODULE_TAGGED(sky::script::ScriptWorldModule)
