//
// Created on 2026/09/25.
//

#include <network/NetworkSession.h>

#include <network/detail/ByteCodec.h>

#include "crypto/Sha256.h"

#include <cstring>
#include <vector>

namespace sky::net {

    bool ResumeToken::IsZero() const
    {
        if (keyId != 0 || session != 0 || issuedAtMs != 0 || expiresAtMs != 0 || nonce != 0) {
            return false;
        }
        for (const uint8_t byte : signature) {
            if (byte != 0) {
                return false;
            }
        }
        return true;
    }

    uint32_t ResumeToken::Serialize(uint8_t *out, uint32_t capacity) const
    {
        if (out == nullptr || capacity < SERIALIZED_SIZE) {
            return 0;
        }
        std::vector<uint8_t> buffer;
        buffer.reserve(SERIALIZED_SIZE);
        ByteWriter writer(buffer);
        writer.U8(version);
        writer.U32(keyId);
        writer.U64(session);
        writer.U64(issuedAtMs);
        writer.U64(expiresAtMs);
        writer.U64(nonce);
        writer.Bytes(signature);
        std::memcpy(out, buffer.data(), SERIALIZED_SIZE);
        return SERIALIZED_SIZE;
    }

    bool ResumeToken::Deserialize(const uint8_t *data, uint32_t size, ResumeToken &out)
    {
        if (data == nullptr || size != SERIALIZED_SIZE) {
            return false;
        }
        ByteReader reader(std::span<const uint8_t>(data, size));
        ResumeToken parsed;
        if (!reader.U8(parsed.version) || parsed.version != CURRENT_VERSION) {
            return false;
        }
        if (!reader.U32(parsed.keyId) || !reader.U64(parsed.session) || !reader.U64(parsed.issuedAtMs) ||
            !reader.U64(parsed.expiresAtMs) || !reader.U64(parsed.nonce)) {
            return false;
        }
        std::span<const uint8_t> signatureBytes;
        if (!reader.Bytes(static_cast<uint32_t>(parsed.signature.size()), signatureBytes)) {
            return false;
        }
        std::memcpy(parsed.signature.data(), signatureBytes.data(), parsed.signature.size());
        out = parsed;
        return true;
    }

    ResumeSecretKey ResumeKeyRing::DeriveKeyFromSeed(uint64_t seed)
    {
        uint8_t raw[8];
        for (uint32_t i = 0; i < 8; ++i) {
            raw[i] = static_cast<uint8_t>((seed >> (i * 8u)) & 0xFFu);
        }
        return Sha256(std::span<const uint8_t>(raw, sizeof(raw)));
    }

    void ResumeKeyRing::AddKey(uint32_t keyId, const ResumeSecretKey &secret, uint64_t validUntilMs, bool makeActive)
    {
        keys[keyId] = ResumeKeyEntry{keyId, secret, validUntilMs};
        if (makeActive || keys.size() == 1u) {
            activeKeyId = keyId;
        }
    }

    bool ResumeKeyRing::SetActiveKey(uint32_t keyId)
    {
        if (keys.find(keyId) == keys.end()) {
            return false;
        }
        activeKeyId = keyId;
        return true;
    }

    void ResumeKeyRing::PruneExpired(uint64_t nowMs)
    {
        for (auto it = keys.begin(); it != keys.end();) {
            if (it->second.validUntilMs != 0 && nowMs > it->second.validUntilMs && it->first != activeKeyId) {
                it = keys.erase(it);
            } else {
                ++it;
            }
        }
    }

    ResumeTokenSignature ResumeKeyRing::SignWithKey(const ResumeSecretKey &secret, const ResumeToken &token)
    {
        std::vector<uint8_t> message;
        message.reserve(1 + 4 + 8 + 8 + 8 + 8);
        ByteWriter writer(message);
        writer.U8(token.version);
        writer.U32(token.keyId);
        writer.U64(token.session);
        writer.U64(token.issuedAtMs);
        writer.U64(token.expiresAtMs);
        writer.U64(token.nonce);
        return HmacSha256(secret, message);
    }

