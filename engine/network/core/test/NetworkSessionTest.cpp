//
// Created on 2026/09/25.
//

#include <network/NetworkHost.h>
#include <network/NetworkSession.h>

#include "Harness.h"

#include <gtest/gtest.h>

using namespace sky::net;
using namespace sky::net::test;

TEST(NetworkResumeTokenTest, DefaultCodecUsesRandomCsprngKeyAndRejectsZeroKey)
{
    ResumeTokenCodec codecA;
    ResumeTokenCodec codecB;
    const ResumeToken tokA = codecA.Issue(SessionId{1}, 100, 1000, 1);
    EXPECT_FALSE(tokA.IsZero());
    EXPECT_TRUE(codecA.Verify(tokA, 200));
    // Distinct random default keys must not validate each other's tokens.
    EXPECT_FALSE(codecB.Verify(tokA, 200));

    ResumeKeyRing zeroRing;
    ResumeSecretKey allZero{};
    EXPECT_FALSE(zeroRing.AddKey(1, allZero, 0, true));
}

TEST(NetworkResumeTokenTest, IssueVerifyAndExpiry)
{
    ResumeTokenCodec codec(0xABCDEF);

    ResumeToken token = codec.Issue(SessionId{7}, 100, 1000, 1);
    EXPECT_TRUE(codec.Verify(token, 200));
    EXPECT_FALSE(codec.Verify(token, 1200));

    ResumeToken tampered = token;
    tampered.signature[0] ^= 0x1u;
    EXPECT_FALSE(codec.Verify(tampered, 200));

    ResumeToken wrongKey = ResumeTokenCodec(0x123456).Issue(SessionId{7}, 100, 1000, 1);
    EXPECT_FALSE(codec.Verify(wrongKey, 200));
}

TEST(NetworkResumeTokenTest, SerializeRoundTrip)
{
    ResumeTokenCodec codec(42);
    ResumeToken      token = codec.Issue(SessionId{99}, 500, 2000, 3);

    uint8_t buffer[ResumeToken::SERIALIZED_SIZE] = {};
    ASSERT_EQ(token.Serialize(buffer, sizeof(buffer)), ResumeToken::SERIALIZED_SIZE);

    ResumeToken restored;
    ASSERT_TRUE(ResumeToken::Deserialize(buffer, sizeof(buffer), restored));
    EXPECT_EQ(restored.session, token.session);
    EXPECT_EQ(restored.expiresAtMs, token.expiresAtMs);
    EXPECT_EQ(restored.nonce, token.nonce);
    EXPECT_EQ(restored.signature, token.signature);
}

TEST(NetworkSessionTest, ServerAssignsSessionOnConnect)
{
    NetPair pair;
    pair.ConnectAndSettle();
    ASSERT_EQ(pair.serverConnected, 1);

    SessionId serverSession = pair.server->GetSession(pair.serverConn);
    EXPECT_TRUE(IsValid(serverSession));
    EXPECT_EQ(pair.server->GetConnection(serverSession), pair.serverConn);

    SessionId clientSession = pair.client->GetSession(pair.clientConn);
    EXPECT_TRUE(IsValid(clientSession));
    EXPECT_EQ(clientSession, serverSession);
}

TEST(NetworkSessionTest, ReconnectRebindsSameSessionWithToken)
{
    NetPair pair;
    pair.ConnectAndSettle();
    ASSERT_TRUE(IsValid(pair.server->GetSession(pair.serverConn)));

    const SessionId   original = pair.server->GetSession(pair.serverConn);
    const ResumeToken token    = pair.client->GetResumeToken();
    ASSERT_FALSE(token.IsZero());

    pair.client->Connect(NetworkAddress::Parse(LOOPBACK_ADDR), &token);
    pair.Pump(20);

    EXPECT_TRUE(IsValid(pair.server->GetSession(pair.serverConn)));
    EXPECT_EQ(pair.server->GetSession(pair.serverConn), original);
}

