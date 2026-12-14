//
// Created on 2026/12/13.
//

#include <network/asio/AsioWebSocketBackend.h>

#include "AsioCommon.h"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::net {

    namespace {

        constexpr const char *WS_GUID                = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        constexpr uint32_t    DEFAULT_MAX_CONNS      = 128;
        constexpr size_t      MAX_HTTP_HEADER_BYTES  = 8192;
        constexpr uint8_t     OP_CONTINUATION        = 0x0u;
        constexpr uint8_t     OP_BINARY              = 0x2u;
        constexpr uint8_t     OP_CLOSE               = 0x8u;
        constexpr uint8_t     OP_PING                = 0x9u;
        constexpr uint8_t     OP_PONG                = 0xAu;

        bool ContainsTokenIgnoreCase(std::string_view headerValue, std::string_view token)
        {
            size_t pos = 0;
            while (pos < headerValue.size()) {
                size_t comma = headerValue.find(',', pos);
                if (comma == std::string_view::npos) {
                    comma = headerValue.size();
                }
                if (asio_detail::EqualsIgnoreCase(asio_detail::TrimAscii(headerValue.substr(pos, comma - pos)), token)) {
                    return true;
                }
                pos = comma + 1u;
            }
            return false;
        }

        std::string Base64Encode(std::span<const uint8_t> data)
        {
            static constexpr char TABLE[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve(((data.size() + 2u) / 3u) * 4u);
            for (size_t i = 0; i < data.size(); i += 3u) {
                const uint32_t b0 = data[i];
                const uint32_t b1 = (i + 1u < data.size()) ? data[i + 1u] : 0u;
                const uint32_t b2 = (i + 2u < data.size()) ? data[i + 2u] : 0u;
                const uint32_t tri = (b0 << 16u) | (b1 << 8u) | b2;
                out.push_back(TABLE[(tri >> 18u) & 0x3Fu]);
                out.push_back(TABLE[(tri >> 12u) & 0x3Fu]);
                out.push_back((i + 1u < data.size()) ? TABLE[(tri >> 6u) & 0x3Fu] : '=');
                out.push_back((i + 2u < data.size()) ? TABLE[tri & 0x3Fu] : '=');
            }
            return out;
        }

        std::string ComputeAcceptKey(const std::string &clientKey)
        {
            const std::string combined = clientKey + WS_GUID;
            uint8_t           digest[20] = {};
            unsigned int      digestLen  = 0;
            EVP_Digest(combined.data(), combined.size(), digest, &digestLen, EVP_sha1(), nullptr);
            return Base64Encode(std::span<const uint8_t>(digest, digestLen));
        }

        bool ExtractHeaderValue(std::string_view headers, std::string_view headerName, std::string &outValue)
        {
            size_t pos = 0;
            while (pos < headers.size()) {
                size_t nl = headers.find('\n', pos);
                if (nl == std::string_view::npos) {
                    nl = headers.size();
                }
                const std::string_view line = headers.substr(pos, nl - pos);
                const size_t colon = line.find(':');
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

        std::vector<uint8_t> BuildWsFrame(uint8_t opcode, std::span<const uint8_t> payload, bool mask)
        {
            std::vector<uint8_t> frame;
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
                    maskKey[0] = 0x5Au;
                    maskKey[1] = 0xA5u;
                    maskKey[2] = 0x3Cu;
                    maskKey[3] = 0xC3u;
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
            return frame;
        }

    } // namespace

    struct AsioWebSocketBackend::Impl {
        using PendingEvent = asio_detail::PendingNetEvent;

        struct ConnRecord;
        using ListenerImpl = asio_detail::TcpListenerImpl<Impl, ConnRecord>;

        AsioWebSocketConfig                      config;
        NetworkBackendCaps                       caps;
        asio::io_context                         io;
        std::unique_ptr<asio::ssl::context>      serverSsl;
        std::unique_ptr<asio::ssl::context>      clientSsl;
        std::unique_ptr<asio::ip::tcp::acceptor> acceptor;
        std::unique_ptr<ListenerImpl>            listener;
        uint32_t                                 maxConnections = DEFAULT_MAX_CONNS;
        uint64_t                                 nextIndex      = 1;
        std::atomic<bool>                        wakeupPending{false};
        bool                                     shuttingDown   = false;
        mutable std::mutex                       connectionsMutex;
        std::unordered_map<uint64_t, std::shared_ptr<ConnRecord>> connections;
        std::deque<PendingEvent>                 events;

        explicit Impl(const AsioWebSocketConfig &cfg) : config(cfg)
        {
            caps.reliable                     = true;
            caps.unreliable                   = false;
            caps.ordered                      = true;
            caps.encryption                   = cfg.tls.enabled;
            caps.client                       = true;
            caps.server                       = true;
            caps.peerToPeer                   = false;
            caps.realSendSequence             = false;
            caps.defaultMode                  = DeliveryMode::ReliableOrdered;
            caps.threading.supportsCallerPump = true;
            caps.threading.supportsHostThread = true;
            caps.threading.backendOwnsThreads = false;
            caps.threading.threadSafeSend     = false;
            caps.threading.wakeupSupport      = true;
            caps.maxChannels                  = 1;
            caps.maxPayload                   = cfg.maxPayload > 0 ? cfg.maxPayload : 16384u;
            caps.mtu                          = 1500;
        }

        void StartAccept();
        void EmitDisconnect(const std::shared_ptr<ConnRecord> &rec, DisconnectReason reason);
    };

    struct AsioWebSocketBackend::Impl::ConnRecord : public INetConnection,
                                                    public std::enable_shared_from_this<ConnRecord> {
        Impl                                                 *owner = nullptr;
        ConnectionId                                          id;
        std::unique_ptr<asio::ip::tcp::socket>                plainSocket;
        std::unique_ptr<asio::ssl::stream<asio::ip::tcp::socket>> tlsStream;
        bool                                                  isTls             = false;
        bool                                                  isServerSide      = false;
        bool                                                  handshakeComplete = false;
        bool                                                  connectedEmitted  = false;
        bool                                                  disconnected      = false;
        bool                                                  closed            = false;
        bool                                                  closingAfterWrite = false;
        bool                                                  writeInFlight     = false;
        uint32_t                                              recvSeq           = 0;
        std::string                                           expectedAccept;
        std::string                                           hostHeader;
        std::array<uint8_t, 4096>                             readScratch{};
        std::vector<uint8_t>                                  readBuffer;
        std::vector<uint8_t>                                  fragmentBuffer;
        bool                                                  inFragment        = false;
        std::deque<std::vector<uint8_t>>                      writeQueue;

        ConnectionId GetId() const override { return id; }
        uint32_t     GetRttMs() const override { return 0; }

        asio::ip::tcp::socket &LowestSocket()
        {
            return isTls ? tlsStream->next_layer() : *plainSocket;
        }

        void QueueRawWrite(std::vector<uint8_t> &&raw)
        {
            writeQueue.push_back(std::move(raw));
            if (!writeInFlight && !closed) {
                StartWrite();
            }
        }

        NetResult Send(ChannelId /*channel*/, std::span<const uint8_t> payload, DeliveryMode mode) override
        {
            if (closed || disconnected || owner == nullptr) {
                return NetResult::NotConnected;
            }
            if (static_cast<uint8_t>(mode) >= static_cast<uint8_t>(DeliveryMode::Count) || !owner->caps.Supports(mode)) {
                return NetResult::UnsupportedDeliveryMode;
            }
            if (payload.size() > owner->caps.maxPayload) {
                return NetResult::PayloadTooLarge;
            }
            // RFC 6455: client frames MUST be masked; server frames MUST NOT be masked.
            std::vector<uint8_t> frame = BuildWsFrame(OP_BINARY, payload, !isServerSide);
            if (handshakeComplete) {
                QueueRawWrite(std::move(frame));
            } else {
                writeQueue.push_back(std::move(frame));
            }
            return NetResult::Ok;
        }

        void Close(DisconnectReason /*reason*/) override
        {
            if (closed) {
                return;
            }
            closed = true;
            asio_detail::CloseSocketNoThrow(LowestSocket());
            if (owner != nullptr) {
                std::lock_guard<std::mutex> lock(owner->connectionsMutex);
                owner->connections.erase(id.index);
            }
        }

        void StartTransportHandshake()
        {
            if (closed || owner == nullptr) {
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
            if (closed || owner == nullptr) {
                return;
            }
            if (!isServerSide) {
                uint8_t rawKey[16] = {};
                if (RAND_bytes(rawKey, sizeof(rawKey)) != 1) {
                    for (uint8_t i = 0; i < 16u; ++i) {
                        rawKey[i] = static_cast<uint8_t>(i * 13u + 7u);
                    }
                }
                const std::string key = Base64Encode(rawKey);
                expectedAccept        = ComputeAcceptKey(key);
                const std::string path = owner->config.path.empty() ? "/" : owner->config.path;
                const std::string req  = "GET " + path + " HTTP/1.1\r\n"
                                         "Host: " + hostHeader + "\r\n"
                                         "Upgrade: websocket\r\n"
                                         "Connection: Upgrade\r\n"
                                         "Sec-WebSocket-Key: " + key + "\r\n"
                                         "Sec-WebSocket-Version: 13\r\n\r\n";
                std::vector<uint8_t> reqBytes(req.begin(), req.end());
                // Put upgrade request at the front before any early queued frames.
                writeQueue.push_front(std::move(reqBytes));
                if (!writeInFlight && !closed) {
                    StartWrite();
                }
            }
            StartReadMore();
        }

        void StartWrite()
        {
            if (closed || writeInFlight || writeQueue.empty()) {
                return;
            }
            writeInFlight = true;
            auto self = shared_from_this();
            auto buf  = asio::buffer(writeQueue.front().data(), writeQueue.front().size());
            auto done = [self](const asio::error_code &ec, size_t) {
                self->writeInFlight = false;
                if (ec) {
                    self->HandleIoFailure(DisconnectReason::RemoteClose);
                    return;
                }
                if (!self->writeQueue.empty()) {
                    self->writeQueue.pop_front();
                }
                if (!self->writeQueue.empty() && !self->closed) {
                    self->StartWrite();
                } else if (self->closingAfterWrite && !self->closed) {
                    self->HandleIoFailure(DisconnectReason::RemoteClose);
                }
            };
            if (isTls) {
                asio::async_write(*tlsStream, buf, done);
            } else {
                asio::async_write(*plainSocket, buf, done);
            }
        }

        void StartReadMore()
        {
            if (closed) {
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
                if (!self->closed) {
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
                const std::string_view view(reinterpret_cast<const char *>(readBuffer.data()), readBuffer.size());
                const size_t endPos = view.find("\r\n\r\n");
                if (endPos == std::string_view::npos) {
                    if (readBuffer.size() > MAX_HTTP_HEADER_BYTES) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    return true;
                }
                const std::string_view headerBlock = view.substr(0, endPos);
                const size_t consumed = endPos + 4u;

                if (isServerSide) {
                    const size_t firstLineEnd = headerBlock.find("\r\n");
                    const std::string_view reqLine =
                        firstLineEnd == std::string_view::npos ? headerBlock : headerBlock.substr(0, firstLineEnd);
                    std::string wsKey;
                    std::string upgradeVal;
                    std::string connVal;
                    std::string versionVal;
                    if (reqLine.rfind("GET ", 0) != 0 ||
                        !ExtractHeaderValue(headerBlock, "Sec-WebSocket-Key", wsKey) || wsKey.empty() ||
                        !ExtractHeaderValue(headerBlock, "Upgrade", upgradeVal) ||
                        !asio_detail::EqualsIgnoreCase(upgradeVal, "websocket") ||
                        !ExtractHeaderValue(headerBlock, "Connection", connVal) ||
                        !ContainsTokenIgnoreCase(connVal, "upgrade") ||
                        !ExtractHeaderValue(headerBlock, "Sec-WebSocket-Version", versionVal) || versionVal != "13") {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    const std::string accept = ComputeAcceptKey(wsKey);
                    const std::string resp   = "HTTP/1.1 101 Switching Protocols\r\n"
                                               "Upgrade: websocket\r\n"
                                               "Connection: Upgrade\r\n"
                                               "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
                    readBuffer.erase(readBuffer.begin(), readBuffer.begin() + static_cast<ptrdiff_t>(consumed));
                    handshakeComplete = true;
                    QueueRawWrite(std::vector<uint8_t>(resp.begin(), resp.end()));
                    MarkConnected();
                } else {
                    const size_t firstLineEnd = headerBlock.find("\r\n");
                    const std::string_view statusLine =
                        firstLineEnd == std::string_view::npos ? headerBlock : headerBlock.substr(0, firstLineEnd);
                    std::string acceptHeader;
                    if (statusLine.rfind("HTTP/1.1 101", 0) != 0 ||
                        !ExtractHeaderValue(headerBlock, "Sec-WebSocket-Accept", acceptHeader) ||
                        acceptHeader != expectedAccept) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    readBuffer.erase(readBuffer.begin(), readBuffer.begin() + static_cast<ptrdiff_t>(consumed));
                    handshakeComplete = true;
                    MarkConnected();
                }
            }

            // Parse RFC 6455 frames from readBuffer.
            while (readBuffer.size() >= 2u && !closed && !closingAfterWrite) {
                const uint8_t b0     = readBuffer[0];
                const uint8_t b1     = readBuffer[1];
                const bool    fin    = (b0 & 0x80u) != 0u;
                const uint8_t rsv    = b0 & 0x70u;
                const uint8_t opcode = b0 & 0x0Fu;
                const bool    masked = (b1 & 0x80u) != 0u;
                uint64_t      len    = b1 & 0x7Fu;
                const bool    isCtrl = (opcode & 0x08u) != 0u;

                // RFC 6455 §5.2/§5.5: reject non-zero RSV bits, fragmented control frames, and >125B control payloads.
                if (rsv != 0u || (isCtrl && (!fin || len > 125u))) {
                    HandleIoFailure(DisconnectReason::ProtocolError);
                    return false;
                }

                // RFC 6455 §5.1: server MUST require masked frames from client; client MUST reject masked frames.
                if (isServerSide && !masked) {
                    HandleIoFailure(DisconnectReason::ProtocolError);
                    return false;
                }
                if (!isServerSide && masked) {
                    HandleIoFailure(DisconnectReason::ProtocolError);
                    return false;
                }

                size_t headerLen = 2u;
                if (len == 126u) {
                    if (readBuffer.size() < 4u) {
                        return true;
                    }
                    len       = (static_cast<uint64_t>(readBuffer[2]) << 8u) | static_cast<uint64_t>(readBuffer[3]);
                    headerLen = 4u;
                } else if (len == 127u) {
                    if (readBuffer.size() < 10u) {
                        return true;
                    }
                    len = 0;
                    for (int i = 0; i < 8; ++i) {
                        len = (len << 8u) | static_cast<uint64_t>(readBuffer[2u + static_cast<size_t>(i)]);
                    }
                    headerLen = 10u;
                }

                if (owner == nullptr || len > owner->caps.maxPayload) {
                    HandleIoFailure(DisconnectReason::ProtocolError);
                    return false;
                }
                const size_t maskLen  = masked ? 4u : 0u;
                const size_t totalLen = headerLen + maskLen + static_cast<size_t>(len);
                if (readBuffer.size() < totalLen) {
                    return true;
                }

                uint8_t maskKey[4] = {};
                if (masked) {
                    std::memcpy(maskKey, readBuffer.data() + headerLen, 4u);
                }

                std::vector<uint8_t> payload(readBuffer.begin() + static_cast<ptrdiff_t>(headerLen + maskLen),
                                             readBuffer.begin() + static_cast<ptrdiff_t>(totalLen));
                if (masked) {
                    for (size_t i = 0; i < payload.size(); ++i) {
                        payload[i] ^= maskKey[i & 3u];
                    }
                }
                readBuffer.erase(readBuffer.begin(), readBuffer.begin() + static_cast<ptrdiff_t>(totalLen));

                if (opcode == OP_PING) {
                    QueueRawWrite(BuildWsFrame(OP_PONG, payload, !isServerSide));
                    continue;
                }
                if (opcode == OP_PONG) {
                    continue;
                }
                if (opcode == OP_CLOSE) {
                    closingAfterWrite = true;
                    QueueRawWrite(BuildWsFrame(OP_CLOSE, {}, !isServerSide));
                    return false;
                }
                if (opcode == OP_BINARY || opcode == OP_CONTINUATION) {
                    if (opcode == OP_BINARY) {
                        if (inFragment) {
                            HandleIoFailure(DisconnectReason::ProtocolError);
                            return false;
                        }
                        fragmentBuffer.clear();
                        inFragment = !fin;
                    } else if (!inFragment) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    if (fragmentBuffer.size() + payload.size() > owner->caps.maxPayload) {
                        HandleIoFailure(DisconnectReason::ProtocolError);
                        return false;
                    }
                    if (fin && fragmentBuffer.empty()) {
                        PendingEvent ev;
                        ev.kind     = PendingEvent::Kind::Message;
                        ev.id       = id;
                        ev.channel  = 0;
                        ev.sequence = ++recvSeq;
                        ev.payload  = std::move(payload);
                        owner->events.push_back(std::move(ev));
                    } else {
                        fragmentBuffer.insert(fragmentBuffer.end(), payload.begin(), payload.end());
                        if (fin) {
                            inFragment = false;
                            PendingEvent ev;
                            ev.kind     = PendingEvent::Kind::Message;
                            ev.id       = id;
                            ev.channel  = 0;
                            ev.sequence = ++recvSeq;
                            ev.payload  = std::move(fragmentBuffer);
                            fragmentBuffer.clear();
                            owner->events.push_back(std::move(ev));
                        }
                    }
                } else {
                    HandleIoFailure(DisconnectReason::ProtocolError);
                    return false;
                }
            }
            return true;
        }

        void MarkConnected()
        {
            if (closed || disconnected || owner == nullptr) {
                return;
            }
            if (!connectedEmitted) {
                connectedEmitted = true;
                PendingEvent ev;
                ev.kind = PendingEvent::Kind::Connected;
                ev.id   = id;
                owner->events.push_back(std::move(ev));
            }
            if (!writeQueue.empty()) {
                StartWrite();
            }
        }

        void HandleIoFailure(DisconnectReason reason)
        {
            if (owner == nullptr || owner->shuttingDown || closed || disconnected) {
                return;
            }
            owner->EmitDisconnect(shared_from_this(), reason);
        }
    };

    void AsioWebSocketBackend::Impl::StartAccept()
    {
        if (!acceptor || !acceptor->is_open() || shuttingDown) {
            return;
        }
        auto socket = std::make_shared<asio::ip::tcp::socket>(io);
        acceptor->async_accept(*socket, [this, socket](const asio::error_code &ec) {
            if (shuttingDown) {
                return;
            }
            if (!ec) {
                bool accepted = false;
                std::shared_ptr<ConnRecord> rec;
                {
                    std::lock_guard<std::mutex> lock(connectionsMutex);
                    if (connections.size() < maxConnections) {
                        rec               = std::make_shared<ConnRecord>();
                        rec->owner        = this;
                        rec->id           = ConnectionId{nextIndex++, 1};
                        rec->isServerSide = true;
                        rec->isTls        = config.tls.enabled;
                        asio::error_code nodelayEc;
                        socket->set_option(asio::ip::tcp::no_delay(true), nodelayEc);
                        if (config.tls.enabled) {
                            rec->tlsStream = std::make_unique<asio::ssl::stream<asio::ip::tcp::socket>>(
                                std::move(*socket), *serverSsl);
                        } else {
                            rec->plainSocket = std::make_unique<asio::ip::tcp::socket>(std::move(*socket));
                        }
                        connections[rec->id.index] = rec;
                        accepted = true;
                    }
                }
                if (!accepted) {
                    asio::error_code closeEc;
                    socket->close(closeEc);
                } else {
                    rec->StartTransportHandshake();
                }
            }
            if (acceptor && acceptor->is_open() && !shuttingDown) {
                StartAccept();
            }
        });
    }

    void AsioWebSocketBackend::Impl::EmitDisconnect(const std::shared_ptr<ConnRecord> &rec, DisconnectReason reason)
    {
        if (!rec || rec->disconnected) {
            return;
        }
        rec->disconnected = true;
        rec->closed       = true;
        asio_detail::CloseSocketNoThrow(rec->LowestSocket(), false);
        {
            std::lock_guard<std::mutex> lock(connectionsMutex);
            connections.erase(rec->id.index);
        }
        if (rec->connectedEmitted) {
            PendingEvent ev;
            ev.kind   = PendingEvent::Kind::Disconnected;
            ev.id     = rec->id;
            ev.reason = reason;
            events.push_back(std::move(ev));
        }
    }

    AsioWebSocketBackend::AsioWebSocketBackend(const AsioWebSocketConfig &config)
        : impl(std::make_unique<Impl>(config))
    {
    }

    AsioWebSocketBackend::~AsioWebSocketBackend()
    {
        Shutdown();
    }

    const NetworkBackendCaps &AsioWebSocketBackend::GetCaps() const
    {
        return impl->caps;
    }

    bool AsioWebSocketBackend::Init()
    {
        impl->shuttingDown = false;
        return asio_detail::InitSslContexts(impl->config.tls, impl->serverSsl, impl->clientSsl);
    }

    void AsioWebSocketBackend::Shutdown()
    {
        if (!impl) {
            return;
        }
        impl->shuttingDown = true;
        if (impl->acceptor) {
            asio::error_code ec;
            impl->acceptor->close(ec);
            impl->acceptor.reset();
        }
        std::unordered_map<uint64_t, std::shared_ptr<Impl::ConnRecord>> conns;
        {
            std::lock_guard<std::mutex> lock(impl->connectionsMutex);
            conns.swap(impl->connections);
        }
        for (auto &entry : conns) {
            entry.second->Close(DisconnectReason::ServerShutdown);
        }
        impl->io.stop();
        impl->events.clear();
        impl->listener.reset();
    }

    INetListener *AsioWebSocketBackend::Listen(const ListenDesc &desc)
    {
        impl->maxConnections = desc.maxConnections > 0 ? desc.maxConnections : DEFAULT_MAX_CONNS;
        NetworkAddress reported;
        if (!asio_detail::BindTcpAcceptor(impl->io, desc.address, impl->acceptor, reported)) {
            return nullptr;
        }
        impl->listener          = std::make_unique<Impl::ListenerImpl>();
        impl->listener->owner   = impl.get();
        impl->listener->address = reported;
        impl->StartAccept();
        return impl->listener.get();
    }

    ConnectionId AsioWebSocketBackend::Connect(const ConnectDesc &desc)
    {
        asio::ip::address ip;
        if (!asio_detail::ParseIpAddress(desc.address, ip)) {
            return INVALID_CONNECTION_ID;
        }
        const asio::ip::tcp::endpoint ep(ip, desc.address.port);

        auto rec          = std::make_shared<Impl::ConnRecord>();
        rec->owner        = impl.get();
        rec->id           = ConnectionId{impl->nextIndex++, 1};
        rec->isServerSide = false;
        rec->isTls        = impl->config.tls.enabled;
        rec->hostHeader   = desc.address.ToString();
        if (impl->config.tls.enabled) {
            rec->tlsStream =
                std::make_unique<asio::ssl::stream<asio::ip::tcp::socket>>(impl->io, *impl->clientSsl);
        } else {
            rec->plainSocket = std::make_unique<asio::ip::tcp::socket>(impl->io);
        }
        {
            std::lock_guard<std::mutex> lock(impl->connectionsMutex);
            impl->connections[rec->id.index] = rec;
        }

        rec->LowestSocket().async_connect(ep, [rec](const asio::error_code &ec) {
            if (ec) {
                rec->HandleIoFailure(DisconnectReason::RemoteClose);
                return;
            }
            asio::error_code nodelayEc;
            rec->LowestSocket().set_option(asio::ip::tcp::no_delay(true), nodelayEc);
            rec->StartTransportHandshake();
        });
        return rec->id;
    }

    uint32_t AsioWebSocketBackend::Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        impl->io.restart();
        const bool woke = impl->wakeupPending.exchange(false);
        asio_detail::RunIoWithTimeoutNoThrow(impl->io, (waitMs == 0 || woke || !impl->events.empty()) ? 0u : waitMs);

        uint32_t delivered = 0;
        while (delivered < maxEvents && !impl->events.empty()) {
            Impl::PendingEvent ev = std::move(impl->events.front());
            impl->events.pop_front();
            asio_detail::DispatchNetEvent(sink, ev);
            ++delivered;
        }
        return delivered;
    }

    void AsioWebSocketBackend::Wakeup()
    {
        impl->wakeupPending.store(true);
        asio::post(impl->io, []() {});
    }

    INetConnection *AsioWebSocketBackend::GetConnection(ConnectionId id)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec.get();
    }

    NetResult AsioWebSocketBackend::SendById(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                             DeliveryMode mode)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec ? rec->Send(channel, payload, mode) : NetResult::NotConnected;
    }

    void AsioWebSocketBackend::CloseById(ConnectionId id, DisconnectReason reason)
    {
        if (auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id)) {
            rec->Close(reason);
        }
    }

    uint32_t AsioWebSocketBackend::GetConnectionRttMs(ConnectionId id)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec ? rec->GetRttMs() : 0u;
    }

} // namespace sky::net
