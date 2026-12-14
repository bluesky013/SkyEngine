//
// Created by blues on 2024/6/2.
//

#include <framework/interface/IModule.h>
#include <python/PythonEngine.h>
#include <script/ScriptBackendRegistry.h>

#include <string>

namespace sky::py {

    static const char *SCRIPT_ARG_PREFIX = "--python-script=";

    class PythonModule : public IModule {
    public:
        PythonModule()           = default;
        ~PythonModule() override = default;

        bool Init(const StartArguments &args) override;
        void Tick(float delta) override;
        void Shutdown() override;

    private:
        bool ProcessArgs(const StartArguments &args);

        PythonBackend backend;
        bool          registered = false;
    };

    bool PythonModule::ProcessArgs(const StartArguments &args)
    {
        if (!PythonEngine::Get()->Init()) {
            return false;
        }

        const std::string prefix = SCRIPT_ARG_PREFIX;
        for (const auto &value : args.values) {
            if (value.rfind(prefix, 0) == 0) {
                const std::string path = value.substr(prefix.size());
                if (!path.empty() && !PythonEngine::Get()->RunFile(std::string_view(path)).Ok()) {
                    return false;
                }
            }
        }

        return true;
    }

    bool PythonModule::Init(const StartArguments &args)
    {
        if (!ProcessArgs(args)) {
            return false;
        }

        registered = script::ScriptBackendRegistry::Get().Register("python", &backend);
        return true;
    }

    void PythonModule::Tick(float delta)
    {
        PythonEngine::Get()->Tick(delta);
    }

    void PythonModule::Shutdown()
    {
        if (registered) {
            script::ScriptBackendRegistry::Get().Unregister("python");
            registered = false;
        }
        PythonEngine::Get()->Shutdown();
        PythonEngine::Destroy();
    }

} // namespace sky::py

REGISTER_MODULE_TAGGED(sky::py::PythonModule)