TEST(NetworkSessionTest, HandoverHoldsMultipleConnectionsPerSession)
{
    NetPair pair;
    pair.ConnectAndSettle();

    const ConnectionId firstServerConn = pair.serverConn;
    const SessionId    session         = pair.server->GetSession(firstServerConn);
    ASSERT_TRUE(IsValid(session));

    // Unregistered connection handle must be rejected by BindSession.
    EXPECT_FALSE(pair.server->BindSession(ConnectionId{999, 1}, session));

    // A second real connection can be bound to the same session during handover.
    LoopbackTransport secondBackend(pair.hub);
    ASSERT_TRUE(secondBackend.Init());
    NetworkHost secondClient(ClientHostConfig());
    ASSERT_TRUE(secondClient.AttachTransport(NetworkRole::Client, &secondBackend));
    ConnectionId secondServerConn = INVALID_CONNECTION_ID;
    pair.server->AddConnectObserver([&](ConnectionId id) { secondServerConn = id; });
    secondClient.Connect(NetworkAddress::Parse(LOOPBACK_ADDR));
    for (int i = 0; i < 20 && !IsValid(secondServerConn); ++i) {
        pair.server->Update();
        secondClient.Update();
    }
    ASSERT_TRUE(IsValid(secondServerConn));
    ASSERT_NE(secondServerConn, firstServerConn);

    EXPECT_TRUE(pair.server->BindSession(secondServerConn, session));
    EXPECT_EQ(pair.server->GetSession(firstServerConn), session);
    EXPECT_EQ(pair.server->GetSession(secondServerConn), session);
    EXPECT_TRUE(IsValid(pair.server->GetConnection(session)));
}

TEST(NetworkResumeTokenTest, KeyRingRotationExpiryAndSerialization)
{
    ResumeKeyRing         ring;
    const ResumeSecretKey k1 = ResumeKeyRing::DeriveKeyFromSeed(0x1111);
    const ResumeSecretKey k2 = ResumeKeyRing::DeriveKeyFromSeed(0x2222);
    ASSERT_TRUE(ring.AddKey(1, k1, 1000, true));

    const ResumeToken t1 = ring.Issue(SessionId{42}, 100, 500, 7);
    EXPECT_EQ(t1.keyId, 1u);
    EXPECT_TRUE(ring.Verify(t1, 200));

    ASSERT_TRUE(ring.AddKey(2, k2, 5000, true));
    EXPECT_EQ(ring.ActiveKeyId(), 2u);
    EXPECT_TRUE(ring.Verify(t1, 300));

    const ResumeToken t2 = ring.Issue(SessionId{42}, 300, 500, 8);
    EXPECT_EQ(t2.keyId, 2u);
    EXPECT_TRUE(ring.Verify(t2, 400));

    std::vector<uint8_t> bytes;
    ring.Serialize(bytes);
    ResumeKeyRing restored;
    ASSERT_TRUE(ResumeKeyRing::Deserialize(bytes, restored));
    EXPECT_EQ(restored.ActiveKeyId(), 2u);
    EXPECT_TRUE(restored.Verify(t1, 300));
    EXPECT_TRUE(restored.Verify(t2, 400));

    restored.PruneExpired(1500);
    EXPECT_FALSE(restored.HasKey(1));
    EXPECT_TRUE(restored.HasKey(2));
}

TEST(NetworkSessionTest, ReplayedAndRevokedTokensAreRejected)
{
    NetPair pair;
    pair.ConnectAndSettle();
    const SessionId   original = pair.server->GetSession(pair.serverConn);
    const ResumeToken token    = pair.client->GetResumeToken();
    ASSERT_TRUE(IsValid(original));
    ASSERT_FALSE(token.IsZero());

    pair.client->Connect(NetworkAddress::Parse(LOOPBACK_ADDR), &token);
    pair.Pump(20);
    EXPECT_EQ(pair.server->GetSession(pair.serverConn), original);

    pair.client->Connect(NetworkAddress::Parse(LOOPBACK_ADDR), &token);
    pair.Pump(20);
    EXPECT_NE(pair.server->GetSession(pair.serverConn), original);
    EXPECT_GE(pair.server->GetStats().protocolErrors, 1u);

    const SessionId   activeSession = pair.server->GetSession(pair.serverConn);
    const ResumeToken activeToken   = pair.client->GetResumeToken();
    pair.server->RevokeSession(activeSession);
    pair.Pump(10);
    EXPECT_TRUE(pair.server->IsSessionRevoked(activeSession, pair.server->Now()));

    const int beforeProtoErrors = static_cast<int>(pair.server->GetStats().protocolErrors);
    pair.client->Connect(NetworkAddress::Parse(LOOPBACK_ADDR), &activeToken);
    pair.Pump(20);
    EXPECT_GT(static_cast<int>(pair.server->GetStats().protocolErrors), beforeProtoErrors);
}

