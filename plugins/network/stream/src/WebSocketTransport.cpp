//
// Created on 2026/12/13.
//

#include <network/stream/WebSocketTransport.h>

#include "AsioStreamBase.h"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <array>
#include <cstring>
#include <string>

namespace sky::net {

    namespace {

        constexpr const char *WS_GUID                   = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        constexpr size_t      MAX_HTTP_HEADER_BYTES     = 8192;
        constexpr uint32_t    MAX_EMPTY_CONTINUATIONS   = 16;
        constexpr uint32_t    MAX_FRAGMENTS_PER_MESSAGE = 64;
        constexpr uint8_t     OP_CONTINUATION           = 0x0u;
        constexpr uint8_t     OP_BINARY                 = 0x2u;
        constexpr uint8_t     OP_CLOSE                  = 0x8u;
        constexpr uint8_t     OP_PING                   = 0x9u;
        constexpr uint8_t     OP_PONG                   = 0xAu;

        bool IsValidWsPath(std::string_view path)
        {
            if (path.empty()) {
                return true;
            }
            if (path == "*") {
                return true;
            }
            if (path.front() != '/') {
                return false;
            }
            for (char c : path) {
                if (c == '\r' || c == '\n' || c == ' ' || c == '\t' || static_cast<unsigned char>(c) < 0x20u) {
                    return false;
                }
            }
            return true;
        }

        bool ContainsTokenIgnoreCase(std::string_view headerValue, std::string_view token)
        {
            size_t pos = 0;
            while (pos < headerValue.size()) {
                size_t comma = headerValue.find(',', pos);
                if (comma == std::string_view::npos) {
                    comma = headerValue.size();
                }
                if (asio_detail::EqualsIgnoreCase(asio_detail::TrimAscii(headerValue.substr(pos, comma - pos)),
                                                  token)) {
                    return true;
                }
                pos = comma + 1u;
            }
            return false;
        }

