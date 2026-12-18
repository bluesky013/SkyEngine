//
// Created on 2026/12/13.
//

#include <network/TransportRegistry.h>
#include <network/stream/StreamTransports.h>

#include "Conformance.h"
#include "AsioCommon.h"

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
        char      *data = nullptr;
        const long len  = BIO_get_mem_data(bio, &data);
        return (data != nullptr && len > 0) ? std::string(data, static_cast<size_t>(len)) : std::string{};
    }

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
        if (certBio == nullptr || keyBio == nullptr || PEM_write_bio_X509(certBio, cert) != 1 ||
            PEM_write_bio_PrivateKey(keyBio, key, nullptr, nullptr, 0, nullptr, nullptr) != 1) {
            BIO_free(certBio);
            BIO_free(keyBio);
            X509_free(cert);
            EVP_PKEY_free(key);
            return false;
        }
        out.certPem = BioToString(certBio);
        out.keyPem  = BioToString(keyBio);
        BIO_free(certBio);
        BIO_free(keyBio);

        if (out.x509 != nullptr) {
            X509_free(out.x509);
        }
        if (out.pkey != nullptr) {
            EVP_PKEY_free(out.pkey);
        }
        out.pkey = key;
        out.x509 = cert;
        return true;
    }

} // namespace

TEST(StreamTransportTest, TcpConformanceAndRegistryFactory)
{
    RegisterStreamTransportFactories();
    EXPECT_TRUE(TransportRegistry::Get().Has("tcp"));
    EXPECT_TRUE(TransportRegistry::Get().Has("ws"));

    RunTransportConformance(
        []() -> TransportPtr { return MakeTransportPtr<TcpTlsTransport>(); },
        []() -> TransportPtr { return MakeTransportPtr<TcpTlsTransport>(); },
        "127.0.0.1:0");

    UnregisterStreamTransportFactories();
}

TEST(StreamTransportTest, MutualTlsConformanceAndHostnameVerification)
{
    GeneratedCertPair ca;
    GeneratedCertPair serverCert;
    GeneratedCertPair clientCert;
    ASSERT_TRUE(GenerateCert("SkyTestCA", 1, true, nullptr, nullptr, ca));
    ASSERT_TRUE(GenerateCert("SkyTestServer", 2, false, ca.x509, ca.pkey, serverCert));
    ASSERT_TRUE(GenerateCert("SkyTestClient", 3, false, ca.x509, ca.pkey, clientCert));

    TransportConfig serverCfg;
    serverCfg.tls.enabled    = true;
    serverCfg.tls.verifyPeer = true;
    serverCfg.tls.certPem    = serverCert.certPem;
    serverCfg.tls.keyPem     = serverCert.keyPem;
    serverCfg.tls.caPem      = ca.certPem;

    TransportConfig clientCfg;
    clientCfg.tls.enabled            = true;
    clientCfg.tls.verifyPeer         = true;
    clientCfg.tls.certPem            = clientCert.certPem;
    clientCfg.tls.keyPem             = clientCert.keyPem;
    clientCfg.tls.caPem              = ca.certPem;
    clientCfg.tls.expectedServerName = "SkyTestServer";

    RunTransportConformance(
        [&]() -> TransportPtr { return MakeTransportPtr<TcpTlsTransport>(serverCfg); },
        [&]() -> TransportPtr { return MakeTransportPtr<TcpTlsTransport>(clientCfg); },
        "127.0.0.1:0");

    // Wrong expectedServerName must fail TLS handshake cleanly and emit OnError (never connect).
    TransportConfig badHostCfg       = clientCfg;
    badHostCfg.tls.expectedServerName = "WrongServerName";
    TcpTlsTransport serverTransport(serverCfg);
    TcpTlsTransport badClientTransport(badHostCfg);
    ASSERT_TRUE(serverTransport.Init());
    ASSERT_TRUE(badClientTransport.Init());

    NetworkHostConfig sCfg;
    sCfg.role              = NetworkRole::Server;
    sCfg.requireEncryption = true;
    NetworkHost serverHost(sCfg);
    serverHost.SetServer(true);
    ASSERT_TRUE(serverHost.AttachTransport(NetworkRole::Server, &serverTransport));
    ASSERT_TRUE(serverHost.Start());
    NetworkAddress bound;
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:0"), 4, &bound));

    NetworkHostConfig cCfg;
    cCfg.role              = NetworkRole::Client;
    cCfg.requireEncryption = true;
    NetworkHost clientHost(cCfg);
    ASSERT_TRUE(clientHost.AttachTransport(NetworkRole::Client, &badClientTransport));
    ASSERT_TRUE(clientHost.Start());

    bool connected = false;
    bool gotError  = false;
    clientHost.SetConnectHandler([&](ConnectionId) { connected = true; });
    clientHost.SetErrorHandler([&](ConnectionId, NetResult) { gotError = true; });
    clientHost.Connect(bound);
    ASSERT_TRUE(PumpUntil(clientHost, serverHost, [&]() { return gotError; }, 3000));
    EXPECT_FALSE(connected);
    EXPECT_TRUE(gotError);
}

