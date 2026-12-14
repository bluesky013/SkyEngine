//
// Created on 2026/12/13.
//

#include <network/asio/AsioControlServer.h>
#include <network/asio/AsioTcpTlsBackend.h>
#include <network/asio/AsioWebSocketBackend.h>
#include <network/cluster/ClusterNode.h>

#include "Conformance.h"

#include <asio.hpp>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>

using namespace sky::net;
using namespace sky::net::test;

namespace {

    struct GeneratedCertPair {
        std::string certPem;
        std::string keyPem;
        EVP_PKEY   *pkey = nullptr;
        X509       *x509 = nullptr;

        ~GeneratedCertPair()
        {
            if (x509 != nullptr) {
                X509_free(x509);
            }
            if (pkey != nullptr) {
                EVP_PKEY_free(pkey);
            }
        }
    };

    std::string BioToString(BIO *bio)
    {
        char *data = nullptr;
        const long len = BIO_get_mem_data(bio, &data);
        return (data != nullptr && len > 0) ? std::string(data, static_cast<size_t>(len)) : std::string{};
    }

    // Generates a self-signed CA or CA-signed leaf certificate in memory using OpenSSL 3.0.18 APIs.
    bool GenerateCert(const char *cn, long serial, bool isCa, X509 *issuerCert, EVP_PKEY *issuerKey,
                      GeneratedCertPair &out)
    {
        EVP_PKEY *key = EVP_RSA_gen(2048);
        if (key == nullptr) {
            return false;
        }
        X509 *cert = X509_new();
        if (cert == nullptr) {
            EVP_PKEY_free(key);
            return false;
        }
        X509_set_version(cert, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(cert), serial);
        X509_gmtime_adj(X509_get_notBefore(cert), -60);
        X509_gmtime_adj(X509_get_notAfter(cert), 86400);
        X509_set_pubkey(cert, key);

        X509_NAME *name = X509_get_subject_name(cert);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>(cn), -1, -1, 0);
        X509_set_issuer_name(cert, issuerCert != nullptr ? X509_get_subject_name(issuerCert) : name);

        if (isCa) {
            X509V3_CTX v3ctx;
            X509V3_set_ctx_nodb(&v3ctx);
            X509V3_set_ctx(&v3ctx, cert, cert, nullptr, nullptr, 0);
            X509_EXTENSION *ext = X509V3_EXT_conf_nid(nullptr, &v3ctx, NID_basic_constraints, "critical,CA:TRUE");
            if (ext != nullptr) {
                X509_add_ext(cert, ext, -1);
                X509_EXTENSION_free(ext);
            }
        }

        EVP_PKEY *signKey = issuerKey != nullptr ? issuerKey : key;
        if (X509_sign(cert, signKey, EVP_sha256()) == 0) {
            X509_free(cert);
            EVP_PKEY_free(key);
            return false;
        }

        BIO *certBio = BIO_new(BIO_s_mem());
        BIO *keyBio  = BIO_new(BIO_s_mem());
        PEM_write_bio_X509(certBio, cert);
        PEM_write_bio_PrivateKey(keyBio, key, nullptr, nullptr, 0, nullptr, nullptr);
        out.certPem = BioToString(certBio);
        out.keyPem  = BioToString(keyBio);
        BIO_free(certBio);
        BIO_free(keyBio);

        out.pkey = key;
        out.x509 = cert;
        return true;
    }

} // namespace

TEST(AsioNetworkTest, TcpConformanceOverLoopback)
{
    RunBackendConformance(
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioTcpTlsBackend>(); },
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioTcpTlsBackend>(); },
        "127.0.0.1:39655");
}

