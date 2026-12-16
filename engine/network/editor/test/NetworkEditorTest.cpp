//
// Created on 2026/12/13.
//

#include <network/editor/NetworkDiagnosticsModel.h>
#include <network/editor/NetworkEditorExtension.h>

#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/extension/EditorExtensionHost.h>
#include <editor/core/extension/EditorExtensionRegistry.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/World.h>
#include <network/world/NetworkRpcHost.h>

#include "LoopbackBackend.h"
#include "LoopbackHarness.h"

#include <cstdint>
#include <gtest/gtest.h>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace sky;
using namespace sky::net;
using namespace sky::net::editor;
using namespace sky::net::test;

TEST(NetworkEditorTest, DiagnosticsModelTracksLiveHostTrafficAlertsAndSummary)
{
    LoopbackBackend serverBackend;
    LoopbackBackend clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHost server(ServerHostConfig());
    server.SetServer(true);
    server.SetTokenCodec(ResumeTokenCodec(0xED17026ull));
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:42001")), nullptr);

    NetworkHost client(ClientHostConfig());
    ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, &clientBackend));
    ConnectionId clientConn = INVALID_CONNECTION_ID;
    ConnectionId serverConn = INVALID_CONNECTION_ID;
    client.AddConnectObserver([&](ConnectionId id) { clientConn = id; });
    server.AddConnectObserver([&](ConnectionId id) { serverConn = id; });
    client.Connect(NetworkAddress::Parse("127.0.0.1:42001"));
    PumpBoth(client, server, 8);
    ASSERT_TRUE(IsValid(clientConn));
    ASSERT_TRUE(IsValid(serverConn));

    NetworkDiagnosticsConfig cfg;
    cfg.sampleHistoryLimit = 4;
    cfg.rttWarnMs          = 80.0f;
    cfg.rttCriticalMs      = 200.0f;
    cfg.replTickWarnMs     = 3.0f;
    NetworkDiagnosticsModel model(cfg);

    // Baseline sample: Healthy.
    serverBackend.SetRtt(serverConn, 20);
    model.SampleFrom(server, 0.1, 1.2, 42);
    EXPECT_EQ(model.HealthLevel(), NetworkHealthLevel::Healthy);
    EXPECT_EQ(model.Latest().activeConnections, 1u);
    EXPECT_EQ(model.Latest().replicatedEntities, 42u);

    // Send 100 bytes so bytesInPerSec rises, and inject 120ms RTT -> Warning.
    const std::vector<uint8_t> data(100, 0x5Au);
    ASSERT_EQ(client.Send(clientConn, 6, data, DeliveryMode::ReliableOrdered), NetResult::Ok);
    PumpBoth(client, server, 4);
    serverBackend.SetRtt(serverConn, 120);
    model.SampleFrom(server, 0.1, 1.5, 42);
    EXPECT_EQ(model.HealthLevel(), NetworkHealthLevel::Warning);
    EXPECT_GT(model.Latest().bytesInPerSec, 500.0);

    // Inject 260ms RTT -> Critical.
    serverBackend.SetRtt(serverConn, 260);
    model.SampleFrom(server, 0.1, 1.5, 42);
    EXPECT_EQ(model.HealthLevel(), NetworkHealthLevel::Critical);

    // Verify rolling history limit clamping.
    model.SampleFrom(server, 0.1, 1.0, 42);
    model.SampleFrom(server, 0.1, 1.0, 42);
    model.SampleFrom(server, 0.1, 1.0, 42);
    EXPECT_EQ(model.History().size(), 4u);

    const std::string summary = model.FormatSummaryText();
    EXPECT_NE(summary.find("Health=Critical"), std::string::npos);
    EXPECT_NE(summary.find("Conns=1"), std::string::npos);
}

