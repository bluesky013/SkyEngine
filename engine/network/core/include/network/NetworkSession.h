//
// Created on 2026/09/25.
//

#pragma once

#include <network/ConnectionId.h>

#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::net {

    using ResumeSecretKey      = std::array<uint8_t, 32>;
    using ResumeTokenSignature = std::array<uint8_t, 32>;

    // Stateless, expiring, HMAC-SHA256-signed resume token (v2, 69 bytes).
    struct ResumeToken {
        static constexpr uint8_t  CURRENT_VERSION = 2;
        static constexpr uint32_t SERIALIZED_SIZE = 1 + 4 + 8 + 8 + 8 + 8 + 32;

        uint8_t              version     = CURRENT_VERSION;
        uint32_t             keyId       = 0;
        uint64_t             session     = 0;
        uint64_t             issuedAtMs  = 0;
        uint64_t             expiresAtMs = 0;
        uint64_t             nonce       = 0;
        ResumeTokenSignature signature{};

        bool IsZero() const;

        uint32_t    Serialize(uint8_t *out, uint32_t capacity) const;
        static bool Deserialize(const uint8_t *data, uint32_t size, ResumeToken &out);
    };

    struct ResumeKeyEntry {
        uint32_t        keyId        = 0;
        ResumeSecretKey secret{};
        uint64_t        validUntilMs = 0; // 0 = no key expiry
    };

    // Multi-version 256-bit signing key ring enabling zero-downtime key rotation across servers.
    class ResumeKeyRing {
    public:
        static constexpr uint16_t MAX_ENTRIES = 256u;

        bool AddKey(uint32_t keyId, const ResumeSecretKey &secret, uint64_t validUntilMs = 0, bool makeActive = true);
        bool SetActiveKey(uint32_t keyId);
        void PruneExpired(uint64_t nowMs);

        uint32_t ActiveKeyId() const { return activeKeyId; }
        bool     HasKey(uint32_t keyId) const { return keys.find(keyId) != keys.end(); }
        size_t   KeyCount() const { return keys.size(); }

        ResumeToken Issue(SessionId session, uint64_t nowMs, uint64_t ttlMs, uint64_t nonce) const;
        bool        Verify(const ResumeToken &token, uint64_t nowMs) const;

        bool        Serialize(std::vector<uint8_t> &out) const;
        static bool Deserialize(std::span<const uint8_t> data, ResumeKeyRing &out);

        static bool            IsZeroKey(const ResumeSecretKey &secret);
        static ResumeSecretKey GenerateRandomKey();
        static ResumeSecretKey DeriveKeyFromSeed(uint64_t seed);

    private:
        static ResumeTokenSignature SignWithKey(const ResumeSecretKey &secret, const ResumeToken &token);

        uint32_t                                     activeKeyId = 0;
        std::unordered_map<uint32_t, ResumeKeyEntry> keys;
    };

    // Default constructor generates a fresh CSPRNG 256-bit key (never a fixed zero secret).
    class ResumeTokenCodec {
    public:
        ResumeTokenCodec();
        explicit ResumeTokenCodec(uint64_t seed);
        explicit ResumeTokenCodec(const ResumeKeyRing &ring);

        ResumeToken Issue(SessionId session, uint64_t nowMs, uint64_t ttlMs, uint64_t nonce) const;
        bool        Verify(const ResumeToken &token, uint64_t nowMs) const;

        const ResumeKeyRing &KeyRing() const { return ring; }
        ResumeKeyRing       &MutableKeyRing() { return ring; }

    private:
        ResumeKeyRing ring;
    };

} // namespace sky::net