TEST(AsioNetworkTest, MutualTlsConformanceAndClusterRpc)
{
    GeneratedCertPair ca;
    GeneratedCertPair serverCert;
    GeneratedCertPair clientCert;
    ASSERT_TRUE(GenerateCert("SkyTestCA", 1, true, nullptr, nullptr, ca));
    ASSERT_TRUE(GenerateCert("SkyTestServer", 2, false, ca.x509, ca.pkey, serverCert));
    ASSERT_TRUE(GenerateCert("SkyTestClient", 3, false, ca.x509, ca.pkey, clientCert));

    AsioTlsConfig serverTls;
    serverTls.enabled    = true;
    serverTls.verifyPeer = true;
    serverTls.certPem    = serverCert.certPem;
    serverTls.keyPem     = serverCert.keyPem;
    serverTls.caPem      = ca.certPem;

    AsioTlsConfig clientTls;
    clientTls.enabled    = true;
    clientTls.verifyPeer = true;
    clientTls.certPem    = clientCert.certPem;
    clientTls.keyPem     = clientCert.keyPem;
    clientTls.caPem      = ca.certPem;

    // 1) Full conformance suite over real OpenSSL 3.0.18 mTLS.
    RunBackendConformance(
        [&]() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioTcpTlsBackend>(serverTls); },
        [&]() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioTcpTlsBackend>(clientTls); },
        "127.0.0.1:39656");

    // 2) Encrypted host with requireEncryption=true + ClusterNode RPC over mTLS.
    AsioTcpTlsBackend serverBackend(serverTls);
    AsioTcpTlsBackend clientBackend(clientTls);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());
    EXPECT_TRUE(serverBackend.GetCaps().encryption);
    EXPECT_TRUE(serverBackend.GetCaps().threading.wakeupSupport);

    NetworkHostConfig sCfg;
    sCfg.role              = NetworkRole::Server;
    sCfg.requireEncryption = true;
    NetworkHost serverHost(sCfg);
    serverHost.SetServer(true);
    ASSERT_TRUE(serverHost.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_TRUE(serverHost.Start());
    ASSERT_NE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:39657")), nullptr);

    NetworkHostConfig cCfg;
    cCfg.role              = NetworkRole::Client;
    cCfg.requireEncryption = true;
    NetworkHost clientHost(cCfg);
    ASSERT_TRUE(clientHost.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(clientHost.Start());

    ClusterNode serverCluster(serverHost);
    ClusterNode clientCluster(clientHost);
    serverCluster.RegisterRequestHandler(
        static_cast<uint16_t>(ClusterMessageType::RegisterInstance),
        [](ConnectionId, std::span<const uint8_t> req, std::vector<uint8_t> &resp) {
            resp.assign(req.begin(), req.end());
            return ClusterStatus::Ok;
        });

    ConnectionId clientConn = INVALID_CONNECTION_ID;
    clientHost.AddConnectObserver([&](ConnectionId id) { clientConn = id; });
    clientHost.Connect(NetworkAddress::Parse("127.0.0.1:39657"));
    ASSERT_TRUE(PumpUntil(clientHost, serverHost, [&]() { return IsValid(clientConn); }, 3000));

    ClusterStatus status = ClusterStatus::Rejected;
    std::string   echo;
    const std::string payload = "ds-01";
    clientCluster.SendRequest(
        clientConn, static_cast<uint16_t>(ClusterMessageType::RegisterInstance),
        std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(payload.data()), payload.size()), 2000,
        [&](ClusterStatus st, std::span<const uint8_t> data) {
            status = st;
            echo.assign(reinterpret_cast<const char *>(data.data()), data.size());
        });
    ASSERT_TRUE(PumpUntil(clientHost, serverHost, [&]() { return status == ClusterStatus::Ok; }, 3000));
    EXPECT_EQ(echo, "ds-01");
}

