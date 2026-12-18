//
// Created on 2026/12/13.
//

#include <network/stream/TcpTlsTransport.h>

#include <network/detail/ByteCodec.h>

#include "AsioStreamBase.h"

namespace sky::net {

    namespace {

        constexpr uint32_t FRAME_HEADER_SIZE = 8; // u32 payloadSize + u32 sendSequence

        struct TcpConn;
        using TcpImplBase = asio_detail::AsioStreamTransportImpl<TcpConn>;

        struct TcpConn final : public asio_detail::StreamConnBase<TcpConn, TcpImplBase> {
            uint32_t             nextSendSeq                   = 1;
            uint8_t              readHeader[FRAME_HEADER_SIZE] = {};
            std::vector<uint8_t> readBody;

            void InitClientMeta(const NetworkAddress &) {}
            void ClearPendingBuffers() {}

            bool CanGracefullyDrain() const
            {
                return !socketClosed.load() && (writeInFlight || !writeQueue.empty());
            }

            void FlushForGracefulDrain()
            {
                if (!writeInFlight && connectedEmitted) {
                    StartWrite();
                }
            }

            void EnqueueOnLane(std::vector<uint8_t> &&framed, size_t framedSize)
            {
                if (socketClosed.load() || disconnected.load()) {
                    ReleaseWriteBytes(framedSize);
                    return;
                }
                // Stamp sequence on lane thread so multi-sender wire order matches sequence order.
                const uint32_t seq = nextSendSeq++;
                framed[4]          = static_cast<uint8_t>(seq & 0xFFu);
                framed[5]          = static_cast<uint8_t>((seq >> 8u) & 0xFFu);
                framed[6]          = static_cast<uint8_t>((seq >> 16u) & 0xFFu);
                framed[7]          = static_cast<uint8_t>((seq >> 24u) & 0xFFu);
                writeQueue.push_back(std::move(framed));
                if (!writeInFlight && connectedEmitted) {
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

                const size_t framedSize = FRAME_HEADER_SIZE + payload.size();
                const size_t prevBytes  = queuedWriteBytes.fetch_add(framedSize);
                if (prevBytes + framedSize > asio_detail::MAX_WRITE_QUEUE_BYTES) {
                    queuedWriteBytes.fetch_sub(framedSize);
                    return NetResult::QueueFull;
                }

                std::vector<uint8_t> framed;
                framed.reserve(framedSize);
                ByteWriter writer(framed);
                writer.U32(static_cast<uint32_t>(payload.size()));
                writer.U32(0u);
                writer.Bytes(payload);

                if (owner->laneWorkers.size() == 1u) {
                    EnqueueOnLane(std::move(framed), framedSize);
                } else {
                    auto self = shared_from_this();
                    asio::post(owner->laneWorkers[laneIndex]->io,
                               [self, buf = std::move(framed), framedSize]() mutable {
                                   self->EnqueueOnLane(std::move(buf), framedSize);
                               });
                    owner->laneWorkers[laneIndex]->wakeupPending.store(true);
                }
                return NetResult::Ok;
            }

            void StartServerHandshake() { StartHandshakeOrRead(); }
            void StartClientHandshake() { StartHandshakeOrRead(); }

            void StartHandshakeOrRead()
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
                        self->MarkConnected();
                    });
                } else {
                    MarkConnected();
                }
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
                if (!writeQueue.empty() && !writeInFlight) {
                    StartWrite();
                }
                StartReadHeader();
            }

            void StartReadHeader()
            {
                if (socketClosed.load()) {
                    return;
                }
                auto self = shared_from_this();
                auto buf  = asio::buffer(readHeader, FRAME_HEADER_SIZE);
                auto done = [self](const asio::error_code &ec, size_t) {
                    if (ec) {
                        self->HandleIoFailure(DisconnectReason::RemoteClose);
                        return;
                    }
                    ByteReader reader(std::span<const uint8_t>(self->readHeader, FRAME_HEADER_SIZE));
                    uint32_t   length = 0;
                    uint32_t   seq    = 0;
                    if (!reader.U32(length) || !reader.U32(seq) || self->owner == nullptr ||
                        length > self->owner->caps.maxPayload) {
                        self->HandleIoFailure(DisconnectReason::ProtocolError);
                        return;
                    }
                    self->readBody.resize(length);
                    self->StartReadBody(seq);
                };
                if (isTls) {
                    asio::async_read(*tlsStream, buf, done);
                } else {
                    asio::async_read(*plainSocket, buf, done);
                }
            }

            void StartReadBody(uint32_t seq)
            {
                if (socketClosed.load()) {
                    return;
                }
                auto self = shared_from_this();
                auto buf  = asio::buffer(readBody.data(), readBody.size());
                auto done = [self, seq](const asio::error_code &ec, size_t) {
                    if (ec) {
                        self->HandleIoFailure(DisconnectReason::RemoteClose);
                        return;
                    }
                    if (self->owner != nullptr && !self->socketClosed.load()) {
                        asio_detail::PendingNetEvent ev;
                        ev.kind     = asio_detail::PendingNetEvent::Kind::Message;
                        ev.id       = self->id;
                        ev.channel  = 0;
                        ev.sequence = seq;
                        ev.payload  = std::move(self->readBody);
                        self->owner->PushLaneEvent(self->laneIndex, std::move(ev));
                        self->StartReadHeader();
                    }
                };
                if (isTls) {
                    asio::async_read(*tlsStream, buf, done);
                } else {
                    asio::async_read(*plainSocket, buf, done);
                }
            }
        };

    } // namespace

    NetworkBackendCaps GetTcpTlsTransportCaps(const TransportConfig &config)
    {
        return asio_detail::BuildStreamTransportCaps(config);
    }

    struct TcpTlsTransport::Impl final : public TcpImplBase {
        using TcpImplBase::TcpImplBase;
    };

    TcpTlsTransport::TcpTlsTransport(const TransportConfig &config) : impl(std::make_unique<Impl>(config)) {}

    TcpTlsTransport::~TcpTlsTransport()
    {
        Shutdown();
    }

    const NetworkBackendCaps &TcpTlsTransport::GetCaps() const { return impl->caps; }
    bool                      TcpTlsTransport::Init() { return impl->InitBase(); }

    void TcpTlsTransport::Shutdown()
    {
        if (impl) {
            impl->ShutdownBase();
        }
    }

    bool TcpTlsTransport::Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut)
    {
        return impl->ListenBase(desc, boundAddressOut);
    }

    void           TcpTlsTransport::StopListen() { impl->StopListenBase(); }
    bool           TcpTlsTransport::IsListening() const { return impl->IsListeningBase(); }
    NetworkAddress TcpTlsTransport::GetListenAddress() const { return impl->GetListenAddressBase(); }
    ConnectionId   TcpTlsTransport::Connect(const ConnectDesc &desc) { return impl->ConnectBase(desc); }

    uint32_t TcpTlsTransport::PumpLane(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        return impl->PumpLaneBase(laneIndex, sink, maxEvents, waitMs);
    }

    uint32_t TcpTlsTransport::Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        return impl->PumpBase(sink, maxEvents, waitMs);
    }

    void TcpTlsTransport::Wakeup()
    {
        for (uint32_t i = 0; i < static_cast<uint32_t>(impl->laneWorkers.size()); ++i) {
            impl->WakeupLaneInternal(i);
        }
    }

    void TcpTlsTransport::WakeupLane(uint32_t laneIndex) { impl->WakeupLaneInternal(laneIndex); }

    NetResult TcpTlsTransport::Send(ConnectionId id, ChannelId /*channel*/, std::span<const uint8_t> payload,
                                    DeliveryMode mode)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec ? rec->Send(payload, mode) : NetResult::NotConnected;
    }

    void TcpTlsTransport::Close(ConnectionId id, DisconnectReason reason)
    {
        if (auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id)) {
            rec->Close(reason);
        }
    }

    uint32_t TcpTlsTransport::GetRttMs(ConnectionId /*id*/) const { return 0u; }

} // namespace sky::net
