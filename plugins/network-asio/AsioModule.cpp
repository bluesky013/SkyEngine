//
// Created on 2026/12/13.
//

#include <network/NetworkBackendRegistry.h>
#include <network/asio/AsioTcpTlsBackend.h>

#include <framework/interface/IModule.h>

namespace sky::net {

    // Registers the Standalone Asio TCP/TLS backend for the Cluster role.
    class AsioNetworkModule final : public IModule {
    public:
        AsioNetworkModule()           = default;
        ~AsioNetworkModule() override = default;

        bool Init(const StartArguments &) override { return true; }

        void Start() override
        {
            auto &registry = NetworkBackendRegistry::Get();
            clusterBackend = new AsioTcpTlsBackend();
            if (!registry.Register(NetworkRole::Cluster, clusterBackend)) {
                clusterBackend = nullptr;
            }
        }

        void Shutdown() override
        {
            auto &registry = NetworkBackendRegistry::Get();
            if (clusterBackend != nullptr && registry.Get(NetworkRole::Cluster) == clusterBackend) {
                registry.Unregister(NetworkRole::Cluster);
            }
            clusterBackend = nullptr;
        }

    private:
        INetBackend *clusterBackend = nullptr;
    };

} // namespace sky::net

REGISTER_MODULE_TAGGED(sky::net::AsioNetworkModule)