TEST(AsioControlServerTest, ServesLiveOrchestratorHttpEndpoints)
{
    NetworkHostConfig cfg;
    cfg.role = NetworkRole::Server;
    NetworkHost host(cfg);
    host.SetServer(true);

    ControlPlaneService service(host);
    service.NotifyTick(host.Now());
    service.UpdateAppMetrics(ControlAppMetrics{0.85, 12u});

    AsioControlServer controlServer(service);
    ASSERT_TRUE(controlServer.Start(NetworkAddress::Parse("127.0.0.1:39660")));
    const NetworkAddress addr = controlServer.GetBoundAddress();

    std::atomic<bool> stopPolling{false};
    std::thread pollThread([&]() {
        while (!stopPolling.load()) {
            controlServer.Poll(5);
        }
    });

    ControlHttpResponse healthResp;
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/healthz", "", ""}, healthResp));
    EXPECT_EQ(healthResp.statusCode, 200u);

    ControlHttpResponse readyResp;
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/readyz", "", ""}, readyResp));
    EXPECT_EQ(readyResp.statusCode, 200u);

    ControlHttpResponse metricsResp;
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/metrics", "", ""}, metricsResp));
    EXPECT_EQ(metricsResp.statusCode, 200u);
    EXPECT_NE(metricsResp.body.find("sky_repl_entities 12"), std::string::npos);

    ControlHttpResponse drainResp;
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"POST", "/admin/drain", "", "{\"timeoutMs\":1000}"}, drainResp));
    EXPECT_EQ(drainResp.statusCode, 200u);

    ControlHttpResponse readyAfterDrain;
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/readyz", "", ""}, readyAfterDrain));
    EXPECT_EQ(readyAfterDrain.statusCode, 503u);

    stopPolling.store(true);
    pollThread.join();
    controlServer.Stop();
}