TEST(NetworkEditorTest, ConfigIsReflectedAndActionsDriveEditorActionRegistry)
{
    const auto *typeNode = SerializationContext::Get()->FindType("NetworkDiagnosticsConfig");
    ASSERT_NE(typeNode, nullptr);
    EXPECT_NE(typeNode->members.find("autoSampleEnabled"), typeNode->members.end());
    EXPECT_NE(typeNode->members.find("sampleHistoryLimit"), typeNode->members.end());
    EXPECT_NE(typeNode->members.find("rttWarnMs"), typeNode->members.end());
    EXPECT_NE(typeNode->members.find("rttCriticalMs"), typeNode->members.end());

    NetworkDiagnosticsModel model;
    NetworkHost             server(ServerHostConfig());
    server.SetServer(true);

    std::string exported;
    auto extension = std::make_unique<NetworkEditorExtension>(&model);
    extension->BindHost(&server);
    extension->SetExportHandler([&](const std::string &summary) { exported = summary; });

    auto stagedHandle = sky::editor::EditorExtensionRegistry::Get()->Add(std::move(extension));
    ASSERT_TRUE(stagedHandle);
    auto staged = sky::editor::EditorExtensionRegistry::Get()->TakeAll();
    ASSERT_EQ(staged.size(), 1u);

    staged[0]->Register();
    auto *actions = sky::editor::EditorActionRegistry::Get();
    ASSERT_NE(actions->Find(ACTION_TOGGLE_DIAGNOSTICS), nullptr);
    ASSERT_NE(actions->Find(ACTION_RESET_DIAGNOSTICS), nullptr);
    ASSERT_NE(actions->Find(ACTION_DRAIN_SERVER), nullptr);
    ASSERT_NE(actions->Find(ACTION_EXPORT_DIAGNOSTICS), nullptr);

    // Toggle sampling off and back on via registry.
    EXPECT_TRUE(model.Config().autoSampleEnabled);
    EXPECT_TRUE(actions->Invoke(ACTION_TOGGLE_DIAGNOSTICS));
    EXPECT_FALSE(model.Config().autoSampleEnabled);
    EXPECT_TRUE(actions->Invoke(ACTION_TOGGLE_DIAGNOSTICS));
    EXPECT_TRUE(model.Config().autoSampleEnabled);

    // Sample, export via action, drain host via action, and reset via action.
    model.SampleFrom(server, 0.1, 0.8, 5);
    EXPECT_TRUE(actions->Invoke(ACTION_EXPORT_DIAGNOSTICS));
    EXPECT_FALSE(exported.empty());

    EXPECT_EQ(server.GetLifecycleState(), NetworkLifecycle::Accepting);
    EXPECT_TRUE(actions->Invoke(ACTION_DRAIN_SERVER));
    EXPECT_EQ(server.GetLifecycleState(), NetworkLifecycle::Closed);

    EXPECT_TRUE(model.HasSamples());
    EXPECT_TRUE(actions->Invoke(ACTION_RESET_DIAGNOSTICS));
    EXPECT_FALSE(model.HasSamples());

    staged[0]->Unregister();
    EXPECT_EQ(actions->Find(ACTION_TOGGLE_DIAGNOSTICS), nullptr);
}

TEST(NetworkEditorTest, SharedModelExtensionOwnsLifetimeAndDestructorUnregistersActions)
{
    auto *actions = sky::editor::EditorActionRegistry::Get();
    {
        auto sharedModel = std::make_shared<NetworkDiagnosticsModel>();
        auto extension   = std::make_unique<NetworkEditorExtension>(sharedModel);
        // Drop caller's reference; extension must keep the diagnostics model alive safely.
        sharedModel.reset();
        extension->Register();
        ASSERT_NE(actions->Find(ACTION_TOGGLE_DIAGNOSTICS), nullptr);
        EXPECT_TRUE(actions->Invoke(ACTION_TOGGLE_DIAGNOSTICS));
    }
    // Destructor must clean up all registered actions automatically.
    EXPECT_EQ(actions->Find(ACTION_TOGGLE_DIAGNOSTICS), nullptr);
    EXPECT_EQ(actions->Find(ACTION_RESET_DIAGNOSTICS), nullptr);
}

TEST(NetworkEditorTest, DiagnosticsModelSamplesRpcStatsLaneDepthAndTimeSeries)
{
    LoopbackBackend serverBackend;
    LoopbackBackend clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHost server(ServerHostConfig());
    server.SetServer(true);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:42009")), nullptr);
    ASSERT_TRUE(server.Start());

    NetworkHost client(ClientHostConfig());
    ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(client.Start());

    std::unique_ptr<World> srvWorld(World::CreateWorld());
    std::unique_ptr<World> cliWorld(World::CreateWorld());
    NetworkRpcHost         srvRpc(server, *srvWorld);
    srvRpc.SetServer(true);
    NetworkRpcHost         cliRpc(client, *cliWorld);
    cliRpc.SetServer(false);
    srvRpc.RegisterHandler("Diag.Ping", RpcKind::Server, false, [](const RpcContext &, std::span<const uint8_t>) {});

    ASSERT_TRUE(IsValid(client.Connect(NetworkAddress::Parse("127.0.0.1:42009"))));
    for (int i = 0; i < 4; ++i) {
        server.Update();
        client.Update();
    }
    const std::vector<uint8_t> body{0x01};
    ASSERT_EQ(cliRpc.CallServerRpc(1u, "Diag.Ping", body), NetResult::Ok);
    for (int i = 0; i < 4; ++i) {
        server.Update();
        client.Update();
    }

    NetworkDiagnosticsModel model;
    model.SampleFrom(server, 0.1, 1.25, 10, nullptr, &srvRpc);
    model.SampleFrom(server, 0.1, 1.75, 10, nullptr, &srvRpc);

    EXPECT_EQ(model.Latest().rpcReceived, 1u);
    EXPECT_EQ(model.Latest().rpcRejected, 0u);
    const auto rttSeries  = model.GetRttSeries();
    const auto replSeries = model.GetReplTickMsSeries();
    ASSERT_EQ(rttSeries.size(), 2u);
    ASSERT_EQ(replSeries.size(), 2u);
    EXPECT_DOUBLE_EQ(replSeries[0], 1.25);
    EXPECT_DOUBLE_EQ(replSeries[1], 1.75);
    EXPECT_NE(model.FormatSummaryText().find("RPC=0/1(rej=0)"), std::string::npos);

    client.Stop();
    server.Stop();
}
