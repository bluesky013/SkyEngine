//
// Created on 2026/09/25.
//

#include <network/NetworkSession.h>

#include <network/detail/ByteCodec.h>

#include "crypto/Sha256.h"

#include <chrono>
#include <cstring>
#include <random>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#elif defined(__linux__)
#include <cerrno>
#include <sys/random.h>
#elif defined(__APPLE__)
#include <cstdlib>
#endif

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

    namespace {

        void WriteLe32(uint8_t *dst, uint32_t value)
        {
            for (uint32_t i = 0; i < 4u; ++i) {
                dst[i] = static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu);
            }
        }

        void WriteLe64(uint8_t *dst, uint64_t value)
        {
            for (uint32_t i = 0; i < 8u; ++i) {
                dst[i] = static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu);
            }
        }

    } // namespace

    uint32_t ResumeToken::Serialize(uint8_t *out, uint32_t capacity) const
    {
        if (out == nullptr || capacity < SERIALIZED_SIZE) {
            return 0;
        }
        out[0] = version;
        WriteLe32(out + 1u, keyId);
        WriteLe64(out + 5u, session);
        WriteLe64(out + 13u, issuedAtMs);
        WriteLe64(out + 21u, expiresAtMs);
        WriteLe64(out + 29u, nonce);
        std::memcpy(out + 37u, signature.data(), signature.size());
        return SERIALIZED_SIZE;
    }

    bool ResumeToken::Deserialize(const uint8_t *data, uint32_t size, ResumeToken &out)
    {
        if (data == nullptr || size != SERIALIZED_SIZE) {
            return false;
        }
        ByteReader  reader(std::span<const uint8_t>(data, size));
        ResumeToken parsed;
        if (!reader.U8(parsed.version) || parsed.version != CURRENT_VERSION) {
            return false;
        }
        if (!reader.U32(parsed.keyId) || !reader.U64(parsed.session) || !reader.U64(parsed.issuedAtMs) ||
            !reader.U64(parsed.expiresAtMs) || !reader.U64(parsed.nonce)) {
            return false;
        }
        std::span<const uint8_t> signatureBytes;
        if (!reader.Bytes(parsed.signature.size(), signatureBytes)) {
            return false;
        }
        std::memcpy(parsed.signature.data(), signatureBytes.data(), parsed.signature.size());
        out = parsed;
        return true;
    }

    bool ResumeKeyRing::IsZeroKey(const ResumeSecretKey &secret)
    {
        uint8_t acc = 0;
        for (const uint8_t b : secret) {
            acc |= b;
        }
        return acc == 0u;
    }

    ResumeSecretKey ResumeKeyRing::GenerateRandomKey()
    {
        ResumeSecretKey key{};
        bool            filled = false;
#if defined(_WIN32)
        filled = (BCryptGenRandom(nullptr, key.data(), static_cast<ULONG>(key.size()),
                                  BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0);
#elif defined(__linux__)
        size_t total = 0;
        while (total < key.size()) {
            const ssize_t n = ::getrandom(key.data() + total, key.size() - total, 0);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (n == 0) {
                break;
            }
            total += static_cast<size_t>(n);
        }
        filled = (total == key.size());
#elif defined(__APPLE__)
        arc4random_buf(key.data(), key.size());
        filled = true;
#endif
        if (!filled || IsZeroKey(key)) {
            std::random_device rd;
            uint32_t           words[8];
            for (uint32_t &w : words) {
                w = rd();
            }
            const uint64_t tick = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            std::array<uint8_t, sizeof(words) + sizeof(tick)> seedBytes{};
            std::memcpy(seedBytes.data(), words, sizeof(words));
            std::memcpy(seedBytes.data() + sizeof(words), &tick, sizeof(tick));
            key = Sha256(seedBytes);
            if (IsZeroKey(key)) {
                key[0] = 1u;
            }
        }
        return key;
    }

    ResumeSecretKey ResumeKeyRing::DeriveKeyFromSeed(uint64_t seed)
    {
        uint8_t raw[8];
        for (uint32_t i = 0; i < 8; ++i) {
            raw[i] = static_cast<uint8_t>((seed >> (i * 8u)) & 0xFFu);
        }
        return Sha256(std::span<const uint8_t>(raw, sizeof(raw)));
    }

    bool ResumeKeyRing::AddKey(uint32_t keyId, const ResumeSecretKey &secret, uint64_t validUntilMs, bool makeActive)
    {
        if (IsZeroKey(secret)) {
            return false;
        }
        if (keys.find(keyId) == keys.end() && keys.size() >= MAX_ENTRIES) {
            return false;
        }
        keys[keyId] = ResumeKeyEntry{keyId, secret, validUntilMs};
        if (makeActive || keys.size() == 1u) {
            activeKeyId = keyId;
        }
        return true;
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
        std::array<uint8_t, 37u> message{};
        message[0] = token.version;
        WriteLe32(message.data() + 1u, token.keyId);
        WriteLe64(message.data() + 5u, token.session);
        WriteLe64(message.data() + 13u, token.issuedAtMs);
        WriteLe64(message.data() + 21u, token.expiresAtMs);
        WriteLe64(message.data() + 29u, token.nonce);
        return HmacSha256(secret, message);
    }

    ResumeToken ResumeKeyRing::Issue(SessionId session, uint64_t nowMs, uint64_t ttlMs, uint64_t nonce) const
    {
        const auto it = keys.find(activeKeyId);
        if (it == keys.end() || IsZeroKey(it->second.secret)) {
            return ResumeToken{};
        }
        if (it->second.validUntilMs != 0 && nowMs > it->second.validUntilMs) {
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
        if (it == keys.end() || IsZeroKey(it->second.secret)) {
            return false;
        }
        if (it->second.validUntilMs != 0 && nowMs > it->second.validUntilMs) {
            return false;
        }
        const ResumeTokenSignature expected = SignWithKey(it->second.secret, token);
        uint8_t                    diff     = 0;
        for (uint32_t i = 0; i < expected.size(); ++i) {
            diff |= static_cast<uint8_t>(token.signature[i] ^ expected[i]);
        }
        if (diff != 0) {
            return false;
        }
        return nowMs <= token.expiresAtMs;
    }

    bool ResumeKeyRing::Serialize(std::vector<uint8_t> &out) const
    {
        out.clear();
        if (keys.empty() || keys.size() > MAX_ENTRIES) {
            return false;
        }
        ByteWriter writer(out);
        writer.U8(1);
        writer.U32(activeKeyId);
        writer.U16(static_cast<uint16_t>(keys.size()));
        for (const auto &entry : keys) {
            writer.U32(entry.second.keyId);
            writer.U64(entry.second.validUntilMs);
            writer.Bytes(entry.second.secret);
        }
        return true;
    }

    bool ResumeKeyRing::Deserialize(std::span<const uint8_t> data, ResumeKeyRing &out)
    {
        ByteReader reader(data);
        uint8_t    version  = 0;
        uint32_t   activeId = 0;
        uint16_t   count    = 0;
        if (!reader.U8(version) || version != 1 || !reader.U32(activeId) || !reader.U16(count) ||
            count == 0 || count > MAX_ENTRIES) {
            return false;
        }
        if (reader.Remaining() != static_cast<size_t>(count) * (4u + 8u + 32u)) {
            return false;
        }
        ResumeKeyRing parsed;
        for (uint16_t i = 0; i < count; ++i) {
            uint32_t                 keyId        = 0;
            uint64_t                 validUntilMs = 0;
            std::span<const uint8_t> secretBytes;
            if (!reader.U32(keyId) || !reader.U64(validUntilMs) || !reader.Bytes(32u, secretBytes)) {
                return false;
            }
            if (parsed.HasKey(keyId)) {
                return false;
            }
            ResumeSecretKey secret{};
            std::memcpy(secret.data(), secretBytes.data(), secret.size());
            if (!parsed.AddKey(keyId, secret, validUntilMs, false)) {
                return false;
            }
        }
        if (!reader.Rest().empty() || !parsed.SetActiveKey(activeId)) {
            return false;
        }
        out = std::move(parsed);
        return true;
    }

    ResumeTokenCodec::ResumeTokenCodec()
    {
        ring.AddKey(1u, ResumeKeyRing::GenerateRandomKey(), 0, true);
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