TEST(AsioNetworkTest, MultiLaneOwnedThreadShardingPreservesOrderAndReusesPool)
{
    AsioTlsConfig serverTls;
    serverTls.ioLaneCount = 4;
    AsioTcpTlsBackend serverBackend(serverTls);
    ASSERT_TRUE(serverBackend.Init());
    EXPECT_TRUE(serverBackend.GetCaps().threading.supportsPerLanePump);
    EXPECT_EQ(serverBackend.GetCaps().threading.ioThreadCount, 4u);

    NetworkHostConfig serverCfg;
    serverCfg.role      = NetworkRole::Server;
    serverCfg.laneCount = 4;
    serverCfg.ioWaitMs  = 2;
    NetworkHost serverHost(serverCfg);
    serverHost.SetServer(true);
    serverHost.SetTokenCodec(ResumeTokenCodec(0x4C414E4534ull));
    serverHost.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(serverHost.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:39662"), 16), nullptr);
    ASSERT_TRUE(serverHost.Start());

    const std::thread::id callerThreadId = std::this_thread::get_id();
    std::unordered_map<uint64_t, std::vector<uint32_t>> perConnOrder;
    bool callbackOnWrongThread = false;
    serverHost.RegisterChannelHandler(
        6, [&](ConnectionId id, ChannelId, MessageSequence, std::span<const uint8_t> payload) {
            if (std::this_thread::get_id() != callerThreadId) {
                callbackOnWrongThread = true;
            }
            if (payload.size() == sizeof(uint32_t)) {
                uint32_t v = 0;
                std::memcpy(&v, payload.data(), sizeof(v));
                perConnOrder[id.index].push_back(v);
            }
        });

    constexpr int CLIENT_COUNT = 6;
    constexpr int MSGS_PER_CLIENT = 10;
    std::vector<std::unique_ptr<AsioTcpTlsBackend>> clientBackends;
    std::vector<std::unique_ptr<NetworkHost>>       clientHosts;
    std::vector<ConnectionId>                       clientConns(CLIENT_COUNT, INVALID_CONNECTION_ID);
    for (int i = 0; i < CLIENT_COUNT; ++i) {
        auto cb = std::make_unique<AsioTcpTlsBackend>();
        ASSERT_TRUE(cb->Init());
        NetworkHostConfig cc;
        cc.role = NetworkRole::Client;
        auto ch = std::make_unique<NetworkHost>(cc);
        ASSERT_TRUE(ch->AttachBackend(NetworkRole::Client, cb.get()));
        ch->AddConnectObserver([&clientConns, i](ConnectionId id) { clientConns[static_cast<size_t>(i)] = id; });
        ch->Connect(NetworkAddress::Parse("127.0.0.1:39662"));
        clientBackends.push_back(std::move(cb));
        clientHosts.push_back(std::move(ch));
    }

    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < connectDeadline) {
        serverHost.Update();
        for (auto &ch : clientHosts) {
            ch->Update();
        }
        if (serverHost.GetStats().activeConnections == static_cast<uint32_t>(CLIENT_COUNT)) {
            bool allClientReady = true;
            for (const auto &cid : clientConns) {
                if (!IsValid(cid)) {
                    allClientReady = false;
                }
            }
            if (allClientReady) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(serverHost.GetStats().activeConnections, static_cast<uint32_t>(CLIENT_COUNT));

    // Send 10 ordered messages per client concurrently across all 4 server I/O lanes.
    for (int m = 0; m < MSGS_PER_CLIENT; ++m) {
        const uint32_t seqVal = static_cast<uint32_t>(m + 1);
        const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(&seqVal), sizeof(seqVal));
        for (int i = 0; i < CLIENT_COUNT; ++i) {
            EXPECT_EQ(clientHosts[static_cast<size_t>(i)]->Send(clientConns[static_cast<size_t>(i)], 6, bytes,
                                                                DeliveryMode::ReliableOrdered),
                      NetResult::Ok);
        }
    }

    const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < recvDeadline) {
        serverHost.Update();
        for (auto &ch : clientHosts) {
            ch->Update();
        }
        size_t total = 0;
        for (const auto &kv : perConnOrder) {
            total += kv.second.size();
        }
        if (total == static_cast<size_t>(CLIENT_COUNT * MSGS_PER_CLIENT)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_FALSE(callbackOnWrongThread);
    ASSERT_EQ(perConnOrder.size(), static_cast<size_t>(CLIENT_COUNT));
    for (const auto &kv : perConnOrder) {
        ASSERT_EQ(kv.second.size(), static_cast<size_t>(MSGS_PER_CLIENT));
        for (int m = 0; m < MSGS_PER_CLIENT; ++m) {
            EXPECT_EQ(kv.second[static_cast<size_t>(m)], static_cast<uint32_t>(m + 1));
        }
    }

    // Verify connections were distributed across multiple lanes and NetBufferPool achieved cache hits.
    const NetworkHostStats stats = serverHost.GetStats();
    uint32_t activeLanes = 0;
    for (uint32_t l = 0; l < stats.laneCount; ++l) {
        if (stats.lanes[l].connections > 0u) {
            ++activeLanes;
        }
    }
    EXPECT_GE(activeLanes, 2u);
    EXPECT_GT(stats.poolHits, 0u);

    for (auto &ch : clientHosts) {
        ch->Stop();
    }
    serverHost.Stop();
    serverBackend.Shutdown();
}

TEST(AsioWebSocketTest, ConformanceOverPlainWsAndEncryptedWss)
{
    // 1. Plaintext RFC 6455 WebSocket (ws://).
    RunBackendConformance(
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioWebSocketBackend>(); },
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioWebSocketBackend>(); },
        "127.0.0.1:39664");

    // 2. TLS-encrypted RFC 6455 WebSocket (wss://) with mutual TLS verification.
    GeneratedCertPair ca;
    GeneratedCertPair server;
    GeneratedCertPair client;
    ASSERT_TRUE(GenerateCert("SkyWsCA", 101, true, nullptr, nullptr, ca));
    ASSERT_TRUE(GenerateCert("SkyWsServer", 102, false, ca.x509, ca.pkey, server));
    ASSERT_TRUE(GenerateCert("SkyWsClient", 103, false, ca.x509, ca.pkey, client));

    AsioWebSocketConfig serverCfg;
    serverCfg.tls.enabled    = true;
    serverCfg.tls.verifyPeer = true;
    serverCfg.tls.certPem    = server.certPem;
    serverCfg.tls.keyPem     = server.keyPem;
    serverCfg.tls.caPem      = ca.certPem;

    AsioWebSocketConfig clientCfg;
    clientCfg.tls.enabled    = true;
    clientCfg.tls.verifyPeer = true;
    clientCfg.tls.certPem    = client.certPem;
    clientCfg.tls.keyPem     = client.keyPem;
    clientCfg.tls.caPem      = ca.certPem;

    RunBackendConformance(
        [serverCfg]() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioWebSocketBackend>(serverCfg); },
        [clientCfg]() -> std::unique_ptr<INetBackend> { return std::make_unique<AsioWebSocketBackend>(clientCfg); },
        "127.0.0.1:39665");

    // Verify requireEncryption gate passes for wss:// and rejects ws://.
    AsioWebSocketBackend wssBackend(serverCfg);
    ASSERT_TRUE(wssBackend.Init());
    EXPECT_TRUE(wssBackend.GetCaps().encryption);
    NetworkHostConfig encHostCfg;
    encHostCfg.role              = NetworkRole::Server;
    encHostCfg.requireEncryption = true;
    NetworkHost encHost(encHostCfg);
    encHost.AttachBackend(NetworkRole::Server, &wssBackend);
    EXPECT_TRUE(encHost.Start());
    encHost.Stop();
    wssBackend.Shutdown();
}