    ResumeToken ResumeKeyRing::Issue(SessionId session, uint64_t nowMs, uint64_t ttlMs, uint64_t nonce) const
    {
        const auto it = keys.find(activeKeyId);
        if (it == keys.end()) {
            return ResumeToken{};
        }
        ResumeToken token;
        token.version     = ResumeToken::CURRENT_VERSION;
        token.keyId       = it->second.keyId;
        token.session     = session.value;
        token.issuedAtMs  = nowMs;
        token.expiresAtMs = (UINT64_MAX - nowMs < ttlMs) ? UINT64_MAX : (nowMs + ttlMs);
        token.nonce       = nonce;
        token.signature   = SignWithKey(it->second.secret, token);
        return token;
    }

    bool ResumeKeyRing::Verify(const ResumeToken &token, uint64_t nowMs) const
    {
        if (token.version != ResumeToken::CURRENT_VERSION || token.session == 0 ||
            token.issuedAtMs > token.expiresAtMs) {
            return false;
        }
        const auto it = keys.find(token.keyId);
        if (it == keys.end()) {
            return false;
        }
        if (it->second.validUntilMs != 0 && nowMs > it->second.validUntilMs) {
            return false;
        }
        const ResumeTokenSignature expected = SignWithKey(it->second.secret, token);
        uint8_t diff = 0;
        for (uint32_t i = 0; i < expected.size(); ++i) {
            diff |= static_cast<uint8_t>(token.signature[i] ^ expected[i]);
        }
        if (diff != 0) {
            return false;
        }
        return nowMs <= token.expiresAtMs;
    }

    void ResumeKeyRing::Serialize(std::vector<uint8_t> &out) const
    {
        out.clear();
        ByteWriter writer(out);
        writer.U8(1);
        writer.U32(activeKeyId);
        writer.U16(static_cast<uint16_t>(keys.size()));
        for (const auto &entry : keys) {
            writer.U32(entry.second.keyId);
            writer.U64(entry.second.validUntilMs);
            writer.Bytes(entry.second.secret);
        }
    }

    bool ResumeKeyRing::Deserialize(std::span<const uint8_t> data, ResumeKeyRing &out)
    {
        constexpr uint16_t MAX_KEY_RING_ENTRIES = 256u;
        ByteReader reader(data);
        uint8_t  version     = 0;
        uint32_t activeId    = 0;
        uint16_t count       = 0;
        if (!reader.U8(version) || version != 1 || !reader.U32(activeId) || !reader.U16(count) ||
            count > MAX_KEY_RING_ENTRIES) {
            return false;
        }
        ResumeKeyRing parsed;
        for (uint16_t i = 0; i < count; ++i) {
            uint32_t keyId        = 0;
            uint64_t validUntilMs = 0;
            std::span<const uint8_t> secretBytes;
            if (!reader.U32(keyId) || !reader.U64(validUntilMs) || !reader.Bytes(32u, secretBytes)) {
                return false;
            }
            ResumeSecretKey secret{};
            std::memcpy(secret.data(), secretBytes.data(), secret.size());
            parsed.AddKey(keyId, secret, validUntilMs, false);
        }
        if (!reader.Rest().empty()) {
            return false;
        }
        if (count > 0 && !parsed.SetActiveKey(activeId)) {
            return false;
        }
        out = std::move(parsed);
        return true;
    }

    ResumeTokenCodec::ResumeTokenCodec(uint64_t seed)
    {
        ring.AddKey(1u, ResumeKeyRing::DeriveKeyFromSeed(seed), 0, true);
    }

    ResumeTokenCodec::ResumeTokenCodec(const ResumeKeyRing &inRing) : ring(inRing) {}

    ResumeToken ResumeTokenCodec::Issue(SessionId session, uint64_t nowMs, uint64_t ttlMs, uint64_t nonce) const
    {
        return ring.Issue(session, nowMs, ttlMs, nonce);
    }

    bool ResumeTokenCodec::Verify(const ResumeToken &token, uint64_t nowMs) const
    {
        return ring.Verify(token, nowMs);
    }

} // namespace sky::net