TEST(StreamTransportTest, MultiLaneOwnedThreadShardingPreservesOrderAndReusesPool)
{
    TransportConfig serverCfg;
    serverCfg.ioLaneCount = 4;
    TcpTlsTransport serverBackend(serverCfg);
    ASSERT_TRUE(serverBackend.Init());
    EXPECT_TRUE(serverBackend.GetCaps().threading.supportsPerLanePump);
    EXPECT_EQ(serverBackend.GetCaps().threading.ioThreadCount, 4u);

    NetworkHostConfig srvHostCfg;
    srvHostCfg.role      = NetworkRole::Server;
    srvHostCfg.laneCount = 4;
    srvHostCfg.ioWaitMs  = 2;
    NetworkHost serverHost(srvHostCfg);
    serverHost.SetServer(true);
    serverHost.SetTokenCodec(ResumeTokenCodec(0x4C414E4534ull));
    serverHost.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(serverHost.AttachTransport(NetworkRole::Server, &serverBackend));
    NetworkAddress bound;
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:0"), 16, &bound));
    ASSERT_TRUE(serverHost.Start());

    const std::thread::id                               callerThreadId = std::this_thread::get_id();
    std::unordered_map<uint64_t, std::vector<uint32_t>> perConnOrder;
    bool                                                callbackOnWrongThread = false;
    serverHost.RegisterChannelHandler(
        CHANNEL_USER_BASE, [&](ConnectionId id, ChannelId, MessageSequence, std::span<const uint8_t> payload) {
            if (std::this_thread::get_id() != callerThreadId) {
                callbackOnWrongThread = true;
            }
            if (payload.size() == sizeof(uint32_t)) {
                uint32_t v = 0;
                std::memcpy(&v, payload.data(), sizeof(v));
                perConnOrder[id.index].push_back(v);
            }
        });

    constexpr int                                CLIENT_COUNT    = 6;
    constexpr int                                MSGS_PER_CLIENT = 10;
    std::vector<std::unique_ptr<TcpTlsTransport>> clientBackends;
    std::vector<std::unique_ptr<NetworkHost>>    clientHosts;
    std::vector<ConnectionId>                    clientConns(CLIENT_COUNT, INVALID_CONNECTION_ID);
    for (int i = 0; i < CLIENT_COUNT; ++i) {
        auto cb = std::make_unique<TcpTlsTransport>();
        ASSERT_TRUE(cb->Init());
        NetworkHostConfig cc;
        cc.role = NetworkRole::Client;
        auto ch = std::make_unique<NetworkHost>(cc);
        ASSERT_TRUE(ch->AttachTransport(NetworkRole::Client, cb.get()));
        ch->AddConnectObserver([&clientConns, i](ConnectionId id) { clientConns[static_cast<size_t>(i)] = id; });
        ch->Connect(bound);
        clientBackends.push_back(std::move(cb));
        clientHosts.push_back(std::move(ch));
    }

    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < connectDeadline) {
        serverHost.Update();
        bool allAuth = (serverHost.GetStats().activeConnections == static_cast<uint32_t>(CLIENT_COUNT));
        for (size_t i = 0; i < clientHosts.size(); ++i) {
            clientHosts[i]->Update();
            if (!IsValid(clientConns[i]) || !clientHosts[i]->IsAuthenticated(clientConns[i])) {
                allAuth = false;
            }
        }
        if (allAuth) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(serverHost.GetStats().activeConnections, static_cast<uint32_t>(CLIENT_COUNT));

    for (int m = 0; m < MSGS_PER_CLIENT; ++m) {
        const uint32_t                 seqVal = static_cast<uint32_t>(m + 1);
        const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(&seqVal), sizeof(seqVal));
        for (int i = 0; i < CLIENT_COUNT; ++i) {
            EXPECT_EQ(clientHosts[static_cast<size_t>(i)]->Send(clientConns[static_cast<size_t>(i)], CHANNEL_USER_BASE,
                                                                bytes, DeliveryMode::ReliableOrdered),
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

    const NetworkHostStats stats = serverHost.GetStats();
    uint32_t               activeLanes = 0;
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

TEST(StreamTransportTest, WebSocketConformanceOverPlainWsAndEncryptedWss)
{
    TransportConfig wsCfg;
    wsCfg.path = "/ws";
    RunTransportConformance(
        [wsCfg]() -> TransportPtr { return MakeTransportPtr<WebSocketTransport>(wsCfg); },
        [wsCfg]() -> TransportPtr { return MakeTransportPtr<WebSocketTransport>(wsCfg); },
        "127.0.0.1:0");

    GeneratedCertPair ca;
    GeneratedCertPair server;
    GeneratedCertPair client;
    ASSERT_TRUE(GenerateCert("SkyWsCA", 101, true, nullptr, nullptr, ca));
    ASSERT_TRUE(GenerateCert("SkyWsServer", 102, false, ca.x509, ca.pkey, server));
    ASSERT_TRUE(GenerateCert("SkyWsClient", 103, false, ca.x509, ca.pkey, client));

    TransportConfig serverCfg;
    serverCfg.path           = "/ws";
    serverCfg.tls.enabled    = true;
    serverCfg.tls.verifyPeer = true;
    serverCfg.tls.certPem    = server.certPem;
    serverCfg.tls.keyPem     = server.keyPem;
    serverCfg.tls.caPem      = ca.certPem;

    TransportConfig clientCfg;
    clientCfg.path                   = "/ws";
    clientCfg.tls.enabled            = true;
    clientCfg.tls.verifyPeer         = true;
    clientCfg.tls.certPem            = client.certPem;
    clientCfg.tls.keyPem             = client.keyPem;
    clientCfg.tls.caPem              = ca.certPem;
    clientCfg.tls.expectedServerName = "SkyWsServer";

    RunTransportConformance(
        [serverCfg]() -> TransportPtr { return MakeTransportPtr<WebSocketTransport>(serverCfg); },
        [clientCfg]() -> TransportPtr { return MakeTransportPtr<WebSocketTransport>(clientCfg); },
        "127.0.0.1:0");
}

TEST(StreamTransportTest, WebSocketRejectsMalformedRfc6455FramesWrongPathAndCoalescedBurstWorks)
{
    TransportConfig wsCfg;
    wsCfg.path = "/ws";
    WebSocketTransport wsServer(wsCfg);
    ASSERT_TRUE(wsServer.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost server(srvCfg);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachTransport(NetworkRole::Server, &wsServer));
    NetworkAddress bound;
    ASSERT_TRUE(server.Listen(NetworkAddress::Parse("127.0.0.1:0"), 16, &bound));
    ASSERT_TRUE(server.Start());

    std::atomic<uint32_t> disconnects{0};
    server.AddDisconnectObserver([&](ConnectionId, DisconnectReason) { ++disconnects; });

    std::atomic<bool> stopServer{false};
    std::thread       serverThread([&]() {
        while (!stopServer.load()) {
            server.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    // Wrong path must be rejected before 101 Switching Protocols.
    {
        asio::io_context      io;
        asio::ip::tcp::socket sock(io);
        asio::error_code      ec;
        sock.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), bound.port), ec);
        ASSERT_FALSE(ec);
        const std::string badUpgrade =
            "GET /wrong HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        asio::write(sock, asio::buffer(badUpgrade), ec);
        ASSERT_FALSE(ec);
        char buf[64] = {};
        sock.read_some(asio::buffer(buf, sizeof(buf)), ec);
        EXPECT_TRUE(static_cast<bool>(ec));
    }

    auto sendBadFrameAfterHandshake = [&](std::span<const uint8_t> badFrame) {
        asio::io_context      io;
        asio::ip::tcp::socket sock(io);
        asio::error_code      ec;
        sock.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), bound.port), ec);
        ASSERT_FALSE(ec);

        const std::string upgrade =
            "GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        asio::write(sock, asio::buffer(upgrade), ec);
        ASSERT_FALSE(ec);
        char         respBuf[512] = {};
        const size_t rn           = sock.read_some(asio::buffer(respBuf, sizeof(respBuf)), ec);
        ASSERT_GT(rn, 0u);
        ASSERT_NE(std::string(respBuf, rn).find("101 Switching Protocols"), std::string::npos);

        asio::write(sock, asio::buffer(badFrame.data(), badFrame.size()), ec);
        ASSERT_FALSE(ec);
        char drain[64] = {};
        sock.read_some(asio::buffer(drain, sizeof(drain)), ec);
        EXPECT_TRUE(static_cast<bool>(ec));
    };

    const uint8_t rsvFrame[] = {0xC2, 0x80, 0x01, 0x02, 0x03, 0x04};
    sendBadFrameAfterHandshake(rsvFrame);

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

TEST(StreamTransportTest, WebSocketCoalescedBurstMaintainsOrderAndCursorCompaction)
{
    WebSocketTransport serverBackend;
    WebSocketTransport clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost server(srvCfg);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachTransport(NetworkRole::Server, &serverBackend));
    NetworkAddress bound;
    ASSERT_TRUE(server.Listen(NetworkAddress::Parse("127.0.0.1:0"), 8, &bound));
    ASSERT_TRUE(server.Start());

    NetworkHostConfig cliCfg;
    cliCfg.role = NetworkRole::Client;
    NetworkHost client(cliCfg);
    ASSERT_TRUE(client.AttachTransport(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(client.Start());

    ConnectionId clientConn = INVALID_CONNECTION_ID;
    client.AddConnectObserver([&](ConnectionId id) { clientConn = id; });

    constexpr uint32_t    BURST_COUNT = 80;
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

    ASSERT_TRUE(IsValid(client.Connect(bound)));
    ASSERT_TRUE(PumpUntil(client, server,
                          [&]() { return IsValid(clientConn) && client.IsAuthenticated(clientConn); }, 3000));

    std::vector<uint8_t> framePayload(512, 0xAB);
    for (uint32_t i = 0; i < BURST_COUNT; ++i) {
        std::memcpy(framePayload.data(), &i, sizeof(i));
        ASSERT_EQ(client.Send(clientConn, CHANNEL_USER_BASE, framePayload, DeliveryMode::ReliableOrdered),
                  NetResult::Ok);
    }

    ASSERT_TRUE(PumpUntil(client, server, [&]() { return received.size() >= BURST_COUNT; }, 3000));
    ASSERT_EQ(received.size(), BURST_COUNT);
    for (uint32_t i = 0; i < BURST_COUNT; ++i) {
        EXPECT_EQ(received[i], i);
    }

    client.Stop();
    server.Stop();
    clientBackend.Shutdown();
    serverBackend.Shutdown();
}