TEST(AsioNetworkTest, MultiLaneMismatchHostLane1With4BackendLanesPumpsAllConnections)
{
    AsioTlsConfig serverCfg;
    serverCfg.ioLaneCount = 4;
    AsioTcpTlsBackend serverBackend(serverCfg);
    ASSERT_TRUE(serverBackend.Init());

    // Host uses default laneCount=1 while backend shards across 4 io_contexts.
    NetworkHostConfig srvHostCfg;
    srvHostCfg.role      = NetworkRole::Server;
    srvHostCfg.laneCount = 1;
    NetworkHost server(srvHostCfg);
    server.SetServer(true);
    server.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:39668"), 16), nullptr);
    ASSERT_TRUE(server.Start());

    std::atomic<uint32_t> serverReceived{0};
    server.RegisterChannelHandler(
        6, [&](ConnectionId id, ChannelId ch, MessageSequence, std::span<const uint8_t> data) {
            ++serverReceived;
            server.Send(id, ch, data, DeliveryMode::ReliableOrdered);
        });

    constexpr int CLIENT_COUNT = 6;
    std::vector<std::unique_ptr<AsioTcpTlsBackend>> clientBackends;
    std::vector<std::unique_ptr<NetworkHost>>       clients;
    std::vector<ConnectionId>                       clientConns(CLIENT_COUNT, INVALID_CONNECTION_ID);
    std::atomic<uint32_t>                           clientEchoes{0};

    for (int i = 0; i < CLIENT_COUNT; ++i) {
        auto cb = std::make_unique<AsioTcpTlsBackend>();
        ASSERT_TRUE(cb->Init());
        auto host = std::make_unique<NetworkHost>(NetworkHostConfig{});
        host->AttachBackend(NetworkRole::Client, cb.get());
        host->AddConnectObserver([&, i](ConnectionId id) { clientConns[i] = id; });
        host->RegisterChannelHandler(
            6, [&](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t>) { ++clientEchoes; });
        ASSERT_TRUE(host->Start());
        host->Connect(NetworkAddress::Parse("127.0.0.1:39668"));
        clientBackends.push_back(std::move(cb));
        clients.push_back(std::move(host));
    }

    std::vector<bool> sent(CLIENT_COUNT, false);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < deadline && clientEchoes.load() < CLIENT_COUNT) {
        server.Update();
        for (int i = 0; i < CLIENT_COUNT; ++i) {
            clients[i]->Update();
            if (!sent[i] && IsValid(clientConns[i])) {
                const uint8_t msg[4] = {0x11, 0x22, static_cast<uint8_t>(i), 0x44};
                if (clients[i]->Send(clientConns[i], 6, msg, DeliveryMode::ReliableOrdered) == NetResult::Ok) {
                    sent[i] = true;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    EXPECT_EQ(serverReceived.load(), static_cast<uint32_t>(CLIENT_COUNT));
    EXPECT_EQ(clientEchoes.load(), static_cast<uint32_t>(CLIENT_COUNT));

    for (int i = 0; i < CLIENT_COUNT; ++i) {
        clients[i]->Stop();
        clientBackends[i]->Shutdown();
    }
    server.Stop();
    serverBackend.Shutdown();
}

TEST(AsioNetworkTest, ControlServerEnforcesBearerAuthAndRejectsOversizedContentLength)
{
    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost host(srvCfg);
    host.SetServer(true);

    ControlPlaneService service(host, 5000);
    service.SetAdminBearerToken("top-secret-key");
    service.NotifyTick(host.Now());

    AsioControlServer server(service);
    ASSERT_TRUE(server.Start(NetworkAddress::Parse("127.0.0.1:39669")));

    std::atomic<bool> stopPump{false};
    std::thread pumpThread([&]() {
        while (!stopPump.load()) {
            server.Poll(10);
        }
    });

    const NetworkAddress addr = server.GetBoundAddress();
    ControlHttpResponse resp;
    // Unauthenticated POST /admin/drain -> 401.
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"POST", "/admin/drain", "", "{}", ""}, resp));
    EXPECT_EQ(resp.statusCode, 401u);

    // Authenticated POST /admin/drain -> 200.
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(
        addr, {"POST", "/admin/drain", "", "{}", "Bearer top-secret-key"}, resp));
    EXPECT_EQ(resp.statusCode, 200u);

    // Oversized Content-Length header -> immediate 413 without hanging.
    asio::io_context rawIo;
    asio::ip::tcp::socket rawSock(rawIo);
    asio::error_code ec;
    rawSock.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), addr.port), ec);
    ASSERT_FALSE(ec);
    const std::string hugeReq =
        "POST /admin/drain HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 999999999999\r\n\r\n";
    asio::write(rawSock, asio::buffer(hugeReq), ec);
    ASSERT_FALSE(ec);
    char buf[512] = {};
    const size_t n = rawSock.read_some(asio::buffer(buf, sizeof(buf)), ec);
    EXPECT_GT(n, 0u);
    EXPECT_NE(std::string(buf, n).find("413 Payload Too Large"), std::string::npos);

    stopPump.store(true);
    pumpThread.join();
    server.Stop();
}