        std::string Base64Encode(std::span<const uint8_t> data)
        {
            static constexpr char TABLE[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string           out;
            out.reserve(((data.size() + 2u) / 3u) * 4u);
            for (size_t i = 0; i < data.size(); i += 3u) {
                const uint32_t b0  = data[i];
                const uint32_t b1  = (i + 1u < data.size()) ? data[i + 1u] : 0u;
                const uint32_t b2  = (i + 2u < data.size()) ? data[i + 2u] : 0u;
                const uint32_t tri = (b0 << 16u) | (b1 << 8u) | b2;
                out.push_back(TABLE[(tri >> 18u) & 0x3Fu]);
                out.push_back(TABLE[(tri >> 12u) & 0x3Fu]);
                out.push_back((i + 1u < data.size()) ? TABLE[(tri >> 6u) & 0x3Fu] : '=');
                out.push_back((i + 2u < data.size()) ? TABLE[tri & 0x3Fu] : '=');
            }
            return out;
        }

        bool ComputeAcceptKey(const std::string &clientKey, std::string &outAccept)
        {
            const std::string combined   = clientKey + WS_GUID;
            uint8_t           digest[20] = {};
            unsigned int      digestLen  = 0;
            if (EVP_Digest(combined.data(), combined.size(), digest, &digestLen, EVP_sha1(), nullptr) != 1 ||
                digestLen != 20u) {
                return false;
            }
            outAccept = Base64Encode(std::span<const uint8_t>(digest, digestLen));
            return true;
        }

        bool ExtractHeaderValue(std::string_view headers, std::string_view headerName, std::string &outValue)
        {
            size_t pos = 0;
            while (pos < headers.size()) {
                size_t nl = headers.find('\n', pos);
                if (nl == std::string_view::npos) {
                    nl = headers.size();
                }
                const std::string_view line  = headers.substr(pos, nl - pos);
                const size_t           colon = line.find(':');
                if (colon != std::string_view::npos) {
                    if (asio_detail::EqualsIgnoreCase(asio_detail::TrimAscii(line.substr(0, colon)), headerName)) {
                        outValue = std::string(asio_detail::TrimAscii(line.substr(colon + 1u)));
                        return true;
                    }
                }
                pos = nl + 1u;
            }
            return false;
        }

        bool HasHeaderTokenIgnoreCase(std::string_view headers, std::string_view headerName, std::string_view token)
        {
            size_t pos = 0;
            while (pos < headers.size()) {
                size_t nl = headers.find('\n', pos);
                if (nl == std::string_view::npos) {
                    nl = headers.size();
                }
                const std::string_view line  = headers.substr(pos, nl - pos);
                const size_t           colon = line.find(':');
                if (colon != std::string_view::npos &&
                    asio_detail::EqualsIgnoreCase(asio_detail::TrimAscii(line.substr(0, colon)), headerName)) {
                    if (ContainsTokenIgnoreCase(asio_detail::TrimAscii(line.substr(colon + 1u)), token)) {
                        return true;
                    }
                }
                pos = nl + 1u;
            }
            return false;
        }

        bool MatchesConfiguredPath(std::string_view reqLine, std::string_view configuredPath)
        {
            const size_t firstSp = reqLine.find(' ');
            if (firstSp == std::string_view::npos || reqLine.substr(0, firstSp) != "GET") {
                return false;
            }
            const size_t secondSp = reqLine.find(' ', firstSp + 1u);
            if (secondSp == std::string_view::npos) {
                return false;
            }
            std::string_view target = reqLine.substr(firstSp + 1u, secondSp - firstSp - 1u);
            const size_t     qPos   = target.find('?');
            if (qPos != std::string_view::npos) {
                target = target.substr(0, qPos);
            }
            if (configuredPath.empty() || configuredPath == "*") {
                return !target.empty() && target.front() == '/';
            }
            return target == configuredPath;
        }

        bool BuildWsFrame(uint8_t opcode, std::span<const uint8_t> payload, bool mask, std::vector<uint8_t> &frame)
        {
            frame.clear();
            frame.reserve(14u + payload.size());
            frame.push_back(static_cast<uint8_t>(0x80u | (opcode & 0x0Fu)));

            const uint8_t maskBit = mask ? 0x80u : 0x00u;
            if (payload.size() <= 125u) {
                frame.push_back(static_cast<uint8_t>(maskBit | static_cast<uint8_t>(payload.size())));
            } else if (payload.size() <= 65535u) {
                frame.push_back(static_cast<uint8_t>(maskBit | 126u));
                frame.push_back(static_cast<uint8_t>((payload.size() >> 8u) & 0xFFu));
                frame.push_back(static_cast<uint8_t>(payload.size() & 0xFFu));
            } else {
                frame.push_back(static_cast<uint8_t>(maskBit | 127u));
                const uint64_t len64 = payload.size();
                for (int shift = 56; shift >= 0; shift -= 8) {
                    frame.push_back(static_cast<uint8_t>((len64 >> shift) & 0xFFu));
                }
            }

            uint8_t maskKey[4] = {};
            if (mask) {
                if (RAND_bytes(maskKey, sizeof(maskKey)) != 1) {
                    return false;
                }
                frame.insert(frame.end(), maskKey, maskKey + 4);
            }

            const size_t bodyStart = frame.size();
            frame.insert(frame.end(), payload.begin(), payload.end());
            if (mask) {
                for (size_t i = 0; i < payload.size(); ++i) {
                    frame[bodyStart + i] ^= maskKey[i & 3u];
                }
            }
            return true;
        }

        struct WsConn;
        using WsImplBase = asio_detail::AsioStreamTransportImpl<WsConn>;

        struct WsConn final : public asio_detail::StreamConnBase<WsConn, WsImplBase> {
            bool                             handshakeComplete  = false;
            uint32_t                         recvSeq            = 0;
            uint32_t                         emptyContinuations = 0;
            uint32_t                         fragmentCount      = 0;
            std::string                      expectedAccept;
            std::string                      hostHeader;
            std::array<uint8_t, 4096>        readScratch{};
            std::vector<uint8_t>             readBuffer;
            size_t                           readOffset = 0;
            std::vector<uint8_t>             fragmentBuffer;
            bool                             inFragment = false;
            std::deque<std::vector<uint8_t>> pendingDataFrames;

            void InitClientMeta(const NetworkAddress &addr) { hostHeader = addr.ToString(); }

            void ClearPendingBuffers() { pendingDataFrames.clear(); }

            bool CanGracefullyDrain() const
            {
                return !socketClosed.load() && handshakeComplete &&
                       (writeInFlight || !writeQueue.empty() || !pendingDataFrames.empty());
            }

            void FlushForGracefulDrain() { FlushPendingDataFrames(); }

            size_t         ReadableSize() const noexcept { return readBuffer.size() - readOffset; }
            const uint8_t *ReadableData() const noexcept { return readBuffer.data() + readOffset; }

            void ConsumeRead(size_t n)
            {
                readOffset += n;
                if (readOffset >= readBuffer.size()) {
                    readBuffer.clear();
                    readOffset = 0;
                } else if (readOffset >= 4096u && readOffset * 2u >= readBuffer.size()) {
                    readBuffer.erase(readBuffer.begin(), readBuffer.begin() + static_cast<ptrdiff_t>(readOffset));
                    readOffset = 0;
                }
            }

            bool QueueRawWrite(std::vector<uint8_t> &&raw, bool alreadyAccounted, bool bypassQuota = false)
            {
                const size_t bytes = raw.size();
                if (!alreadyAccounted) {
                    const size_t prev = queuedWriteBytes.fetch_add(bytes);
                    if (!bypassQuota && prev + bytes > asio_detail::MAX_WRITE_QUEUE_BYTES) {
                        queuedWriteBytes.fetch_sub(bytes);
                        return false;
                    }
                }
                writeQueue.push_back(std::move(raw));
                if (!writeInFlight && !socketClosed.load()) {
                    StartWrite();
                }
                return true;
            }

            void FlushPendingDataFrames()
            {
                while (!pendingDataFrames.empty()) {
                    writeQueue.push_back(std::move(pendingDataFrames.front()));
                    pendingDataFrames.pop_front();
                }
                if (!writeQueue.empty() && !writeInFlight && !socketClosed.load()) {
                    StartWrite();
                }
            }

            NetResult Send(std::span<const uint8_t> payload, DeliveryMode mode)
            {
                if (!acceptingWrites.load() || socketClosed.load() || disconnected.load() || owner == nullptr) {
                    return NetResult::NotConnected;
                }
                if (static_cast<uint8_t>(mode) >= static_cast<uint8_t>(DeliveryMode::Count) ||
                    !owner->caps.Supports(mode)) {
                    return NetResult::UnsupportedDeliveryMode;
                }
                if (payload.size() > owner->caps.maxPayload) {
                    return NetResult::PayloadTooLarge;
                }

                // RFC 6455: client frames MUST be masked; server frames MUST NOT be masked.
                std::vector<uint8_t> frame;
                if (!BuildWsFrame(OP_BINARY, payload, !isServerSide, frame)) {
                    return NetResult::Closed;
                }
                const size_t frameSize = frame.size();
                const size_t prevBytes = queuedWriteBytes.fetch_add(frameSize);
                if (prevBytes + frameSize > asio_detail::MAX_WRITE_QUEUE_BYTES) {
                    queuedWriteBytes.fetch_sub(frameSize);
                    return NetResult::QueueFull;
                }

                if (owner->laneWorkers.size() == 1u) {
                    if (handshakeComplete) {
                        QueueRawWrite(std::move(frame), true);
                    } else {
                        pendingDataFrames.push_back(std::move(frame));
                    }
                } else {
                    auto self = shared_from_this();
                    asio::post(owner->laneWorkers[laneIndex]->io,
                               [self, buf = std::move(frame), frameSize]() mutable {
                                   if (self->socketClosed.load() || self->disconnected.load()) {
                                       self->ReleaseWriteBytes(frameSize);
                                       return;
                                   }
                                   if (self->handshakeComplete) {
                                       self->QueueRawWrite(std::move(buf), true);
                                   } else {
                                       self->pendingDataFrames.push_back(std::move(buf));
                                   }
                               });
                    owner->laneWorkers[laneIndex]->wakeupPending.store(true);
                }
                return NetResult::Ok;
            }

            void StartServerHandshake() { StartTransportHandshake(); }
            void StartClientHandshake() { StartTransportHandshake(); }

            void StartTransportHandshake()
            {
                if (socketClosed.load() || !acceptingWrites.load() || owner == nullptr) {
                    return;
                }
                auto self = shared_from_this();
                if (isTls) {
                    const auto role = isServerSide ? asio::ssl::stream_base::server : asio::ssl::stream_base::client;
                    tlsStream->async_handshake(role, [self](const asio::error_code &ec) {
                        if (ec) {
                            self->HandleIoFailure(DisconnectReason::ProtocolError);
                            return;
                        }
                        self->StartWsHandshake();
                    });
                } else {
                    StartWsHandshake();
                }
            }

            void StartWsHandshake()
            {
                if (socketClosed.load() || !acceptingWrites.load() || owner == nullptr) {
                    return;
                }
                if (!isServerSide) {
                    uint8_t rawKey[16] = {};
                    if (RAND_bytes(rawKey, sizeof(rawKey)) != 1) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return;
                    }
                    const std::string key = Base64Encode(rawKey);
                    if (!ComputeAcceptKey(key, expectedAccept)) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return;
                    }
                    const std::string path = owner->config.path.empty() ? "/" : owner->config.path;
                    const std::string req  = "GET " + path + " HTTP/1.1\r\n"
                                             "Host: " + hostHeader + "\r\n"
                                             "Upgrade: websocket\r\n"
                                             "Connection: Upgrade\r\n"
                                             "Sec-WebSocket-Key: " + key + "\r\n"
                                             "Sec-WebSocket-Version: 13\r\n\r\n";
                    if (!QueueRawWrite(std::vector<uint8_t>(req.begin(), req.end()), false, true)) {
                        HandleIoFailure(DisconnectReason::Backpressure);
                        return;
                    }
                }
                StartReadMore();
            }

