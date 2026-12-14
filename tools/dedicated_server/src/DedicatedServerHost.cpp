//
// Created on 2026/12/13.
//

#include <dedicated_server/DedicatedServerHost.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/World.h>
#include <network/NetworkHost.h>
#include <network/asio/AsioControlServer.h>
#include <network/asio/AsioTcpTlsBackend.h>
#include <network/cluster/ClusterNode.h>
#include <network/control/ControlPlaneService.h>
#include <network/enet/EnetBackend.h>
#ifdef SKY_DEDICATED_SERVER_GNS
#include <network/gns/GnsBackend.h>
#endif

#include <chrono>

namespace sky::net {

    DedicatedServerHost::DedicatedServerHost(const DedicatedServerConfig &inConfig) : config(inConfig) {}

    DedicatedServerHost::~DedicatedServerHost()
    {
        Stop();
    }

    bool DedicatedServerHost::Start()
    {
        if (running) {
            return true;
        }
        // Ensure framework core component reflection metadata is initialized before source registration.
        (void)SerializationContext::Get();

        world.reset(World::CreateWorld());
        if (!world) {
            return false;
        }

        if (config.gameBackendFactory) {
            gameTransport = config.gameBackendFactory();
        } else if (config.gameBackend == DedicatedGameBackend::Gns) {
#ifdef SKY_DEDICATED_SERVER_GNS
            gameTransport = std::make_unique<GnsBackend>();
#else
            Stop();
            return false;
#endif
        } else {
            gameTransport = std::make_unique<EnetBackend>();
        }
        if (!gameTransport || !gameTransport->Init()) {
            Stop();
            return false;
        }

        NetworkWorldSessionConfig sessionCfg;
        sessionCfg.server            = true;
        sessionCfg.requireEncryption = config.requireEncryption;
        sessionCfg.tickRateHz        = config.tickRateHz;
        sessionCfg.maxConnections    = config.maxConnections;
        sessionCfg.aoiCellSize       = config.aoiCellSize;
        sessionCfg.bindAddress       = config.gameBindAddress;
        sessionCfg.keyRing           = config.keyRing;
        if (!worldSession.Start(*world, sessionCfg, gameTransport.get(), true)) {
            Stop();
            return false;
        }

        NetworkHost *gameHost = worldSession.GetHost();
        controlService        = std::make_unique<ControlPlaneService>(*gameHost, config.healthTimeoutMs);
        if (!config.adminBearerToken.empty()) {
            controlService->SetAdminBearerToken(config.adminBearerToken);
        }
        controlService->NotifyTick(gameHost->Now());
        controlService->SetReady(true);

        if (!config.controlBindAddress.empty()) {
            controlServer = std::make_unique<AsioControlServer>(*controlService);
            const NetworkAddress ctrlAddr = NetworkAddress::Parse(config.controlBindAddress);
            if (!ctrlAddr.IsValid() || !controlServer->Start(ctrlAddr)) {
                Stop();
                return false;
            }
        }

        clusterBackend = std::make_unique<AsioTcpTlsBackend>(config.clusterTls);
        if (!clusterBackend->Init()) {
            Stop();
            return false;
        }
        NetworkHostConfig clusterCfg;
        clusterCfg.role = NetworkRole::Cluster;
        clusterHost = std::make_unique<NetworkHost>(clusterCfg);
        if (!clusterHost->AttachBackend(NetworkRole::Cluster, clusterBackend.get()) || !clusterHost->Start()) {
            Stop();
            return false;
        }
        clusterNode = std::make_unique<ClusterNode>(*clusterHost);
        clusterNode->BindKeyRingSync(*gameHost);
        clusterNode->BindSessionRevocation(*gameHost);

        running = true;
        return true;
    }

    void DedicatedServerHost::Step(double deltaSeconds)
    {
        if (!running) {
            return;
        }
        const auto tickStart = std::chrono::steady_clock::now();

        if (controlServer) {
            controlServer->Poll(0);
        }
        if (clusterHost) {
            clusterHost->Update();
        }
        if (clusterNode) {
            clusterNode->Update();
        }
        worldSession.PreWorldTick();
        if (world) {
            world->Tick(static_cast<float>(deltaSeconds));
        }
        worldSession.PostWorldTick(deltaSeconds, true);

        if (controlService && worldSession.GetHost() != nullptr) {
            const double tickMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tickStart).count();
            controlService->NotifyTick(worldSession.GetHost()->Now());
            const uint32_t entityCount = world ? static_cast<uint32_t>(world->GetActors().size()) : 0u;
            controlService->UpdateAppMetrics(ControlAppMetrics{tickMs, entityCount});
        }
    }

    void DedicatedServerHost::Stop()
    {
        running = false;
        if (controlServer) {
            controlServer->Stop();
            controlServer.reset();
        }
        controlService.reset();
        clusterNode.reset();
        if (clusterHost) {
            clusterHost->Stop();
            clusterHost.reset();
        }
        if (clusterBackend) {
            clusterBackend->Shutdown();
            clusterBackend.reset();
        }
        worldSession.Stop();
        if (gameTransport) {
            gameTransport->Shutdown();
            gameTransport.reset();
        }
        world.reset();
    }

} // namespace sky::net