TEST(AsioNetworkTest, WebSocketRejectsMalformedRfc6455ControlFramesAndRsvBits)
{
    AsioWebSocketBackend wsServer;
    ASSERT_TRUE(wsServer.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost server(srvCfg);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &wsServer));
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:39670"), 8), nullptr);
    ASSERT_TRUE(server.Start());

    std::atomic<uint32_t> disconnects{0};
    server.AddDisconnectObserver([&](ConnectionId, DisconnectReason) { ++disconnects; });

    std::atomic<bool> stopServer{false};
    std::thread serverThread([&]() {
        while (!stopServer.load()) {
            server.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    auto sendBadFrameAfterHandshake = [&](std::span<const uint8_t> badFrame) {
        asio::io_context io;
        asio::ip::tcp::socket sock(io);
        asio::error_code ec;
        sock.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 39670), ec);
        ASSERT_FALSE(ec);

        const std::string upgrade =
            "GET /ws HTTP/1.1\r\nHost: 127.0.0.1:39670\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        asio::write(sock, asio::buffer(upgrade), ec);
        ASSERT_FALSE(ec);
        char respBuf[512] = {};
        const size_t rn = sock.read_some(asio::buffer(respBuf, sizeof(respBuf)), ec);
        ASSERT_GT(rn, 0u);
        ASSERT_NE(std::string(respBuf, rn).find("101 Switching Protocols"), std::string::npos);

        asio::write(sock, asio::buffer(badFrame.data(), badFrame.size()), ec);
        ASSERT_FALSE(ec);
        // Server must close the connection on RFC 6455 protocol violation.
        char drain[64] = {};
        sock.read_some(asio::buffer(drain, sizeof(drain)), ec);
        EXPECT_TRUE(static_cast<bool>(ec));
    };

    // 1) Non-zero RSV1 bit on masked binary frame.
    const uint8_t rsvFrame[] = {0xC2, 0x80, 0x01, 0x02, 0x03, 0x04};
    sendBadFrameAfterHandshake(rsvFrame);

    // 2) Fragmented Ping control frame (FIN=0, opcode=0x9).
    const uint8_t fragPing[] = {0x09, 0x80, 0x01, 0x02, 0x03, 0x04};
    sendBadFrameAfterHandshake(fragPing);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline && disconnects.load() < 2u) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_GE(disconnects.load(), 2u);

    stopServer.store(true);
    serverThread.join();
    server.Stop();
    wsServer.Shutdown();
}