            void StartReadMore()
            {
                if (socketClosed.load() || closingAfterWrite) {
                    return;
                }
                auto self = shared_from_this();
                auto buf  = asio::buffer(readScratch.data(), readScratch.size());
                auto done = [self](const asio::error_code &ec, size_t bytesRead) {
                    if (ec || bytesRead == 0u) {
                        self->HandleIoFailure(DisconnectReason::RemoteClose);
                        return;
                    }
                    self->readBuffer.insert(self->readBuffer.end(), self->readScratch.begin(),
                                            self->readScratch.begin() + static_cast<ptrdiff_t>(bytesRead));
                    if (!self->ProcessBuffer()) {
                        return;
                    }
                    if (!self->socketClosed.load() && !self->closingAfterWrite) {
                        self->StartReadMore();
                    }
                };
                if (isTls) {
                    tlsStream->async_read_some(buf, done);
                } else {
                    plainSocket->async_read_some(buf, done);
                }
            }

            bool ProcessBuffer()
            {
                if (!handshakeComplete) {
                    const std::string_view view(reinterpret_cast<const char *>(ReadableData()), ReadableSize());
                    const size_t           endPos = view.find("\r\n\r\n");
                    if (endPos == std::string_view::npos) {
                        if (ReadableSize() > MAX_HTTP_HEADER_BYTES) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                        return true;
                    }
                    if (endPos > MAX_HTTP_HEADER_BYTES) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    const std::string_view headerBlock = view.substr(0, endPos);
                    const size_t           consumed    = endPos + 4u;

                    if (isServerSide) {
                        const size_t           firstLineEnd = headerBlock.find("\r\n");
                        const std::string_view reqLine =
                            firstLineEnd == std::string_view::npos ? headerBlock : headerBlock.substr(0, firstLineEnd);
                        std::string wsKey;
                        std::string upgradeVal;
                        std::string versionVal;
                        std::string accept;
                        if (!MatchesConfiguredPath(reqLine, owner != nullptr ? owner->config.path : std::string_view{}) ||
                            !ExtractHeaderValue(headerBlock, "Sec-WebSocket-Key", wsKey) || wsKey.empty() ||
                            !ExtractHeaderValue(headerBlock, "Upgrade", upgradeVal) ||
                            !asio_detail::EqualsIgnoreCase(upgradeVal, "websocket") ||
                            !HasHeaderTokenIgnoreCase(headerBlock, "Connection", "upgrade") ||
                            !ExtractHeaderValue(headerBlock, "Sec-WebSocket-Version", versionVal) ||
                            versionVal != "13" || !ComputeAcceptKey(wsKey, accept)) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                        const std::string resp = "HTTP/1.1 101 Switching Protocols\r\n"
                                                 "Upgrade: websocket\r\n"
                                                 "Connection: Upgrade\r\n"
                                                 "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
                        ConsumeRead(consumed);
                        handshakeComplete = true;
                        if (!QueueRawWrite(std::vector<uint8_t>(resp.begin(), resp.end()), false, true)) {
                            HandleIoFailure(DisconnectReason::Backpressure);
                            return false;
                        }
                        MarkConnected();
                    } else {
                        const size_t           firstLineEnd = headerBlock.find("\r\n");
                        const std::string_view statusLine =
                            firstLineEnd == std::string_view::npos ? headerBlock : headerBlock.substr(0, firstLineEnd);
                        std::string acceptHeader;
                        std::string upgradeVal;
                        const bool  is101 = (statusLine == "HTTP/1.1 101" || statusLine.rfind("HTTP/1.1 101 ", 0) == 0);
                        if (!is101 || !ExtractHeaderValue(headerBlock, "Upgrade", upgradeVal) ||
                            !asio_detail::EqualsIgnoreCase(upgradeVal, "websocket") ||
                            !HasHeaderTokenIgnoreCase(headerBlock, "Connection", "upgrade") ||
                            !ExtractHeaderValue(headerBlock, "Sec-WebSocket-Accept", acceptHeader) ||
                            acceptHeader != expectedAccept) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                        ConsumeRead(consumed);
                        handshakeComplete = true;
                        MarkConnected();
                    }
                }

                // Parse RFC 6455 frames from readBuffer via readOffset cursor.
                while (ReadableSize() >= 2u && !socketClosed.load() && !closingAfterWrite) {
                    const uint8_t *cur    = ReadableData();
                    const uint8_t  b0     = cur[0];
                    const uint8_t  b1     = cur[1];
                    const bool     fin    = (b0 & 0x80u) != 0u;
                    const uint8_t  rsv    = b0 & 0x70u;
                    const uint8_t  opcode = b0 & 0x0Fu;
                    const bool     masked = (b1 & 0x80u) != 0u;
                    uint64_t       len    = b1 & 0x7Fu;
                    const bool     isCtrl = (opcode & 0x08u) != 0u;

                    // RFC 6455 Section 5.2/5.5: reject RSV bits, fragmented control frames, and >125B control payloads.
                    if (rsv != 0u || (isCtrl && (!fin || len > 125u))) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    // RFC 6455 Section 5.1: server requires masked client frames; client rejects masked server frames.
                    if (isServerSide != masked) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }

                    size_t headerLen = 2u;
                    if (len == 126u) {
                        if (ReadableSize() < 4u) {
                            return true;
                        }
                        len       = (static_cast<uint64_t>(cur[2]) << 8u) | static_cast<uint64_t>(cur[3]);
                        headerLen = 4u;
                        if (len < 126u) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                    } else if (len == 127u) {
                        if (ReadableSize() < 10u) {
                            return true;
                        }
                        len = 0;
                        for (int i = 0; i < 8; ++i) {
                            len = (len << 8u) | static_cast<uint64_t>(cur[2u + static_cast<size_t>(i)]);
                        }
                        headerLen = 10u;
                        if ((len & (uint64_t{1} << 63)) != 0u || len < 65536u) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                    }

                    if (owner == nullptr || len > owner->caps.maxPayload) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    const size_t maskLen  = masked ? 4u : 0u;
                    const size_t totalLen = headerLen + maskLen + static_cast<size_t>(len);
                    if (ReadableSize() < totalLen) {
                        return true;
                    }

                    uint8_t maskKey[4] = {};
                    if (masked) {
                        std::memcpy(maskKey, cur + headerLen, 4u);
                    }

                    std::vector<uint8_t> payload(cur + headerLen + maskLen, cur + totalLen);
                    if (masked) {
                        for (size_t i = 0; i < payload.size(); ++i) {
                            payload[i] ^= maskKey[i & 3u];
                        }
                    }
                    ConsumeRead(totalLen);

                    if (opcode == OP_PING) {
                        std::vector<uint8_t> pong;
                        if (!BuildWsFrame(OP_PONG, payload, !isServerSide, pong) ||
                            !QueueRawWrite(std::move(pong), false)) {
                            HandleIoFailure(DisconnectReason::Backpressure);
                            return false;
                        }
                        continue;
                    }
                    if (opcode == OP_PONG) {
                        continue;
                    }
                    if (opcode == OP_CLOSE) {
                        if (payload.size() == 1u) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                        acceptingWrites.store(false);
                        closingAfterWrite         = true;
                        emitRemoteCloseAfterWrite = true;
                        std::vector<uint8_t> closeReply;
                        if (!BuildWsFrame(OP_CLOSE, {}, !isServerSide, closeReply) ||
                            !QueueRawWrite(std::move(closeReply), false, true)) {
                            if (owner != nullptr) {
                                owner->EmitDisconnect(shared_from_this(), DisconnectReason::RemoteClose);
                            }
                        }
                        return false;
                    }
                    if (opcode == OP_BINARY || opcode == OP_CONTINUATION) {
                        if (opcode == OP_BINARY) {
                            if (inFragment) {
                                HandleIoFailure(DisconnectReason::ProtocolError);
                                return false;
                            }
                            fragmentBuffer.clear();
                            emptyContinuations = 0;
                            fragmentCount      = 1;
                            inFragment         = !fin;
                        } else {
                            if (!inFragment || ++fragmentCount > MAX_FRAGMENTS_PER_MESSAGE) {
                                HandleIoFailure(DisconnectReason::ProtocolError);
                                return false;
                            }
                            if (payload.empty()) {
                                if (++emptyContinuations > MAX_EMPTY_CONTINUATIONS) {
                                    HandleIoFailure(DisconnectReason::ProtocolError);
                                    return false;
                                }
                            } else {
                                emptyContinuations = 0;
                            }
                        }
                        if (fragmentBuffer.size() + payload.size() > owner->caps.maxPayload) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                        if (fin && fragmentBuffer.empty()) {
                            inFragment         = false;
                            emptyContinuations = 0;
                            fragmentCount      = 0;
                            asio_detail::PendingNetEvent ev;
                            ev.kind     = asio_detail::PendingNetEvent::Kind::Message;
                            ev.id       = id;
                            ev.channel  = 0;
                            ev.sequence = ++recvSeq;
                            ev.payload  = std::move(payload);
                            owner->PushLaneEvent(laneIndex, std::move(ev));
                        } else {
                            fragmentBuffer.insert(fragmentBuffer.end(), payload.begin(), payload.end());
                            if (fin) {
                                inFragment         = false;
                                emptyContinuations = 0;
                                fragmentCount      = 0;
                                asio_detail::PendingNetEvent ev;
                                ev.kind     = asio_detail::PendingNetEvent::Kind::Message;
                                ev.id       = id;
                                ev.channel  = 0;
                                ev.sequence = ++recvSeq;
                                ev.payload  = std::move(fragmentBuffer);
                                fragmentBuffer.clear();
                                owner->PushLaneEvent(laneIndex, std::move(ev));
                            }
                        }
                    } else {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                }
                return !socketClosed.load() && !closingAfterWrite;
            }