TEST(NetworkSessionTest, ServerRejectsForgedHelloAckRedirectAndReclaimsSessionOnDisconnect)
{
    NetPair pair;
    pair.ConnectAndSettle();
    const SessionId originalSession = pair.server->GetSession(pair.serverConn);
    ASSERT_TRUE(IsValid(originalSession));

    bool serverRedirectFired = false;
    pair.server->AddRedirectObserver(
        [&](const NetworkAddress &, SessionId, const ResumeToken &) { serverRedirectFired = true; });

    ResumeToken forgedToken;
    forgedToken.version     = ResumeToken::CURRENT_VERSION;
    forgedToken.keyId       = 1;
    forgedToken.session     = 0x1337ull;
    forgedToken.issuedAtMs  = 100;
    forgedToken.expiresAtMs = 999999;
    uint8_t tokenBytes[ResumeToken::SERIALIZED_SIZE] = {};
    ASSERT_EQ(forgedToken.Serialize(tokenBytes, sizeof(tokenBytes)), ResumeToken::SERIALIZED_SIZE);

    std::vector<uint8_t> forgedHelloAck;
    forgedHelloAck.push_back(CONTROL_CHANNEL);
    forgedHelloAck.push_back(0);
    forgedHelloAck.push_back(static_cast<uint8_t>(NetControlType::HelloAck));
    for (int i = 0; i < 8; ++i) {
        forgedHelloAck.push_back(static_cast<uint8_t>((0x1337ull >> (i * 8)) & 0xFFu));
    }
    forgedHelloAck.insert(forgedHelloAck.end(), tokenBytes, tokenBytes + sizeof(tokenBytes));

    ASSERT_EQ(pair.clientBackend.Send(pair.clientConn, 0, forgedHelloAck, DeliveryMode::ReliableOrdered),
              NetResult::Ok);

    const std::string    addr = "127.0.0.1:9999";
    std::vector<uint8_t> forgedRedirect;
    forgedRedirect.push_back(CONTROL_CHANNEL);
    forgedRedirect.push_back(0);
    forgedRedirect.push_back(static_cast<uint8_t>(NetControlType::Redirect));
    forgedRedirect.push_back(static_cast<uint8_t>(addr.size() & 0xFFu));
    forgedRedirect.push_back(static_cast<uint8_t>((addr.size() >> 8u) & 0xFFu));
    forgedRedirect.insert(forgedRedirect.end(), addr.begin(), addr.end());
    forgedRedirect.insert(forgedRedirect.end(), tokenBytes, tokenBytes + sizeof(tokenBytes));
    ASSERT_EQ(pair.clientBackend.Send(pair.clientConn, 0, forgedRedirect, DeliveryMode::ReliableOrdered),
              NetResult::Ok);

    const uint64_t protoErrBefore = pair.server->GetStats().protocolErrors;
    pair.Pump(10);
    EXPECT_EQ(pair.server->GetSession(pair.serverConn), originalSession);
    EXPECT_FALSE(serverRedirectFired);
    EXPECT_GE(pair.server->GetStats().protocolErrors, protoErrBefore + 2u);

    pair.client->Disconnect(pair.clientConn, DisconnectReason::LocalClose);
    pair.Pump(10);
    EXPECT_FALSE(IsValid(pair.server->GetSession(pair.serverConn)));
    EXPECT_FALSE(IsValid(pair.server->GetConnection(originalSession)));

    std::vector<uint8_t> trailingToken(tokenBytes, tokenBytes + sizeof(tokenBytes));
    trailingToken.push_back(0xFF);
    ResumeToken parsed;
    EXPECT_FALSE(ResumeToken::Deserialize(trailingToken.data(), static_cast<uint32_t>(trailingToken.size()), parsed));

    ResumeKeyRing ring;
    ASSERT_TRUE(ring.AddKey(1, ResumeKeyRing::DeriveKeyFromSeed(42), 0, true));
    const ResumeToken clamped = ring.Issue(SessionId{1}, UINT64_MAX - 10u, 1000u, 1u);
    EXPECT_EQ(clamped.expiresAtMs, UINT64_MAX);
    EXPECT_TRUE(ring.Verify(clamped, UINT64_MAX - 5u));

    std::vector<uint8_t> ringBytes;
    ring.Serialize(ringBytes);
    ringBytes.push_back(0xAA);
    ResumeKeyRing restored;
    EXPECT_FALSE(ResumeKeyRing::Deserialize(ringBytes, restored));
}