TEST(AsioNetworkTest, WebSocketCoalescedBurstMaintainsOrderAndCursorCompaction)
{
    AsioWebSocketBackend serverBackend;
    AsioWebSocketBackend clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost server(srvCfg);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:39671"), 8), nullptr);
    ASSERT_TRUE(server.Start());

    NetworkHostConfig cliCfg;
    cliCfg.role = NetworkRole::Client;
    NetworkHost client(cliCfg);
    ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(client.Start());

    ConnectionId clientConn = INVALID_CONNECTION_ID;
    client.AddConnectObserver([&](ConnectionId id) { clientConn = id; });

    constexpr uint32_t BURST_COUNT = 80;
    std::vector<uint32_t> received;
    received.reserve(BURST_COUNT);
    server.RegisterChannelHandler(
        CHANNEL_USER_BASE, [&](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t> payload) {
            if (payload.size() >= sizeof(uint32_t)) {
                uint32_t seq = 0;
                std::memcpy(&seq, payload.data(), sizeof(seq));
                received.push_back(seq);
            }
        });

    ASSERT_TRUE(IsValid(client.Connect(NetworkAddress::Parse("127.0.0.1:39671"))));
    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < connectDeadline && !IsValid(clientConn)) {
        server.Update();
        client.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(IsValid(clientConn));

    // Send 80 frames of 512B back-to-back (>40KB total) to exercise coalesced frames and readOffset compaction.
    std::vector<uint8_t> framePayload(512, 0xAB);
    for (uint32_t i = 0; i < BURST_COUNT; ++i) {
        std::memcpy(framePayload.data(), &i, sizeof(i));
        ASSERT_EQ(client.Send(clientConn, CHANNEL_USER_BASE, framePayload, DeliveryMode::ReliableOrdered),
                  NetResult::Ok);
    }

    const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < recvDeadline && received.size() < BURST_COUNT) {
        server.Update();
        client.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    ASSERT_EQ(received.size(), BURST_COUNT);
    for (uint32_t i = 0; i < BURST_COUNT; ++i) {
        EXPECT_EQ(received[i], i);
    }

    client.Stop();
    server.Stop();
    clientBackend.Shutdown();
    serverBackend.Shutdown();
}

