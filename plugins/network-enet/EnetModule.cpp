//
// Created on 2026/09/25.
//

#include <network/enet/EnetBackend.h>
#include <network/NetworkBackendRegistry.h>

#include <framework/interface/IModule.h>

namespace sky::net {

    // Registers an ENet backend for the Client and Server roles. Runtime resolution goes through
    // NetworkBackendRegistry, so consumers never name the concrete backend.
    class EnetNetworkModule : public IModule {
    public:
        EnetNetworkModule() = default;
        ~EnetNetworkModule() override = default;

        bool Init(const StartArguments &) override { return true; }

        void Start() override
        {
            auto &registry = NetworkBackendRegistry::Get();
            if (!registry.Has(NetworkRole::Client)) {
                clientBackend = new EnetBackend();
                if (!registry.Register(NetworkRole::Client, clientBackend)) {
                    clientBackend = nullptr;
                }
            }
            if (!registry.Has(NetworkRole::Server)) {
                serverBackend = new EnetBackend();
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

REGISTER_MODULE_TAGGED(sky::net::EnetNetworkModule)
