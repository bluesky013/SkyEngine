//
// Created on 2026/12/13.
//

#include <network/gns/GnsBackend.h>
#include <network/NetworkBackendRegistry.h>

#include <framework/interface/IModule.h>

namespace sky::net {

    // Registers the encrypted GNS UDP backend for Client and Server roles.
    class GnsNetworkModule : public IModule {
    public:
        GnsNetworkModule() = default;
        ~GnsNetworkModule() override = default;

        bool Init(const StartArguments &) override { return true; }

        void Start() override
        {
            auto &registry = NetworkBackendRegistry::Get();
            const auto shouldRegister = [&](NetworkRole role) {
                INetBackend *existing = registry.Get(role);
                return existing == nullptr || !existing->GetCaps().encryption;
            };
            if (shouldRegister(NetworkRole::Client)) {
                clientBackend = new GnsBackend();
                if (!registry.Register(NetworkRole::Client, clientBackend)) {
                    clientBackend = nullptr;
                }
            }
            if (shouldRegister(NetworkRole::Server)) {
                serverBackend = new GnsBackend();
                if (!registry.Register(NetworkRole::Server, serverBackend)) {
                    serverBackend = nullptr;
                }
            }
        }

        void Shutdown() override
        {
            auto &registry = NetworkBackendRegistry::Get();
            if (clientBackend != nullptr && registry.Get(NetworkRole::Client) == clientBackend) {
                registry.Unregister(NetworkRole::Client);
            }
            if (serverBackend != nullptr && registry.Get(NetworkRole::Server) == serverBackend) {
                registry.Unregister(NetworkRole::Server);
            }
            clientBackend = nullptr;
            serverBackend = nullptr;
        }

    private:
        INetBackend *clientBackend = nullptr;
        INetBackend *serverBackend = nullptr;
    };

} // namespace sky::net

REGISTER_MODULE_TAGGED(sky::net::GnsNetworkModule)