TEST(AsioNetworkTest, WebSocketMultiLaneOwnedThreadPreservesPerConnectionOrder)
{
    AsioWebSocketConfig serverWsCfg;
    serverWsCfg.ioLaneCount = 4;
    AsioWebSocketBackend serverBackend(serverWsCfg);
    ASSERT_TRUE(serverBackend.Init());
    EXPECT_TRUE(serverBackend.GetCaps().threading.supportsPerLanePump);
    EXPECT_EQ(serverBackend.GetCaps().threading.ioThreadCount, 4u);

    NetworkHostConfig srvCfg;
    srvCfg.role      = NetworkRole::Server;
    srvCfg.laneCount = 4;
    srvCfg.ioWaitMs  = 2;
    NetworkHost serverHost(srvCfg);
    serverHost.SetServer(true);
    serverHost.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(serverHost.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:39672"), 16), nullptr);
    ASSERT_TRUE(serverHost.Start());

    const std::thread::id callerThreadId = std::this_thread::get_id();
    std::unordered_map<uint64_t, std::vector<uint32_t>> perConnOrder;
    bool wrongThread = false;
    serverHost.RegisterChannelHandler(
        CHANNEL_USER_BASE, [&](ConnectionId id, ChannelId, MessageSequence, std::span<const uint8_t> payload) {
            if (std::this_thread::get_id() != callerThreadId) {
                wrongThread = true;
            }
            if (payload.size() == sizeof(uint32_t)) {
                uint32_t v = 0;
                std::memcpy(&v, payload.data(), sizeof(v));
                perConnOrder[id.index].push_back(v);
            }
        });

    constexpr int CLIENT_COUNT = 6;
    constexpr int MSGS         = 8;
    std::vector<std::unique_ptr<AsioWebSocketBackend>> cliBackends;
    std::vector<std::unique_ptr<NetworkHost>>          cliHosts;
    std::vector<ConnectionId>                          cliConns(CLIENT_COUNT, INVALID_CONNECTION_ID);
    for (int i = 0; i < CLIENT_COUNT; ++i) {
        auto cb = std::make_unique<AsioWebSocketBackend>();
        ASSERT_TRUE(cb->Init());
        NetworkHostConfig cc;
        cc.role = NetworkRole::Client;
        auto ch = std::make_unique<NetworkHost>(cc);
        ASSERT_TRUE(ch->AttachBackend(NetworkRole::Client, cb.get()));
        ASSERT_TRUE(ch->Start());
        ch->AddConnectObserver([&cliConns, i](ConnectionId id) { cliConns[static_cast<size_t>(i)] = id; });
        ASSERT_TRUE(IsValid(ch->Connect(NetworkAddress::Parse("127.0.0.1:39672"))));
        cliBackends.push_back(std::move(cb));
        cliHosts.push_back(std::move(ch));
    }

    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < connectDeadline) {
        serverHost.Update();
        bool allReady = (serverHost.GetStats().activeConnections == static_cast<uint32_t>(CLIENT_COUNT));
        for (size_t i = 0; i < cliHosts.size(); ++i) {
            cliHosts[i]->Update();
            if (!IsValid(cliConns[i])) {
                allReady = false;
            }
        }
        if (allReady) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(serverHost.GetStats().activeConnections, static_cast<uint32_t>(CLIENT_COUNT));

    for (int m = 0; m < MSGS; ++m) {
        const uint32_t seq = static_cast<uint32_t>(m + 1);
        const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(&seq), sizeof(seq));
        for (int i = 0; i < CLIENT_COUNT; ++i) {
            ASSERT_EQ(cliHosts[static_cast<size_t>(i)]->Send(cliConns[static_cast<size_t>(i)], CHANNEL_USER_BASE, bytes,
                                                             DeliveryMode::ReliableOrdered),
                      NetResult::Ok);
        }
    }

    const auto recvDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < recvDeadline) {
        serverHost.Update();
        for (auto &ch : cliHosts) {
            ch->Update();
        }
        size_t total = 0;
        for (const auto &kv : perConnOrder) {
            total += kv.second.size();
        }
        if (total == static_cast<size_t>(CLIENT_COUNT * MSGS)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_FALSE(wrongThread);
    ASSERT_EQ(perConnOrder.size(), static_cast<size_t>(CLIENT_COUNT));
    for (const auto &kv : perConnOrder) {
        ASSERT_EQ(kv.second.size(), static_cast<size_t>(MSGS));
        for (int m = 0; m < MSGS; ++m) {
            EXPECT_EQ(kv.second[static_cast<size_t>(m)], static_cast<uint32_t>(m + 1));
        }
    }

    for (auto &ch : cliHosts) {
        ch->Stop();
    }
    for (auto &cb : cliBackends) {
        cb->Shutdown();
    }
    serverHost.Stop();
    serverBackend.Shutdown();
}
