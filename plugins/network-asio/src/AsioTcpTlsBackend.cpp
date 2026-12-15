//
// Created on 2026/12/13.
//

#include <network/asio/AsioTcpTlsBackend.h>

#include <network/detail/ByteCodec.h>

#include "AsioCommon.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace sky::net {

    namespace {

        constexpr uint32_t FRAME_HEADER_SIZE       = 8; // u32 payloadSize + u32 sendSequence
        constexpr uint32_t DEFAULT_MAX_PAYLOAD     = 16384;
        constexpr uint32_t DEFAULT_MAX_CONNECTIONS = 128;

    } // namespace

    struct AsioTcpTlsBackend::Impl {
        using PendingEvent = asio_detail::PendingNetEvent;

        struct LaneWorker {
            asio::io_context         io;
            asio::steady_timer       pollTimer{io};
            std::mutex               eventMutex;
            std::deque<PendingEvent> events;
            std::atomic<bool>        wakeupPending{false};
        };

        struct ConnRecord;
        using ListenerImpl = asio_detail::TcpListenerImpl<Impl, ConnRecord>;

        AsioTlsConfig                            tlsConfig;
        NetworkBackendCaps                       caps;
        std::vector<std::unique_ptr<LaneWorker>> laneWorkers;
        std::unique_ptr<asio::ssl::context>      serverSsl;
        std::unique_ptr<asio::ssl::context>      clientSsl;
        std::unique_ptr<asio::ip::tcp::acceptor> acceptor;
        std::unique_ptr<ListenerImpl>            listener;
        uint32_t                                 maxConnections = DEFAULT_MAX_CONNECTIONS;
        std::atomic<uint64_t>                    nextIndex{1};
        std::atomic<bool>                        shuttingDown{false};
        mutable std::mutex                       connectionsMutex;
        std::unordered_map<uint64_t, std::shared_ptr<ConnRecord>> connections;

        explicit Impl(const AsioTlsConfig &cfg) : tlsConfig(cfg)
        {
            const uint32_t laneCount = std::clamp<uint32_t>(cfg.ioLaneCount, 1u, 16u);
            laneWorkers.reserve(laneCount);
            for (uint32_t i = 0; i < laneCount; ++i) {
                laneWorkers.push_back(std::make_unique<LaneWorker>());
            }

            caps.reliable                      = true;
            caps.unreliable                    = false;
            caps.ordered                       = true;
            caps.encryption                    = cfg.enabled;
            caps.client                        = true;
            caps.server                        = true;
            caps.peerToPeer                    = false;
            caps.realSendSequence              = true;
            caps.defaultMode                   = DeliveryMode::ReliableOrdered;
            caps.threading.supportsCallerPump  = true;
            caps.threading.supportsHostThread  = true;
            caps.threading.backendOwnsThreads  = false;
            caps.threading.threadSafeSend      = false;
            caps.threading.wakeupSupport       = true;
            caps.threading.supportsPerLanePump = laneCount > 1u;
            caps.threading.ioThreadCount       = laneCount;
            caps.maxChannels                   = 1;
            caps.maxPayload                    = DEFAULT_MAX_PAYLOAD;
            caps.mtu                           = 1500;
        }

        uint32_t LaneForId(ConnectionId id) const
        {
            return laneWorkers.size() > 1u ? static_cast<uint32_t>(ConnectionIdHash{}(id) % laneWorkers.size()) : 0u;
        }

        void PushLaneEvent(uint32_t laneIndex, PendingEvent &&ev)
        {
            LaneWorker &worker = *laneWorkers[laneIndex];
            std::lock_guard<std::mutex> lock(worker.eventMutex);
            worker.events.push_back(std::move(ev));
        }

        void WakeupLaneInternal(uint32_t laneIndex)
        {
            if (laneIndex >= laneWorkers.size()) {
                return;
            }
            laneWorkers[laneIndex]->wakeupPending.store(true);
            asio::post(laneWorkers[laneIndex]->io, []() {});
        }

        void StartAccept();
        void EmitDisconnect(const std::shared_ptr<ConnRecord> &rec, DisconnectReason reason);
    };

    struct AsioTcpTlsBackend::Impl::ConnRecord : public INetConnection,
                                                 public std::enable_shared_from_this<ConnRecord> {
        Impl                                                 *owner = nullptr;
        ConnectionId                                          id;
        uint32_t                                              laneIndex = 0;
        std::unique_ptr<asio::ip::tcp::socket>                plainSocket;
        std::unique_ptr<asio::ssl::stream<asio::ip::tcp::socket>> tlsStream;
        bool                                                  isTls            = false;
        bool                                                  isServerSide     = false;
        bool                                                  connectedEmitted = false;
        std::atomic<bool>                                     disconnected{false};
        std::atomic<bool>                                     closed{false};
        std::atomic<uint32_t>                                 nextSendSeq{1};
        uint8_t                                               readHeader[FRAME_HEADER_SIZE] = {};
        std::vector<uint8_t>                                  readBody;
        std::deque<std::vector<uint8_t>>                      writeQueue;

        ConnectionId GetId() const override { return id; }
        uint32_t     GetRttMs() const override { return 0; }

        asio::ip::tcp::socket &LowestSocket()
        {
            return isTls ? tlsStream->next_layer() : *plainSocket;
        }

        NetResult Send(ChannelId /*channel*/, std::span<const uint8_t> payload, DeliveryMode mode) override
        {
            if (closed.load() || disconnected.load() || owner == nullptr) {
                return NetResult::NotConnected;
            }
            if (static_cast<uint8_t>(mode) >= static_cast<uint8_t>(DeliveryMode::Count) || !owner->caps.Supports(mode)) {
                return NetResult::UnsupportedDeliveryMode;
            }
            if (payload.size() > owner->caps.maxPayload) {
                return NetResult::PayloadTooLarge;
            }

            std::vector<uint8_t> framed;
            framed.reserve(FRAME_HEADER_SIZE + payload.size());
            ByteWriter writer(framed);
            writer.U32(static_cast<uint32_t>(payload.size()));
            writer.U32(nextSendSeq.fetch_add(1));
            writer.Bytes(payload);

            if (owner->laneWorkers.size() == 1u) {
                const bool idle = writeQueue.empty();
                writeQueue.push_back(std::move(framed));
                if (idle && connectedEmitted) {
                    StartWrite();
                }
            } else {
                auto self = shared_from_this();
                asio::post(owner->laneWorkers[laneIndex]->io,
                           [self, buf = std::move(framed)]() mutable {
                               if (self->closed.load() || self->disconnected.load()) {
                                   return;
                               }
                               const bool idle = self->writeQueue.empty();
                               self->writeQueue.push_back(std::move(buf));
                               if (idle && self->connectedEmitted) {
                                   self->StartWrite();
                               }
                           });
                owner->laneWorkers[laneIndex]->wakeupPending.store(true);
            }
            return NetResult::Ok;
        }

        void Close(DisconnectReason /*reason*/) override
        {
            if (closed.exchange(true)) {
                return;
            }
            if (owner != nullptr) {
                std::lock_guard<std::mutex> lock(owner->connectionsMutex);
                owner->connections.erase(id.index);
            }
            if (owner != nullptr && owner->laneWorkers.size() > 1u && !owner->shuttingDown.load()) {
                auto self = shared_from_this();
                asio::post(owner->laneWorkers[laneIndex]->io, [self]() {
                    asio_detail::CloseSocketNoThrow(self->LowestSocket());
                });
                owner->laneWorkers[laneIndex]->wakeupPending.store(true);
            } else {
                asio_detail::CloseSocketNoThrow(LowestSocket());
            }
        }

        void StartHandshakeOrRead()
        {
            if (closed.load() || owner == nullptr) {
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
            if (closed.load() || disconnected.load() || owner == nullptr) {
                return;
            }
            if (!connectedEmitted) {
                connectedEmitted = true;
                PendingEvent ev;
                ev.kind = PendingEvent::Kind::Connected;
                ev.id   = id;
                owner->PushLaneEvent(laneIndex, std::move(ev));
            }
            if (!writeQueue.empty()) {
                StartWrite();
            }
            StartReadHeader();
        }

        void StartWrite()
        {
            if (closed.load() || writeQueue.empty()) {
                return;
            }
            auto self = shared_from_this();
            auto buf  = asio::buffer(writeQueue.front().data(), writeQueue.front().size());
            auto done = [self](const asio::error_code &ec, size_t) {
                if (ec) {
                    self->HandleIoFailure(DisconnectReason::RemoteClose);
                    return;
                }
                if (!self->writeQueue.empty()) {
                    self->writeQueue.pop_front();
                }
                if (!self->writeQueue.empty() && !self->closed.load()) {
                    self->StartWrite();
                }
            };
            if (isTls) {
                asio::async_write(*tlsStream, buf, done);
            } else {
                asio::async_write(*plainSocket, buf, done);
            }
        }

        void StartReadHeader()
        {
            if (closed.load()) {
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
                uint32_t length = 0;
                uint32_t seq    = 0;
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
            if (closed.load()) {
                return;
            }
            auto self = shared_from_this();
            auto buf  = asio::buffer(readBody.data(), readBody.size());
            auto done = [self, seq](const asio::error_code &ec, size_t) {
                if (ec) {
                    self->HandleIoFailure(DisconnectReason::RemoteClose);
                    return;
                }
                if (self->owner != nullptr && !self->closed.load()) {
                    PendingEvent ev;
                    ev.kind     = PendingEvent::Kind::Message;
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

        void HandleIoFailure(DisconnectReason reason)
        {
            if (owner == nullptr || owner->shuttingDown.load() || closed.load() || disconnected.load()) {
                return;
            }
            owner->EmitDisconnect(shared_from_this(), reason);
        }
    };

    void AsioTcpTlsBackend::Impl::StartAccept()
    {
        if (!acceptor || !acceptor->is_open() || shuttingDown.load()) {
            return;
        }
        const ConnectionId candidateId{nextIndex.fetch_add(1), 1};
        const uint32_t     targetLane = LaneForId(candidateId);
        auto socket = std::make_shared<asio::ip::tcp::socket>(laneWorkers[targetLane]->io);

        acceptor->async_accept(*socket, [this, socket, candidateId, targetLane](const asio::error_code &ec) {
            if (shuttingDown.load()) {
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
                        rec->id           = candidateId;
                        rec->laneIndex    = targetLane;
                        rec->isServerSide = true;
                        rec->isTls        = tlsConfig.enabled;
                        asio::error_code nodelayEc;
                        socket->set_option(asio::ip::tcp::no_delay(true), nodelayEc);
                        if (tlsConfig.enabled) {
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
                } else if (targetLane == 0u || laneWorkers.size() == 1u) {
                    rec->StartHandshakeOrRead();
                } else {
                    asio::post(laneWorkers[targetLane]->io, [rec]() { rec->StartHandshakeOrRead(); });
                    laneWorkers[targetLane]->wakeupPending.store(true);
                }
            }
            if (acceptor && acceptor->is_open() && !shuttingDown.load()) {
                StartAccept();
            }
        });
    }

    void AsioTcpTlsBackend::Impl::EmitDisconnect(const std::shared_ptr<ConnRecord> &rec, DisconnectReason reason)
    {
        if (!rec || rec->disconnected.exchange(true)) {
            return;
        }
        rec->closed.store(true);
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
            PushLaneEvent(rec->laneIndex, std::move(ev));
        }
    }

    AsioTcpTlsBackend::AsioTcpTlsBackend(const AsioTlsConfig &tlsConfig) : impl(std::make_unique<Impl>(tlsConfig)) {}

    AsioTcpTlsBackend::~AsioTcpTlsBackend()
    {
        Shutdown();
    }

    const NetworkBackendCaps &AsioTcpTlsBackend::GetCaps() const
    {
        return impl->caps;
    }

    bool AsioTcpTlsBackend::Init()
    {
        impl->shuttingDown.store(false);
        return asio_detail::InitSslContexts(impl->tlsConfig, impl->serverSsl, impl->clientSsl);
    }

    void AsioTcpTlsBackend::Shutdown()
    {
        if (!impl) {
            return;
        }
        impl->shuttingDown.store(true);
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
        for (auto &worker : impl->laneWorkers) {
            worker->io.stop();
            std::lock_guard<std::mutex> lock(worker->eventMutex);
            worker->events.clear();
        }
        impl->listener.reset();
    }

    INetListener *AsioTcpTlsBackend::Listen(const ListenDesc &desc)
    {
        impl->maxConnections = desc.maxConnections > 0 ? desc.maxConnections : DEFAULT_MAX_CONNECTIONS;
        NetworkAddress reported;
        if (!asio_detail::BindTcpAcceptor(impl->laneWorkers[0]->io, desc.address, impl->acceptor, reported)) {
            return nullptr;
        }
        impl->listener          = std::make_unique<Impl::ListenerImpl>();
        impl->listener->owner   = impl.get();
        impl->listener->address = reported;
        impl->StartAccept();
        return impl->listener.get();
    }

    ConnectionId AsioTcpTlsBackend::Connect(const ConnectDesc &desc)
    {
        asio::ip::address ip;
        if (!asio_detail::ParseIpAddress(desc.address, ip)) {
            return INVALID_CONNECTION_ID;
        }
        const asio::ip::tcp::endpoint ep(ip, desc.address.port);

        auto rec          = std::make_shared<Impl::ConnRecord>();
        rec->owner        = impl.get();
        rec->id           = ConnectionId{impl->nextIndex.fetch_add(1), 1};
        rec->laneIndex    = impl->LaneForId(rec->id);
        rec->isServerSide = false;
        rec->isTls        = impl->tlsConfig.enabled;
        auto &laneIo      = impl->laneWorkers[rec->laneIndex]->io;
        if (impl->tlsConfig.enabled) {
            rec->tlsStream = std::make_unique<asio::ssl::stream<asio::ip::tcp::socket>>(laneIo, *impl->clientSsl);
        } else {
            rec->plainSocket = std::make_unique<asio::ip::tcp::socket>(laneIo);
        }
        {
            std::lock_guard<std::mutex> lock(impl->connectionsMutex);
            impl->connections[rec->id.index] = rec;
        }

        auto startConnect = [rec, ep]() {
            rec->LowestSocket().async_connect(ep, [rec](const asio::error_code &ec) {
                if (ec) {
                    rec->HandleIoFailure(DisconnectReason::RemoteClose);
                    return;
                }
                asio::error_code nodelayEc;
                rec->LowestSocket().set_option(asio::ip::tcp::no_delay(true), nodelayEc);
                rec->StartHandshakeOrRead();
            });
        };
        if (impl->laneWorkers.size() == 1u) {
            startConnect();
        } else {
            asio::post(laneIo, std::move(startConnect));
            impl->laneWorkers[rec->laneIndex]->wakeupPending.store(true);
        }
        return rec->id;
    }

    uint32_t AsioTcpTlsBackend::PumpLane(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        if (laneIndex >= impl->laneWorkers.size() || maxEvents == 0u) {
            return 0;
        }
        Impl::LaneWorker &worker = *impl->laneWorkers[laneIndex];
        worker.io.restart();

        bool hasQueued = false;
        {
            std::lock_guard<std::mutex> lock(worker.eventMutex);
            hasQueued = !worker.events.empty();
        }
        const bool woke = worker.wakeupPending.exchange(false);
        asio_detail::RunIoWithTimeoutNoThrow(worker.io, worker.pollTimer, (waitMs == 0 || woke || hasQueued) ? 0u : waitMs);

        std::deque<Impl::PendingEvent> local;
        {
            std::lock_guard<std::mutex> lock(worker.eventMutex);
            while (local.size() < maxEvents && !worker.events.empty()) {
                local.push_back(std::move(worker.events.front()));
                worker.events.pop_front();
            }
        }

        uint32_t delivered = 0;
        for (const auto &ev : local) {
            asio_detail::DispatchNetEvent(sink, ev);
            ++delivered;
        }
        return delivered;
    }

    uint32_t AsioTcpTlsBackend::Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        uint32_t delivered = 0;
        for (uint32_t i = 0; i < static_cast<uint32_t>(impl->laneWorkers.size()) && delivered < maxEvents; ++i) {
            delivered += PumpLane(i, sink, maxEvents - delivered, i == 0u ? waitMs : 0u);
        }
        return delivered;
    }

    void AsioTcpTlsBackend::Wakeup()
    {
        for (uint32_t i = 0; i < static_cast<uint32_t>(impl->laneWorkers.size()); ++i) {
            impl->WakeupLaneInternal(i);
        }
    }

    void AsioTcpTlsBackend::WakeupLane(uint32_t laneIndex)
    {
        impl->WakeupLaneInternal(laneIndex);
    }

    INetConnection *AsioTcpTlsBackend::GetConnection(ConnectionId id)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec.get();
    }

    NetResult AsioTcpTlsBackend::SendById(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                          DeliveryMode mode)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec ? rec->Send(channel, payload, mode) : NetResult::NotConnected;
    }

    void AsioTcpTlsBackend::CloseById(ConnectionId id, DisconnectReason reason)
    {
        if (auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id)) {
            rec->Close(reason);
        }
    }

    uint32_t AsioTcpTlsBackend::GetConnectionRttMs(ConnectionId id)
    {
        auto rec = asio_detail::FindConnById(impl->connectionsMutex, impl->connections, id);
        return rec ? rec->GetRttMs() : 0u;
    }

} // namespace sky::net
