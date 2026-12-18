//
// Created on 2026/12/14.
//

#include <network/world/NetworkWorldSubSystem.h>

#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::net {

    // Unique runtime metadata and WorldSubSystem owner for NetworkWorld.
    class NetworkWorldModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterNetworkWorldMeta(SerializationContext::Get());
        }

        bool Init(const StartArguments &) override
        {
            if (initialized) {
                return true;
            }
            if (!RegisterNetworkWorldSubSystem()) {
                return false;
            }
            initialized = true;
            return true;
        }

        void Shutdown() override
        {
            if (!initialized) {
                return;
            }
            UnregisterNetworkWorldSubSystem();
            initialized = false;
        }

    private:
        bool initialized = false;
    };

} // namespace sky::net

REGISTER_MODULE_TAGGED(sky::net::NetworkWorldModule)
