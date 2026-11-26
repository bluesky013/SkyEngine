//
// Aurora runtime service assembly and module entry points.
//

#include <aurora/adaptor/AuroraModule.h>
#include <aurora/adaptor/AuroraReflection.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::aurora {
    class AuroraRuntimeModule final : public IModule {
    public:
        ~AuroraRuntimeModule() override
        {
            Shutdown();
        }

        void RegisterMeta() override
        {
            RegisterAuroraRuntimeTypes(SerializationContext::Get());
        }

        bool Init(const StartArguments &args) override
        {
            if (initialized)
                return true;
            if (!host.Init(args)) {
                Shutdown();
                return false;
            }
            initialized = true;
            return true;
        }

        void Start() override
        {
            host.Start();
        }

        void Tick(float delta) override
        {
            host.Tick(delta);
        }

        void Shutdown() override
        {
            host.Shutdown();
            initialized = false;
        }

    private:
        AuroraModule host;
        bool         initialized = false;
    };
} // namespace sky::aurora

REGISTER_MODULE_TAGGED(sky::aurora::AuroraRuntimeModule)