            void MarkConnected()
            {
                if (socketClosed.load() || !acceptingWrites.load() || disconnected.load() || owner == nullptr ||
                    owner->shuttingDown.load()) {
                    return;
                }
                CancelConnectTimer();
                if (!connectedEmitted) {
                    connectedEmitted = true;
                    asio_detail::PendingNetEvent ev;
                    ev.kind = asio_detail::PendingNetEvent::Kind::Connected;
                    ev.id   = id;
                    owner->PushLaneEvent(laneIndex, std::move(ev));
                }
                FlushPendingDataFrames();
            }
        };

    } // namespace

    NetworkBackendCaps GetWebSocketTransportCaps(const TransportConfig &config)
    {
        return asio_detail::BuildStreamTransportCaps(config);
    }

    struct WebSocketTransport::Impl final : public WsImplBase {
        explicit Impl(const TransportConfig &cfg) : WsImplBase(cfg)
        {
            if (config.path.empty()) {
                config.path = "/";
            }
        }
    };

    WebSocketTransport::WebSocketTransport(const TransportConfig &config) : impl(std::make_unique<Impl>(config)) {}

    WebSocketTransport::~WebSocketTransport()
    {
        Shutdown();
    }

    const NetworkBackendCaps &WebSocketTransport::GetCaps() const { return impl->caps; }

    bool WebSocketTransport::Init()
    {
        if (!IsValidWsPath(impl->config.path)) {
            return false;
        }
        return impl->InitBase();
    }

    void WebSocketTransport::Shutdown()
    {
        if (impl) {
            impl->ShutdownBase();
        }
    }

    bool WebSocketTransport::Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut)
    {
        return impl->ListenBase(desc, boundAddressOut);
    }

    void           WebSocketTransport::StopListen() { impl->StopListenBase(); }
    bool           WebSocketTransport::IsListening() const { return impl->IsListeningBase(); }
    NetworkAddress WebSocketTransport::GetListenAddress() const { return impl->GetListenAddressBase(); }
    ConnectionId   WebSocketTransport::Connect(const ConnectDesc &desc) { return impl->ConnectBase(desc); }

    uint32_t WebSocketTransport::PumpLane(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        return impl->PumpLaneBase(laneIndex, sink, maxEvents, waitMs);
    }

    uint32_t WebSocketTransport::Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        return impl->PumpBase(sink, maxEvents, waitMs);
    }

    void WebSocketTransport::Wakeup()
    {
        for (uint32_t i = 0; i < static_cast<uint32_t>(impl->laneWorkers.size()); ++i) {
            impl->WakeupLaneInternal(i);
        }
    }

    void WebSocketTransport::WakeupLane(uint32_t laneIndex) { impl->WakeupLaneInternal(laneIndex); }

    NetResult WebSocketTransport::Send(ConnectionId id, ChannelId /*channel*/, std::span<const uint8_t> payload,
                                       DeliveryMode mode)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec ? rec->Send(payload, mode) : NetResult::NotConnected;
    }

    void WebSocketTransport::Close(ConnectionId id, DisconnectReason reason)
    {
        if (auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id)) {
            rec->Close(reason);
        }
    }

    uint32_t WebSocketTransport::GetRttMs(ConnectionId /*id*/) const { return 0u; }

} // namespace sky::net
