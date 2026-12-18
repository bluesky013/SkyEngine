//
// Created on 2026/12/18.
//

#pragma once

#include "AsioCommon.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace sky::net::asio_detail {

    inline constexpr uint32_t DEFAULT_STREAM_MAX_PAYLOAD     = 16384u;
    inline constexpr uint32_t DEFAULT_STREAM_MAX_CONNECTIONS = 128u;
    inline constexpr uint32_t ACCEPT_ERROR_BACKOFF_MS        = 25u;

    inline NetworkBackendCaps BuildStreamTransportCaps(const TransportConfig &config)
    {
        const uint32_t     laneCount = std::clamp<uint32_t>(config.ioLaneCount, 1u, 16u);
        NetworkBackendCaps caps;
        caps.reliable                      = true;
        caps.unreliable                    = false;
        caps.ordered                       = true;
        caps.encryption                    = config.tls.enabled;
        caps.client                        = true;
        caps.server                        = true;
        caps.threading.supportsHostThread  = true;
        caps.threading.threadSafeSend      = false;
        caps.threading.wakeupSupport       = true;
        caps.threading.supportsPerLanePump = laneCount > 1u;
        caps.threading.ioThreadCount       = laneCount;
        caps.maxPayload                    = config.maxPayload > 0u ? config.maxPayload : DEFAULT_STREAM_MAX_PAYLOAD;
        return caps;
    }

    struct StreamLaneWorker {
        asio::io_context            io;
        asio::steady_timer          pollTimer{io};
        std::mutex                  eventMutex;
        std::deque<PendingNetEvent> events;
        std::atomic<bool>           wakeupPending{false};
    };

    template <typename DerivedConn, typename OwnerImpl>
    struct StreamConnBase : public std::enable_shared_from_this<DerivedConn> {
        OwnerImpl                                                 *owner = nullptr;
        ConnectionId                                               id;
        uint32_t                                                   laneIndex = 0;
        std::unique_ptr<asio::ip::tcp::socket>                     plainSocket;
        std::unique_ptr<asio::ssl::stream<asio::ip::tcp::socket>>  tlsStream;
        std::unique_ptr<asio::steady_timer>                        connectTimer;
        bool                                                       isTls                     = false;
        bool                                                       isServerSide              = false;
        bool                                                       connectedEmitted          = false;
        bool                                                       writeInFlight             = false;
        bool                                                       closingAfterWrite         = false;
        bool                                                       emitRemoteCloseAfterWrite = false;
        std::atomic<bool>                                          disconnected{false};
        std::atomic<bool>                                          acceptingWrites{true};
        std::atomic<bool>                                          socketClosed{false};
        std::atomic<size_t>                                        queuedWriteBytes{0};
        std::deque<std::vector<uint8_t>>                           writeQueue;

        DerivedConn &Self() { return static_cast<DerivedConn &>(*this); }

        asio::ip::tcp::socket &LowestSocket()
        {
            return isTls ? tlsStream->next_layer() : *plainSocket;
        }

        void ReleaseWriteBytes(size_t bytes)
        {
            size_t cur = queuedWriteBytes.load();
            while (cur > 0u) {
                const size_t next = (cur > bytes) ? (cur - bytes) : 0u;
                if (queuedWriteBytes.compare_exchange_weak(cur, next)) {
                    break;
                }
            }
        }

        void CancelConnectTimer()
        {
            if (connectTimer) {
                asio::error_code ec;
                connectTimer->cancel(ec);
            }
        }

        void CloseSocketNow()
        {
            if (socketClosed.exchange(true)) {
                return;
            }
            CancelConnectTimer();
            CloseSocketNoThrow(LowestSocket());
            Self().ClearPendingBuffers();
            writeQueue.clear();
            queuedWriteBytes.store(0);
            if (owner != nullptr) {
                owner->EraseDraining(id.index);
            }
        }

        void StartWrite()
        {
            if (socketClosed.load() || writeInFlight || writeQueue.empty()) {
                return;
            }
            writeInFlight = true;
            // Pin active buffer in shared_ptr so CloseSocketNow()/writeQueue.clear() cannot invalidate async_write.
            auto         activeBuf = std::make_shared<std::vector<uint8_t>>(std::move(writeQueue.front()));
            const size_t len       = activeBuf->size();
            writeQueue.pop_front();

            auto self = this->shared_from_this();
            auto buf  = asio::buffer(activeBuf->data(), activeBuf->size());
            auto done = [self, activeBuf, len](const asio::error_code &ec, size_t) {
                self->writeInFlight = false;
                self->ReleaseWriteBytes(len);
                if (ec) {
                    if (self->emitRemoteCloseAfterWrite && self->owner != nullptr && !self->owner->shuttingDown.load()) {
                        self->owner->EmitDisconnect(self, DisconnectReason::RemoteClose);
                    } else if (self->closingAfterWrite) {
                        self->CloseSocketNow();
                    } else {
                        self->HandleIoFailure(DisconnectReason::RemoteClose);
                    }
                    return;
                }
                if (!self->writeQueue.empty() && !self->socketClosed.load()) {
                    self->StartWrite();
                } else if (self->closingAfterWrite && !self->socketClosed.load()) {
                    if (self->emitRemoteCloseAfterWrite && self->owner != nullptr) {
                        self->owner->EmitDisconnect(self, DisconnectReason::RemoteClose);
                    } else {
                        self->CloseSocketNow();
                    }
                }
            };
            if (isTls) {
                asio::async_write(*tlsStream, buf, done);
            } else {
                asio::async_write(*plainSocket, buf, done);
            }
        }

        void Close(DisconnectReason reason)
        {
            if (!acceptingWrites.exchange(false)) {
                return;
            }
            const bool gracefulDrain = reason == DisconnectReason::Redirect;
            if (owner != nullptr) {
                std::lock_guard<std::mutex> lock(owner->connectionsMutex);
                owner->connections.erase(id.index);
                if (gracefulDrain && !owner->shuttingDown.load()) {
                    owner->drainingConnections[id.index] = this->shared_from_this();
                }
            }

            auto beginClose = [self = this->shared_from_this(), gracefulDrain]() {
                if (gracefulDrain && self->owner != nullptr && !self->owner->shuttingDown.load() &&
                    self->CanGracefullyDrain()) {
                    self->closingAfterWrite = true;
                    self->FlushForGracefulDrain();
                    return;
                }
                self->CloseSocketNow();
            };

            if (owner != nullptr && owner->laneWorkers.size() > 1u && !owner->shuttingDown.load()) {
                asio::post(owner->laneWorkers[laneIndex]->io, std::move(beginClose));
                owner->laneWorkers[laneIndex]->wakeupPending.store(true);
            } else {
                beginClose();
            }
        }

        void ArmConnectTimer(uint32_t timeoutMs)
        {
            if (timeoutMs == 0u || !connectTimer) {
                return;
            }
            asio::error_code ec;
            connectTimer->expires_at(asio::steady_timer::clock_type::now() + std::chrono::milliseconds(timeoutMs), ec);
            if (ec) {
                return;
            }
            auto self = this->shared_from_this();
            connectTimer->async_wait([self](const asio::error_code &waitEc) {
                if (waitEc || self->connectedEmitted || self->socketClosed.load() || self->disconnected.load()) {
                    return;
                }
                self->HandleIoFailure(DisconnectReason::Timeout);
            });
        }

        void HandleIoFailure(DisconnectReason reason)
        {
            if (owner == nullptr || owner->shuttingDown.load() || !acceptingWrites.load() || socketClosed.load() ||
                disconnected.load()) {
                return;
            }
            owner->EmitDisconnect(this->shared_from_this(), reason);
        }
    };

    template <typename ConnT>
    struct AsioStreamTransportImpl {
        TransportConfig                                      config;
        NetworkBackendCaps                                   caps;
        std::vector<std::unique_ptr<StreamLaneWorker>>       laneWorkers;
        std::unique_ptr<asio::ssl::context>                  serverSsl;
        std::unique_ptr<asio::ssl::context>                  clientSsl;
        mutable std::mutex                                   listenMutex;
        std::shared_ptr<asio::ip::tcp::acceptor>             acceptor;
        std::unique_ptr<asio::steady_timer>                  acceptBackoffTimer;
        bool                                                 listening = false;
        NetworkAddress                                       listenAddress;
        uint32_t                                             maxConnections = DEFAULT_STREAM_MAX_CONNECTIONS;
        std::atomic<uint64_t>                                nextIndex{1};
        std::atomic<bool>                                    initialized{false};
        std::atomic<bool>                                    shuttingDown{false};
        mutable std::mutex                                   connectionsMutex;
        std::unordered_map<uint64_t, std::shared_ptr<ConnT>> connections;
        std::unordered_map<uint64_t, std::shared_ptr<ConnT>> drainingConnections;

        explicit AsioStreamTransportImpl(const TransportConfig &cfg) : config(cfg), caps(BuildStreamTransportCaps(cfg))
        {
            RecreateLaneWorkers();
        }

        void RecreateLaneWorkers()
        {
            acceptBackoffTimer.reset();
            laneWorkers.clear();
            const uint32_t laneCount = caps.threading.ioThreadCount;
            laneWorkers.reserve(laneCount);
            for (uint32_t i = 0; i < laneCount; ++i) {
                laneWorkers.push_back(std::make_unique<StreamLaneWorker>());
            }
            acceptBackoffTimer = std::make_unique<asio::steady_timer>(laneWorkers[0]->io);
        }

        uint32_t LaneForId(ConnectionId id) const
        {
            return laneWorkers.size() > 1u ? static_cast<uint32_t>(ConnectionIdHash{}(id) % laneWorkers.size()) : 0u;
        }

        void PushLaneEvent(uint32_t laneIndex, PendingNetEvent &&ev)
        {
            StreamLaneWorker           &worker = *laneWorkers[laneIndex];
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

        void EraseDraining(uint64_t connIndex)
        {
            std::lock_guard<std::mutex> lock(connectionsMutex);
            drainingConnections.erase(connIndex);
        }

        bool InitBase()
        {
            if (initialized.load() && !shuttingDown.load()) {
                return true;
            }
            shuttingDown.store(false);
            if (!InitSslContexts(config.tls, serverSsl, clientSsl)) {
                initialized.store(false);
                return false;
            }
            initialized.store(true);
            return true;
        }

        void ShutdownBase()
        {
            shuttingDown.store(true);
            initialized.store(false);
            StopListenBase();

            std::unordered_map<uint64_t, std::shared_ptr<ConnT>> active;
            std::unordered_map<uint64_t, std::shared_ptr<ConnT>> draining;
            {
                std::lock_guard<std::mutex> lock(connectionsMutex);
                active.swap(connections);
                draining.swap(drainingConnections);
            }
            for (auto &entry : active) {
                entry.second->acceptingWrites.store(false);
                entry.second->disconnected.store(true);
                entry.second->CloseSocketNow();
            }
            for (auto &entry : draining) {
                entry.second->acceptingWrites.store(false);
                entry.second->disconnected.store(true);
                entry.second->CloseSocketNow();
            }
            for (auto &worker : laneWorkers) {
                worker->io.stop();
                std::lock_guard<std::mutex> lock(worker->eventMutex);
                worker->events.clear();
            }
            // Destroy io_contexts before SSL_CTX so all pending completion handlers release SSL* first.
            RecreateLaneWorkers();
            serverSsl.reset();
            clientSsl.reset();
        }

        bool ListenBase(const ListenDesc &desc, NetworkAddress *boundAddressOut)
        {
            if (!initialized.load() || shuttingDown.load() || !desc.address.IsValidBind()) {
                return false;
            }
            if (config.tls.enabled && serverSsl == nullptr) {
                return false;
            }
            StopListenBase();

            maxConnections = desc.maxConnections > 0u ? desc.maxConnections : DEFAULT_STREAM_MAX_CONNECTIONS;
            std::shared_ptr<asio::ip::tcp::acceptor> boundAcceptor;
            NetworkAddress                           reported;
            if (!BindTcpAcceptor(laneWorkers[0]->io, desc.address, boundAcceptor, reported)) {
                return false;
            }
            {
                std::lock_guard<std::mutex> lock(listenMutex);
                acceptor      = boundAcceptor;
                listening     = true;
                listenAddress = reported;
            }
            if (boundAddressOut != nullptr) {
                *boundAddressOut = reported;
            }
            StartAccept(boundAcceptor);
            return true;
        }

        void StopListenBase()
        {
            std::shared_ptr<asio::ip::tcp::acceptor> oldAcceptor;
            {
                std::lock_guard<std::mutex> lock(listenMutex);
                oldAcceptor   = std::move(acceptor);
                listening     = false;
                listenAddress = {};
            }
            if (acceptBackoffTimer) {
                asio::error_code ec;
                acceptBackoffTimer->cancel(ec);
            }
            if (oldAcceptor) {
                asio::error_code ec;
                oldAcceptor->close(ec);
            }
        }

        bool IsListeningBase() const
        {
            std::lock_guard<std::mutex> lock(listenMutex);
            return listening && acceptor && acceptor->is_open();
        }

        NetworkAddress GetListenAddressBase() const
        {
            std::lock_guard<std::mutex> lock(listenMutex);
            return (listening && acceptor && acceptor->is_open()) ? listenAddress : NetworkAddress{};
        }

        void StartAccept(const std::shared_ptr<asio::ip::tcp::acceptor> &activeAcceptor)
        {
            if (!activeAcceptor || !activeAcceptor->is_open() || shuttingDown.load()) {
                return;
            }
            const ConnectionId candidateId{nextIndex.fetch_add(1), 1};
            const uint32_t     targetLane = LaneForId(candidateId);
            auto               socket     = std::make_shared<asio::ip::tcp::socket>(laneWorkers[targetLane]->io);
            std::weak_ptr<asio::ip::tcp::acceptor> weakAcc = activeAcceptor;

            activeAcceptor->async_accept(
                *socket, [this, weakAcc, socket, candidateId, targetLane](const asio::error_code &ec) {
                    if (shuttingDown.load() || ec == asio::error::operation_aborted) {
                        return;
                    }
                    auto currentAcc = weakAcc.lock();
                    if (!currentAcc || !currentAcc->is_open()) {
                        return;
                    }
                    {
                        std::lock_guard<std::mutex> lock(listenMutex);
                        if (acceptor != currentAcc || !listening) {
                            return;
                        }
                    }

                    if (ec) {
                        if (acceptBackoffTimer) {
                            asio::error_code timerEc;
                            acceptBackoffTimer->expires_at(
                                asio::steady_timer::clock_type::now() +
                                    std::chrono::milliseconds(ACCEPT_ERROR_BACKOFF_MS),
                                timerEc);
                            if (!timerEc) {
                                acceptBackoffTimer->async_wait([this, weakAcc](const asio::error_code &waitEc) {
                                    if (waitEc || shuttingDown.load()) {
                                        return;
                                    }
                                    if (auto acc = weakAcc.lock()) {
                                        StartAccept(acc);
                                    }
                                });
                            }
                        }
                        return;
                    }

                    bool                   accepted = false;
                    std::shared_ptr<ConnT> rec;
                    if (!config.tls.enabled || serverSsl != nullptr) {
                        std::lock_guard<std::mutex> lock(connectionsMutex);
                        if (connections.size() < maxConnections) {
                            asio::error_code nodelayEc;
                            socket->set_option(asio::ip::tcp::no_delay(true), nodelayEc);

                            rec               = std::make_shared<ConnT>();
                            rec->owner        = this;
                            rec->id           = candidateId;
                            rec->laneIndex    = targetLane;
                            rec->isServerSide = true;
                            rec->isTls        = config.tls.enabled;
                            rec->connectTimer = std::make_unique<asio::steady_timer>(laneWorkers[targetLane]->io);
                            if (config.tls.enabled) {
                                rec->tlsStream = CreateSslStreamNoThrow(std::move(*socket), *serverSsl);
                                if (rec->tlsStream) {
                                    connections[rec->id.index] = rec;
                                    accepted                   = true;
                                }
                            } else {
                                rec->plainSocket           = std::make_unique<asio::ip::tcp::socket>(std::move(*socket));
                                connections[rec->id.index] = rec;
                                accepted                   = true;
                            }
                        }
                    }

                    if (!accepted) {
                        CloseSocketNoThrow(*socket);
                    } else if (targetLane == 0u || laneWorkers.size() == 1u) {
                        rec->StartServerHandshake();
                    } else {
                        asio::post(laneWorkers[targetLane]->io, [rec]() { rec->StartServerHandshake(); });
                        laneWorkers[targetLane]->wakeupPending.store(true);
                    }

                    if (!shuttingDown.load() && currentAcc->is_open()) {
                        StartAccept(currentAcc);
                    }
                });
        }

        ConnectionId ConnectBase(const ConnectDesc &desc)
        {
            if (!initialized.load() || shuttingDown.load() || !desc.address.IsValid()) {
                return INVALID_CONNECTION_ID;
            }
            if (config.tls.enabled && clientSsl == nullptr) {
                return INVALID_CONNECTION_ID;
            }

            asio::ip::tcp::endpoint ep;
            if (!ResolveEndpointNoThrow(laneWorkers[0]->io, desc.address, ep)) {
                return INVALID_CONNECTION_ID;
            }

            auto rec          = std::make_shared<ConnT>();
            rec->owner        = this;
            rec->id           = ConnectionId{nextIndex.fetch_add(1), 1};
            rec->laneIndex    = LaneForId(rec->id);
            rec->isServerSide = false;
            rec->isTls        = config.tls.enabled;
            rec->InitClientMeta(desc.address);

            auto &laneIo      = laneWorkers[rec->laneIndex]->io;
            rec->connectTimer = std::make_unique<asio::steady_timer>(laneIo);
            if (config.tls.enabled) {
                rec->tlsStream = CreateSslStreamNoThrow(laneIo, *clientSsl);
                if (!rec->tlsStream ||
                    !ConfigureClientSslPeer(rec->tlsStream->native_handle(), config.tls, desc.address)) {
                    return INVALID_CONNECTION_ID;
                }
            } else {
                rec->plainSocket = std::make_unique<asio::ip::tcp::socket>(laneIo);
            }
            {
                std::lock_guard<std::mutex> lock(connectionsMutex);
                connections[rec->id.index] = rec;
            }

            const uint32_t timeoutMs    = desc.timeoutMs;
            auto           startConnect = [rec, ep, timeoutMs]() {
                if (rec->socketClosed.load() || !rec->acceptingWrites.load() || rec->owner == nullptr ||
                    rec->owner->shuttingDown.load()) {
                    return;
                }
                rec->ArmConnectTimer(timeoutMs);
                rec->LowestSocket().async_connect(ep, [rec](const asio::error_code &ec) {
                    if (ec) {
                        rec->HandleIoFailure(DisconnectReason::RemoteClose);
                        return;
                    }
                    if (rec->socketClosed.load() || !rec->acceptingWrites.load()) {
                        return;
                    }
                    asio::error_code nodelayEc;
                    rec->LowestSocket().set_option(asio::ip::tcp::no_delay(true), nodelayEc);
                    rec->StartClientHandshake();
                });
            };
            if (laneWorkers.size() == 1u) {
                startConnect();
            } else {
                asio::post(laneIo, std::move(startConnect));
                laneWorkers[rec->laneIndex]->wakeupPending.store(true);
            }
            return rec->id;
        }

        void EmitDisconnect(const std::shared_ptr<ConnT> &rec, DisconnectReason reason)
        {
            if (!rec || rec->disconnected.exchange(true)) {
                return;
            }
            rec->acceptingWrites.store(false);
            rec->CloseSocketNow();
            {
                std::lock_guard<std::mutex> lock(connectionsMutex);
                connections.erase(rec->id.index);
                drainingConnections.erase(rec->id.index);
            }
            if (rec->connectedEmitted) {
                PendingNetEvent ev;
                ev.kind   = PendingNetEvent::Kind::Disconnected;
                ev.id     = rec->id;
                ev.reason = reason;
                PushLaneEvent(rec->laneIndex, std::move(ev));
            } else {
                PendingNetEvent ev;
                ev.kind  = PendingNetEvent::Kind::Error;
                ev.id    = rec->id;
                ev.error = NetResult::NotConnected;
                PushLaneEvent(rec->laneIndex, std::move(ev));
            }
        }

        uint32_t PumpLaneBase(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
        {
            if (shuttingDown.load() || laneIndex >= laneWorkers.size() || maxEvents == 0u) {
                return 0u;
            }
            StreamLaneWorker &worker = *laneWorkers[laneIndex];
            worker.io.restart();

            bool hasQueued = false;
            {
                std::lock_guard<std::mutex> lock(worker.eventMutex);
                hasQueued = !worker.events.empty();
            }
            const bool   woke        = worker.wakeupPending.exchange(false);
            const size_t maxHandlers = std::max<size_t>(static_cast<size_t>(maxEvents) * 4u, 256u);
            RunIoWithTimeoutNoThrow(worker.io, worker.pollTimer, (waitMs == 0u || woke || hasQueued) ? 0u : waitMs,
                                    maxHandlers);

            std::deque<PendingNetEvent> local;
            {
                std::lock_guard<std::mutex> lock(worker.eventMutex);
                while (local.size() < maxEvents && !worker.events.empty()) {
                    local.push_back(std::move(worker.events.front()));
                    worker.events.pop_front();
                }
            }

            uint32_t delivered = 0u;
            for (const auto &ev : local) {
                DispatchNetEvent(sink, ev);
                ++delivered;
            }
            return delivered;
        }

        uint32_t PumpBase(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
        {
            uint32_t delivered = 0u;
            for (uint32_t i = 0; i < static_cast<uint32_t>(laneWorkers.size()) && delivered < maxEvents; ++i) {
                delivered += PumpLaneBase(i, sink, maxEvents - delivered, i == 0u ? waitMs : 0u);
            }
            return delivered;
        }
    };

} // namespace sky::net::asio_detail
