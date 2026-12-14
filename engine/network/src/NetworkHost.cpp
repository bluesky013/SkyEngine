//
// Created on 2026/09/25.
//

#include <network/NetworkHost.h>

#include <network/detail/ByteCodec.h>

#include <algorithm>
#include <chrono>

namespace sky::net {

    namespace {

        uint64_t DefaultNowMs()
        {
            using namespace std::chrono;
            return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        }

        uint32_t MaxUserPayloadFor(const INetBackend *backend)
        {
            if (backend == nullptr) {
                return 0;
            }
            const uint32_t maxPayload = backend->GetCaps().maxPayload;
            return maxPayload > HOST_FRAME_HEADER_SIZE ? maxPayload - HOST_FRAME_HEADER_SIZE : 0;
        }

        void AppendResumeToken(ByteWriter &writer, const ResumeToken &token)
        {
            uint8_t tokenBytes[ResumeToken::SERIALIZED_SIZE] = {};
            token.Serialize(tokenBytes, sizeof(tokenBytes));
            writer.Bytes(std::span<const uint8_t>(tokenBytes, sizeof(tokenBytes)));
        }

        template <typename MapT>
        void PruneExpiredMap(MapT &entries, uint64_t nowMs, bool zeroMeansNever)
        {
            for (auto it = entries.begin(); it != entries.end();) {
                if ((!zeroMeansNever || it->second != 0u) && nowMs > it->second) {
                    it = entries.erase(it);
                } else {
                    ++it;
                }
            }
        }

    } // namespace

    NetworkHost::NetworkHost(const NetworkHostConfig &cfg) : config(cfg), clock(&DefaultNowMs)
    {
        queueCapacity = config.eventQueueCapacity == 0 ? 1 : config.eventQueueCapacity;
        reconnectBackoffMs = config.reconnectInitialBackoffMs;
        server = (config.role == NetworkRole::Server);

        const uint32_t laneCount = config.laneCount == 0 ? 1 : config.laneCount;
        lanes.resize(laneCount);
        laneInbounds.reserve(laneCount);
        laneOutbounds.reserve(laneCount);
        for (uint32_t i = 0; i < laneCount; ++i) {
            lanes[i].id = i;
            laneInbounds.push_back(std::make_unique<LaneInboundQueue>());
            laneOutbounds.push_back(std::make_unique<LaneOutboundQueue>());
        }
    }

    NetworkHost::~NetworkHost()
    {
        Stop();
    }

    bool NetworkHost::AttachBackend(NetworkRole role, INetBackend *backend)
    {
        if (role >= NetworkRole::Count || backend == nullptr) {
            return false;
        }
        backends[static_cast<size_t>(role)] = backend;
        return true;
    }

    void NetworkHost::DetachBackend(NetworkRole role)
    {
        if (role < NetworkRole::Count) {
            backends[static_cast<size_t>(role)] = nullptr;
        }
    }

    INetBackend *NetworkHost::GetBackend(NetworkRole role) const
    {
        if (role >= NetworkRole::Count) {
            return nullptr;
        }
        return backends[static_cast<size_t>(role)];
    }

    void NetworkHost::SetThreadingModel(NetworkThreading model) { threading = model; }

    void NetworkHost::SetClock(std::function<uint64_t()> fn)
    {
        if (fn) {
            clock = std::move(fn);
        }
    }

    uint64_t NetworkHost::Now() const { return clock ? clock() : DefaultNowMs(); }

    void NetworkHost::SetTokenCodec(const ResumeTokenCodec &codec) { tokenCodec = codec; }
    void NetworkHost::SetKeyRing(const ResumeKeyRing &ring) { tokenCodec = ResumeTokenCodec(ring); }
    void NetworkHost::SetServer(bool isServer) { server = isServer; }

    void NetworkHost::RevokeSession(SessionId session, uint64_t expiresAtMs)
    {
        if (!IsValid(session)) {
            return;
        }
        revokedSessions[session.value] = expiresAtMs;
        const auto it = sessionConnections.find(session.value);
        if (it != sessionConnections.end()) {
            const std::vector<ConnectionId> conns = it->second;
            for (const ConnectionId id : conns) {
                Disconnect(id, DisconnectReason::ProtocolError);
            }
        }
    }

    bool NetworkHost::IsSessionRevoked(SessionId session, uint64_t nowMs) const
    {
        if (!IsValid(session)) {
            return false;
        }
        const auto it = revokedSessions.find(session.value);
        if (it == revokedSessions.end()) {
            return false;
        }
        return it->second == 0 || nowMs <= it->second;
    }

    std::vector<ConnectionId> NetworkHost::GetActiveConnections() const
    {
        std::vector<ConnectionId> result;
        result.reserve(connections.size());
        for (const auto &entry : connections) {
            result.push_back(entry.first);
        }
        return result;
    }

    void NetworkHost::SetConnectHandler(ConnectHandler handler) { connectHandler = std::move(handler); }
    void NetworkHost::SetDisconnectHandler(DisconnectHandler handler) { disconnectHandler = std::move(handler); }
    void NetworkHost::SetMessageHandler(MessageHandler handler) { messageHandler = std::move(handler); }
    void NetworkHost::SetErrorHandler(ErrorHandler handler) { errorHandler = std::move(handler); }
    void NetworkHost::SetRedirectHandler(RedirectHandler handler) { redirectHandler = std::move(handler); }
    void NetworkHost::SetSessionHandler(SessionHandler handler) { sessionHandler = std::move(handler); }

    NetResult NetworkHost::RegisterChannelHandler(ChannelId channel, MessageHandler handler)
    {
        if (channel == CONTROL_CHANNEL || !handler) {
            return NetResult::InvalidArgument;
        }
        if (channelHandlers.find(channel) != channelHandlers.end()) {
            return NetResult::AlreadyExists;
        }
        channelHandlers.emplace(channel, std::move(handler));
        return NetResult::Ok;
    }

    void NetworkHost::UnregisterChannelHandler(ChannelId channel)
    {
        channelHandlers.erase(channel);
    }

    NetworkHost::ObserverToken NetworkHost::AddConnectObserver(ConnectHandler handler)
    {
        return connectObservers.Add(nextObserverToken, std::move(handler));
    }

    void NetworkHost::RemoveConnectObserver(ObserverToken token) { connectObservers.Remove(token); }

    NetworkHost::ObserverToken NetworkHost::AddDisconnectObserver(DisconnectHandler handler)
    {
        return disconnectObservers.Add(nextObserverToken, std::move(handler));
    }

    void NetworkHost::RemoveDisconnectObserver(ObserverToken token) { disconnectObservers.Remove(token); }

    NetworkHost::ObserverToken NetworkHost::AddSessionObserver(SessionHandler handler)
    {
        return sessionObservers.Add(nextObserverToken, std::move(handler));
    }

    void NetworkHost::RemoveSessionObserver(ObserverToken token) { sessionObservers.Remove(token); }

    NetworkHost::ObserverToken NetworkHost::AddRedirectObserver(RedirectHandler handler)
    {
        return redirectObservers.Add(nextObserverToken, std::move(handler));
    }

    void NetworkHost::RemoveRedirectObserver(ObserverToken token) { redirectObservers.Remove(token); }

    NetworkHost::ObserverToken NetworkHost::AddLifecycleObserver(LifecycleHandler handler)
    {
        return lifecycleObservers.Add(nextObserverToken, std::move(handler));
    }

    void NetworkHost::RemoveLifecycleObserver(ObserverToken token) { lifecycleObservers.Remove(token); }

    struct NetworkHost::BackendEventSink final : public INetEventSink {
        NetworkHost *host      = nullptr;
        INetBackend *backend   = nullptr;
        uint32_t     laneIndex = 0;

        BackendEventSink(NetworkHost *h, INetBackend *b, uint32_t lane = 0) : host(h), backend(b), laneIndex(lane) {}

        void OnConnected(ConnectionId id) override { host->EnqueueConnected(laneIndex, backend, id); }
        void OnDisconnected(ConnectionId id, DisconnectReason reason) override
        {
            host->EnqueueDisconnected(laneIndex, id, reason);
        }
        void OnMessage(ConnectionId id, ChannelId channel, MessageSequence sequence,
                       std::span<const uint8_t> payload) override
        {
            host->EnqueueMessage(laneIndex, id, channel, sequence, payload);
        }
        void OnError(ConnectionId id, NetResult error) override { host->EnqueueError(laneIndex, id, error); }
    };

    bool NetworkHost::Start()
    {
        if (config.requireEncryption) {
            for (const NetworkRole role : {NetworkRole::Client, NetworkRole::Server}) {
                const auto *backend = backends[static_cast<size_t>(role)];
                if (backend != nullptr && !backend->GetCaps().encryption) {
                    return false;
                }
            }
        }
        if (threading == NetworkThreading::OwnedThread && !running.exchange(true)) {
            uint32_t maxBackendLanes = 1u;
            bool     anyPerLane      = false;
            for (auto *backend : backends) {
                if (backend != nullptr && backend->GetCaps().threading.supportsPerLanePump) {
                    anyPerLane      = true;
                    maxBackendLanes = std::max<uint32_t>(
                        maxBackendLanes, std::max<uint32_t>(1u, backend->GetCaps().threading.ioThreadCount));
                }
            }
            activeIoWorkers = (anyPerLane && lanes.size() > 1u)
                                  ? std::min<uint32_t>(static_cast<uint32_t>(lanes.size()), maxBackendLanes)
                                  : 1u;
            ioThreads.reserve(activeIoWorkers);
            for (uint32_t laneIdx = 0; laneIdx < activeIoWorkers; ++laneIdx) {
                ioThreads.emplace_back([this, laneIdx]() {
                    while (running.load()) {
                        FlushOutbound(laneIdx);
                        uint32_t pumped            = 0;
                        bool     waitedOnWakeup    = false;
                        for (auto *backend : backends) {
                            if (backend == nullptr) {
                                continue;
                            }
                            const auto &tc = backend->GetCaps().threading;
                            BackendEventSink sink{this, backend, laneIdx};
                            if (tc.supportsPerLanePump) {
                                const uint32_t backendLanes = std::max<uint32_t>(1u, tc.ioThreadCount);
                                const bool     singleOwnedLane =
                                    laneIdx < backendLanes && (laneIdx + activeIoWorkers >= backendLanes);
                                for (uint32_t l = laneIdx; l < backendLanes; l += activeIoWorkers) {
                                    const uint32_t wait = singleOwnedLane ? config.ioWaitMs : 0u;
                                    pumped += backend->PumpLane(l, sink, config.pumpEventBudget, wait);
                                }
                                if (singleOwnedLane && tc.wakeupSupport) {
                                    waitedOnWakeup = true;
                                }
                            } else if (laneIdx == 0u) {
                                if (tc.wakeupSupport) {
                                    waitedOnWakeup = true;
                                }
                                pumped += backend->Pump(sink, config.pumpEventBudget, config.ioWaitMs);
                            }
                        }
                        if (pumped == 0u && !HasPendingOutbound(laneIdx) && !waitedOnWakeup) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }
                    }
                });
            }
        }
        return true;
    }

    void NetworkHost::Stop()
    {
        running = false;
        for (auto *backend : backends) {
            if (backend == nullptr || !backend->GetCaps().threading.wakeupSupport) {
                continue;
            }
            if (backend->GetCaps().threading.supportsPerLanePump) {
                const uint32_t count = std::max<uint32_t>(1u, backend->GetCaps().threading.ioThreadCount);
                for (uint32_t l = 0; l < count; ++l) {
                    backend->WakeupLane(l);
                }
            } else {
                backend->Wakeup();
            }
        }
        for (auto &worker : ioThreads) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        ioThreads.clear();
        activeIoWorkers = 0;
        for (auto &q : laneInbounds) {
            if (q) {
                std::lock_guard<std::mutex> lock(q->mutex);
                q->events.clear();
                q->queuedPerConnection.clear();
                q->overflowConnections.clear();
            }
        }
        for (auto &q : laneOutbounds) {
            if (q) {
                std::lock_guard<std::mutex> lock(q->mutex);
                for (auto &command : q->commands) {
                    if (command.sync) {
                        std::lock_guard<std::mutex> syncLock(command.sync->mutex);
                        command.sync->done = true;
                        command.sync->cv.notify_all();
                    }
                }
                q->commands.clear();
            }
        }
        TransitionLifecycle(NetworkLifecycle::Closed);
    }

    void NetworkHost::DrainToClosed(uint32_t timeoutMs)
    {
        if (lifecycle != NetworkLifecycle::Accepting) {
            return;
        }
        drainDeadlineMs = timeoutMs > 0 ? Now() + timeoutMs : 0;
        TransitionLifecycle(NetworkLifecycle::Draining);
        if (connections.empty()) {
            TransitionLifecycle(NetworkLifecycle::Closed);
        }
    }

    void NetworkHost::Update()
    {
        if (threading == NetworkThreading::CallerPump) {
            PumpAll(0);
        }
        DrainEvents();
        HandleOverflow();
        RunTimers();
        ProcessReconnect();
    }

    void NetworkHost::PumpAll(uint32_t waitMs)
    {
        for (auto *backend : backends) {
            if (backend == nullptr) {
                continue;
            }
            const auto &tc = backend->GetCaps().threading;
            if (tc.supportsPerLanePump && tc.ioThreadCount > 1u) {
                for (uint32_t l = 0; l < tc.ioThreadCount; ++l) {
                    BackendEventSink sink{this, backend, l};
                    backend->PumpLane(l, sink, config.pumpEventBudget, l == 0u ? waitMs : 0u);
                }
            } else {
                BackendEventSink sink{this, backend, 0u};
                backend->Pump(sink, config.pumpEventBudget, waitMs);
            }
        }
    }

    INetListener *NetworkHost::Listen(const NetworkAddress &address, uint32_t maxConnections)
    {
        auto *backend = backends[static_cast<size_t>(NetworkRole::Server)];
        if (backend == nullptr) {
            return nullptr;
        }
        return DeliverListen(backend, ListenDesc{address, maxConnections});
    }

    ConnectionId NetworkHost::Connect(const NetworkAddress &address, const ResumeToken *resume)
    {
        auto *backend = backends[static_cast<size_t>(NetworkRole::Client)];
        if (backend == nullptr) {
            return INVALID_CONNECTION_ID;
        }
        lastConnectAddress = address;
        hasConnectTarget    = true;
        lastResumeToken     = resume != nullptr ? *resume : ResumeToken{};

        const ConnectionId id = DeliverConnect(backend, ConnectDesc{address, 0});
        if (IsValid(id) && resume != nullptr) {
            pendingTokens[id] = *resume;
        }
        return id;
    }

    NetResult NetworkHost::Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload, DeliveryMode mode)
    {
        if (channel == CONTROL_CHANNEL) {
            return NetResult::InvalidArgument;
        }
        return DeliverSend(id, channel, payload, mode);
    }

    uint32_t NetworkHost::GetMaxUserPayload(NetworkRole role) const
    {
        return MaxUserPayloadFor(GetBackend(role));
    }

    uint32_t NetworkHost::GetMaxUserPayload(ConnectionId id) const
    {
        return MaxUserPayloadFor(BackendFor(id));
    }

    void NetworkHost::Disconnect(ConnectionId id, DisconnectReason reason)
    {
        DeliverClose(id, reason);
    }

    NetResult NetworkHost::RedirectTo(ConnectionId id, const NetworkAddress &target)
    {
        SessionId session = GetSession(id);
        if (!IsValid(session)) {
            return NetResult::NotFound;
        }
        ResumeToken token = tokenCodec.Issue(session, Now(), config.resumeTokenTtlMs, ++nonceCounter);

        const std::string addressText = target.ToString();
        if (addressText.size() > 0xFFFFu) {
            return NetResult::InvalidArgument;
        }

        std::vector<uint8_t> body;
        ByteWriter writer(body);
        writer.U16(static_cast<uint16_t>(addressText.size()));
        writer.Bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(addressText.data()), addressText.size()));
        AppendResumeToken(writer, token);

        SendControl(id, NetControlType::Redirect, body);
        return NetResult::Ok;
    }

    SessionId NetworkHost::GetSession(ConnectionId id) const
    {
        auto it = connectionSessions.find(id);
        return it == connectionSessions.end() ? INVALID_SESSION_ID : it->second;
    }

    ConnectionId NetworkHost::GetConnection(SessionId session) const
    {
        auto it = sessionConnections.find(session.value);
        if (it == sessionConnections.end() || it->second.empty()) {
            return INVALID_CONNECTION_ID;
        }
        return it->second.front();
    }

    bool NetworkHost::BindSession(ConnectionId id, SessionId session)
    {
        if (!IsValid(id)) {
            return false;
        }
        if (!IsValid(session)) {
            session.value = ++sessionCounter;
        }
        const auto existingIt = connectionSessions.find(id);
        if (existingIt != connectionSessions.end() && existingIt->second != session) {
            const auto oldConnsIt = sessionConnections.find(existingIt->second.value);
            if (oldConnsIt != sessionConnections.end()) {
                auto &oldConns = oldConnsIt->second;
                oldConns.erase(std::remove(oldConns.begin(), oldConns.end(), id), oldConns.end());
                if (oldConns.empty()) {
                    sessionConnections.erase(oldConnsIt);
                }
            }
        }
        connectionSessions[id] = session;
        auto &conns = sessionConnections[session.value];
        if (std::find(conns.begin(), conns.end(), id) == conns.end()) {
            conns.push_back(id);
        }
        return true;
    }

    NetworkHostStats NetworkHost::GetStats() const
    {
        NetworkHostStats stats;
        stats.activeConnections = static_cast<uint32_t>(connections.size());
        stats.laneCount         = static_cast<uint32_t>(lanes.size());
        stats.bytesIn           = bytesIn;
        stats.bytesOut          = bytesOut;
        stats.messagesDropped   = messagesDropped.load();
        stats.reconnectAttempts = reconnectAttempts;
        stats.protocolErrors    = protocolErrors;
        const NetBufferPoolStats poolStats = bufferPool.GetStats();
        stats.poolHits          = poolStats.hits;
        stats.poolMisses        = poolStats.misses;
        for (const auto &[id, entry] : connections) {
            if (entry.backend != nullptr) {
                stats.rttMs = std::max(stats.rttMs, entry.backend->GetConnectionRttMs(id));
            }
        }
        for (size_t i = 0; i < lanes.size() && i < NETWORK_MAX_LANES; ++i) {
            stats.lanes[i].connections = static_cast<uint32_t>(lanes[i].connections.size());
            stats.lanes[i].bytesIn     = lanes[i].bytesIn;
            stats.lanes[i].bytesOut    = lanes[i].bytesOut;
            if (i < laneInbounds.size() && laneInbounds[i]) {
                std::lock_guard<std::mutex> lock(laneInbounds[i]->mutex);
                stats.lanes[i].queuedInbound = static_cast<uint32_t>(laneInbounds[i]->events.size());
            }
        }
        return stats;
    }

    INetBackend *NetworkHost::BackendFor(ConnectionId id) const
    {
        const auto it = connections.find(id);
        return it == connections.end() ? nullptr : it->second.backend;
    }

    uint32_t NetworkHost::LaneIndexFor(ConnectionId id) const
    {
        if (lanes.empty()) {
            return 0;
        }
        return static_cast<uint32_t>(ConnectionIdHash{}(id) % lanes.size());
    }

    NetworkLane *NetworkHost::LaneFor(ConnectionId id)
    {
        if (lanes.empty()) {
            return nullptr;
        }
        return &lanes[LaneIndexFor(id)];
    }

    uint32_t NetworkHost::GetLaneIndex(ConnectionId id) const
    {
        return LaneIndexFor(id);
    }

    bool NetworkHost::NeedsDefer(INetBackend *backend) const
    {
        return threading == NetworkThreading::OwnedThread && backend != nullptr &&
               !backend->GetCaps().threading.threadSafeSend;
    }

    void NetworkHost::EnqueueDeferredOutbound(INetBackend *backend, ConnectionId id, Outbound &&command)
    {
        const auto    &caps         = backend->GetCaps();
        const uint32_t backendLanes =
            caps.threading.supportsPerLanePump ? std::max<uint32_t>(1u, caps.threading.ioThreadCount) : 1u;
        const bool     routeByConn  = IsValid(id) && caps.threading.supportsPerLanePump;
        const uint32_t backendLane  = routeByConn ? static_cast<uint32_t>(ConnectionIdHash{}(id) % backendLanes) : 0u;
        const uint32_t targetLane   = activeIoWorkers > 1u ? (backendLane % activeIoWorkers) : 0u;
        {
            std::lock_guard<std::mutex> lock(laneOutbounds[targetLane]->mutex);
            laneOutbounds[targetLane]->commands.push_back(std::move(command));
        }
        if (caps.threading.wakeupSupport) {
            if (caps.threading.supportsPerLanePump) {
                backend->WakeupLane(backendLane);
            } else {
                backend->Wakeup();
            }
        }
    }

    INetListener *NetworkHost::DeliverListen(INetBackend *backend, const ListenDesc &desc)
    {
        if (backend == nullptr) {
            return nullptr;
        }
        if (!NeedsDefer(backend) || !running.load()) {
            return backend->Listen(desc);
        }
        auto     sync = std::make_shared<SyncOp>();
        Outbound command;
        command.kind           = Outbound::Kind::Listen;
        command.backend        = backend;
        command.address        = desc.address;
        command.maxConnections = desc.maxConnections;
        command.sync           = sync;
        EnqueueDeferredOutbound(backend, INVALID_CONNECTION_ID, std::move(command));

        std::unique_lock<std::mutex> lock(sync->mutex);
        sync->cv.wait(lock, [&sync]() { return sync->done; });
        return sync->listenerResult;
    }

    ConnectionId NetworkHost::DeliverConnect(INetBackend *backend, const ConnectDesc &desc)
    {
        if (backend == nullptr) {
            return INVALID_CONNECTION_ID;
        }
        if (!NeedsDefer(backend) || !running.load()) {
            return backend->Connect(desc);
        }
        auto     sync = std::make_shared<SyncOp>();
        Outbound command;
        command.kind    = Outbound::Kind::Connect;
        command.backend = backend;
        command.address = desc.address;
        command.sync    = sync;
        EnqueueDeferredOutbound(backend, INVALID_CONNECTION_ID, std::move(command));

        std::unique_lock<std::mutex> lock(sync->mutex);
        sync->cv.wait(lock, [&sync]() { return sync->done; });
        return sync->connectionResult;
    }

    NetResult NetworkHost::DeliverSend(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                       DeliveryMode mode)
    {
        auto *backend = BackendFor(id);
        if (backend == nullptr) {
            return NetResult::NotConnected;
        }
        const auto &caps = backend->GetCaps();
        if (static_cast<uint8_t>(mode) >= static_cast<uint8_t>(DeliveryMode::Count) || !caps.Supports(mode)) {
            return NetResult::UnsupportedDeliveryMode;
        }
        if (caps.maxPayload <= HOST_FRAME_HEADER_SIZE || payload.size() > caps.maxPayload - HOST_FRAME_HEADER_SIZE) {
            return NetResult::PayloadTooLarge;
        }

        // Prepend the 2-byte host frame header using the connection's buffer pool shard.
        PooledNetBuffer framed = bufferPool.FrameWithHeader(channel, 0, payload, LaneIndexFor(id));

        if (NeedsDefer(backend)) {
            Outbound command;
            command.kind       = Outbound::Kind::Send;
            command.backend    = backend;
            command.connection = id;
            command.channel    = 0;
            command.mode       = mode;
            command.payload    = std::move(framed);
            EnqueueDeferredOutbound(backend, id, std::move(command));
        } else {
            const NetResult sendRes = backend->SendById(id, 0, framed.Span(), mode);
            if (sendRes != NetResult::Ok) {
                return sendRes;
            }
        }

        bytesOut += payload.size();
        if (auto *lane = LaneFor(id)) {
            lane->bytesOut += payload.size();
        }
        return NetResult::Ok;
    }

    void NetworkHost::DeliverCloseOn(INetBackend *backend, ConnectionId id, DisconnectReason reason)
    {
        if (backend == nullptr) {
            return;
        }
        if (NeedsDefer(backend)) {
            Outbound command;
            command.kind       = Outbound::Kind::Close;
            command.backend    = backend;
            command.connection = id;
            command.reason     = reason;
            EnqueueDeferredOutbound(backend, id, std::move(command));
        } else {
            backend->CloseById(id, reason);
        }
    }

    void NetworkHost::DeliverClose(ConnectionId id, DisconnectReason reason)
    {
        DeliverCloseOn(BackendFor(id), id, reason);
    }

    void NetworkHost::FlushOutbound(uint32_t laneIndex)
    {
        if (laneIndex >= laneOutbounds.size()) {
            return;
        }
        std::deque<Outbound> local;
        {
            std::lock_guard<std::mutex> lock(laneOutbounds[laneIndex]->mutex);
            local.swap(laneOutbounds[laneIndex]->commands);
        }
        auto completeSync = [](const std::shared_ptr<SyncOp> &sync, ConnectionId connRes, INetListener *listenRes) {
            if (!sync) {
                return;
            }
            std::lock_guard<std::mutex> syncLock(sync->mutex);
            sync->connectionResult = connRes;
            sync->listenerResult   = listenRes;
            sync->done             = true;
            sync->cv.notify_all();
        };
        for (auto &command : local) {
            if (command.backend == nullptr) {
                completeSync(command.sync, INVALID_CONNECTION_ID, nullptr);
                continue;
            }
            switch (command.kind) {
            case Outbound::Kind::Send:
                command.backend->SendById(command.connection, command.channel, command.payload.Span(), command.mode);
                break;
            case Outbound::Kind::Close:
                command.backend->CloseById(command.connection, command.reason);
                break;
            case Outbound::Kind::Connect:
                completeSync(command.sync, command.backend->Connect(ConnectDesc{command.address, 0}), nullptr);
                break;
            case Outbound::Kind::Listen:
                completeSync(command.sync, INVALID_CONNECTION_ID,
                             command.backend->Listen(ListenDesc{command.address, command.maxConnections}));
                break;
            }
        }
    }

    bool NetworkHost::HasPendingOutbound(uint32_t laneIndex) const
    {
        if (laneIndex >= laneOutbounds.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(laneOutbounds[laneIndex]->mutex);
        return !laneOutbounds[laneIndex]->commands.empty();
    }

    void NetworkHost::PushEvent(uint32_t laneIndex, QueuedEvent &&event)
    {
        const uint32_t slot = laneInbounds.empty() ? 0u : (laneIndex % static_cast<uint32_t>(laneInbounds.size()));
        LaneInboundQueue &lane = *laneInbounds[slot];
        std::lock_guard<std::mutex> lock(lane.mutex);
        const uint32_t perConnCap =
            config.perConnectionQueueCapacity == 0 ? queueCapacity : std::min(queueCapacity, config.perConnectionQueueCapacity);
        const uint32_t connQueued = lane.queuedPerConnection[event.connection];
        if (lane.events.size() >= queueCapacity || connQueued >= perConnCap) {
            messagesDropped++;
            if (IsValid(event.connection) &&
                std::find(lane.overflowConnections.begin(), lane.overflowConnections.end(), event.connection) ==
                    lane.overflowConnections.end()) {
                lane.overflowConnections.push_back(event.connection);
            }
            return;
        }
        lane.queuedPerConnection[event.connection] = connQueued + 1;
        lane.events.emplace_back(std::move(event));
    }

    void NetworkHost::DrainEvents()
    {
        std::deque<QueuedEvent> local;
        for (auto &q : laneInbounds) {
            std::deque<QueuedEvent> laneLocal;
            {
                std::lock_guard<std::mutex> lock(q->mutex);
                laneLocal.swap(q->events);
                q->queuedPerConnection.clear();
            }
            if (local.empty()) {
                local.swap(laneLocal);
            } else {
                for (auto &ev : laneLocal) {
                    local.push_back(std::move(ev));
                }
            }
        }

        for (auto &event : local) {
            switch (event.type) {
            case NetEventType::Connected: {
                if (server && lifecycle != NetworkLifecycle::Accepting) {
                    // Close directly on the backend so the peer observes the rejection without tracking state.
                    DeliverCloseOn(event.backend, event.connection, DisconnectReason::ServerShutdown);
                    NotifyDisconnected(event.connection, DisconnectReason::ServerShutdown);
                    break;
                }
                const uint64_t now = Now();
                ConnectionEntry entry;
                entry.backend         = event.backend;
                entry.connectTimeMs   = now;
                entry.lastActivityMs  = now;
                entry.lastHeartbeatMs = now;
                connections[event.connection] = entry;
                if (auto *lane = LaneFor(event.connection)) {
                    lane->Add(event.connection);
                }
                if (!server) {
                    // Client announces itself (with a resume token when reconnecting).
                    const auto it = pendingTokens.find(event.connection);
                    const ResumeToken token = it != pendingTokens.end() ? it->second : lastResumeToken;
                    std::vector<uint8_t> body;
                    if (!token.IsZero()) {
                        ByteWriter writer(body);
                        AppendResumeToken(writer, token);
                    }
                    SendControl(event.connection, NetControlType::Hello, body);
                }
                NotifyConnected(event.connection);
                break;
            }
            case NetEventType::Disconnected: {
                if (connections.find(event.connection) == connections.end()) {
                    break;
                }
                CleanupConnection(event.connection);

                if (!server && config.autoReconnect && hasConnectTarget &&
                    event.reason != DisconnectReason::LocalClose && event.reason != DisconnectReason::Redirect) {
                    nextReconnectAtMs = Now();
                }
                NotifyDisconnected(event.connection, event.reason);
                if (lifecycle == NetworkLifecycle::Draining && connections.empty()) {
                    TransitionLifecycle(NetworkLifecycle::Closed);
                }
                break;
            }
            case NetEventType::Message: {
                const auto connIt = connections.find(event.connection);
                if (connIt == connections.end()) {
                    break;
                }
                if (event.payload.Size() < HOST_FRAME_HEADER_SIZE || event.payload[1] != 0) {
                    ++protocolErrors;
                    break;
                }
                const ChannelId logicalChannel = event.payload[0];
                const std::span<const uint8_t> body(event.payload.Data() + HOST_FRAME_HEADER_SIZE,
                                                    event.payload.Size() - HOST_FRAME_HEADER_SIZE);

                const uint64_t now = Now();
                if (config.maxPacketsPerSec > 0 || config.maxBytesPerSec > 0) {
                    auto &bucket = connIt->second.rate;
                    if (bucket.windowStartMs == 0 || now < bucket.windowStartMs || now - bucket.windowStartMs >= 1000u) {
                        bucket.windowStartMs = now;
                        bucket.packets       = 0;
                        bucket.bytes         = 0;
                    }
                    ++bucket.packets;
                    bucket.bytes += event.payload.Size();
                    const bool overPps = config.maxPacketsPerSec > 0 && bucket.packets > config.maxPacketsPerSec;
                    const bool overBps = config.maxBytesPerSec > 0 && bucket.bytes > config.maxBytesPerSec;
                    if (overPps || overBps) {
                        ++messagesDropped;
                        DeliverClose(event.connection, DisconnectReason::Backpressure);
                        CleanupConnection(event.connection);
                        NotifyDisconnected(event.connection, DisconnectReason::Backpressure);
                        break;
                    }
                }

                connIt->second.lastActivityMs = now;
                bytesIn += body.size();
                if (auto *lane = LaneFor(event.connection)) {
                    lane->bytesIn += body.size();
                }
                if (logicalChannel == CONTROL_CHANNEL) {
                    HandleControl(event.connection, body);
                } else {
                    const auto handlerIt = channelHandlers.find(logicalChannel);
                    if (handlerIt != channelHandlers.end()) {
                        const MessageHandler handler = handlerIt->second;
                        handler(event.connection, logicalChannel, event.sequence, body);
                    } else if (messageHandler) {
                        messageHandler(event.connection, logicalChannel, event.sequence, body);
                    }
                }
                break;
            }
            case NetEventType::Error:
                if (errorHandler) {
                    errorHandler(event.connection, event.error);
                }
                break;
            }
        }
    }

    void NetworkHost::CleanupConnection(ConnectionId id)
    {
        connections.erase(id);
        if (auto *lane = LaneFor(id)) {
            lane->Remove(id);
        }
        pendingTokens.erase(id);

        const auto sessionIt = connectionSessions.find(id);
        if (sessionIt != connectionSessions.end()) {
            const auto connectionsIt = sessionConnections.find(sessionIt->second.value);
            if (connectionsIt != sessionConnections.end()) {
                auto &conns = connectionsIt->second;
                conns.erase(std::remove(conns.begin(), conns.end(), id), conns.end());
                if (conns.empty()) {
                    sessionConnections.erase(connectionsIt);
                }
            }
            connectionSessions.erase(sessionIt);
        }
    }

    void NetworkHost::HandleOverflow()
    {
        std::vector<ConnectionId> overflowed;
        for (auto &q : laneInbounds) {
            std::vector<ConnectionId> laneOverflow;
            {
                std::lock_guard<std::mutex> lock(q->mutex);
                laneOverflow.swap(q->overflowConnections);
            }
            overflowed.insert(overflowed.end(), laneOverflow.begin(), laneOverflow.end());
        }
        for (const ConnectionId id : overflowed) {
            if (!IsValid(id)) {
                continue;
            }
            DeliverClose(id, DisconnectReason::Backpressure);
            CleanupConnection(id);
            NotifyDisconnected(id, DisconnectReason::Backpressure);
        }
    }

    void NetworkHost::RunTimers()
    {
        const uint64_t now = Now();
        PruneExpiredMap(usedNonces, now, false);
        PruneExpiredMap(revokedSessions, now, true);
        tokenCodec.MutableKeyRing().PruneExpired(now);

        std::vector<ConnectionId> timedOut;
        for (auto &[id, entry] : connections) {
            if (config.heartbeatIntervalMs > 0 && now >= entry.lastHeartbeatMs &&
                now - entry.lastHeartbeatMs >= config.heartbeatIntervalMs) {
                entry.lastHeartbeatMs = now;
                SendControl(id, NetControlType::Heartbeat, {});
            }
            if (config.timeoutMs > 0 && now >= entry.lastActivityMs && now - entry.lastActivityMs > config.timeoutMs) {
                timedOut.push_back(id);
                continue;
            }
            if (server && config.handshakeTimeoutMs > 0 && connectionSessions.find(id) == connectionSessions.end() &&
                now >= entry.connectTimeMs && now - entry.connectTimeMs > config.handshakeTimeoutMs) {
                timedOut.push_back(id);
            }
        }
        for (const ConnectionId id : timedOut) {
            Disconnect(id, DisconnectReason::Timeout);
        }

        if (lifecycle == NetworkLifecycle::Draining) {
            if (connections.empty()) {
                TransitionLifecycle(NetworkLifecycle::Closed);
            } else if (drainDeadlineMs != 0 && now >= drainDeadlineMs) {
                const std::vector<ConnectionId> remaining = GetActiveConnections();
                for (const ConnectionId id : remaining) {
                    Disconnect(id, DisconnectReason::ServerShutdown);
                }
                TransitionLifecycle(NetworkLifecycle::Closed);
            }
        }
    }

    void NetworkHost::ProcessReconnect()
    {
        if (server || !config.autoReconnect || !hasConnectTarget) {
            return;
        }
        if (!pendingTokens.empty() || !connections.empty()) {
            return;
        }
        const uint64_t now = Now();
        if (now < nextReconnectAtMs) {
            return;
        }
        auto *backend = backends[static_cast<size_t>(NetworkRole::Client)];
        if (backend == nullptr) {
            return;
        }
        reconnectAttempts++;
        const ConnectionId id = DeliverConnect(backend, ConnectDesc{lastConnectAddress, 0});
        if (IsValid(id)) {
            pendingTokens[id] = lastResumeToken;
        }
        nextReconnectAtMs  = now + reconnectBackoffMs;
        reconnectBackoffMs = std::min(reconnectBackoffMs * 2, config.reconnectMaxBackoffMs);
    }

    void NetworkHost::SendControl(ConnectionId id, NetControlType type, std::span<const uint8_t> body)
    {
        std::vector<uint8_t> frame;
        frame.reserve(1 + body.size());
        frame.push_back(static_cast<uint8_t>(type));
        frame.insert(frame.end(), body.begin(), body.end());
        DeliverSend(id, CONTROL_CHANNEL, frame, DeliveryMode::ReliableOrdered);
    }

    void NetworkHost::HandleControl(ConnectionId id, std::span<const uint8_t> payload)
    {
        ByteReader headerReader(payload);
        NetControlType type = NetControlType::Hello;
        if (!ReadEnumChecked(headerReader, type, NetControlType::Hello)) {
            ++protocolErrors;
            return;
        }
        const std::span<const uint8_t> restBody = headerReader.Rest();
        const uint8_t *data = restBody.data();
        const uint32_t size = static_cast<uint32_t>(restBody.size());

        switch (type) {
        case NetControlType::Heartbeat:
            break;
        case NetControlType::Hello: {
            if (!server) {
                break;
            }
            ResumeToken token;
            bool valid = false;
            const uint64_t now = Now();
            if (size > 0) {
                if (!ResumeToken::Deserialize(data, size, token)) {
                    ++protocolErrors;
                } else if (!token.IsZero() && tokenCodec.Verify(token, now)) {
                    if (IsSessionRevoked(SessionId{token.session}, now)) {
                        ++protocolErrors;
                        Disconnect(id, DisconnectReason::ProtocolError);
                        break;
                    }
                    if (usedNonces.find(token.nonce) != usedNonces.end()) {
                        // Replay detected: reject resumption and issue a fresh session.
                        ++protocolErrors;
                    } else {
                        usedNonces[token.nonce] = token.expiresAtMs;
                        valid = true;
                    }
                }
            }
            const SessionId session = valid ? SessionId{token.session} : INVALID_SESSION_ID;
            BindSession(id, session);
            const SessionId bound = GetSession(id);
            NotifySession(id, bound);

            const ResumeToken assigned = tokenCodec.Issue(bound, now, config.resumeTokenTtlMs, ++nonceCounter);
            std::vector<uint8_t> body;
            ByteWriter writer(body);
            writer.U64(bound.value);
            AppendResumeToken(writer, assigned);
            SendControl(id, NetControlType::HelloAck, body);
            break;
        }
        case NetControlType::HelloAck: {
            if (server) {
                ++protocolErrors;
                break;
            }
            ByteReader reader(restBody);
            uint64_t sessionValue = 0;
            if (!reader.U64(sessionValue)) {
                ++protocolErrors;
                break;
            }
            ResumeToken token;
            const std::span<const uint8_t> rest = reader.Rest();
            if (!ResumeToken::Deserialize(rest.data(), static_cast<uint32_t>(rest.size()), token)) {
                ++protocolErrors;
                break;
            }
            const SessionId session{sessionValue};
            BindSession(id, session);
            lastResumeToken    = token;
            reconnectBackoffMs = config.reconnectInitialBackoffMs;
            NotifySession(id, session);
            break;
        }
        case NetControlType::Redirect: {
            if (server) {
                ++protocolErrors;
                break;
            }
            ByteReader reader(restBody);
            uint16_t length = 0;
            if (!reader.U16(length)) {
                ++protocolErrors;
                break;
            }
            std::span<const uint8_t> addressBytes;
            if (!reader.Bytes(length, addressBytes)) {
                ++protocolErrors;
                break;
            }
            const std::string addressText(reinterpret_cast<const char *>(addressBytes.data()), addressBytes.size());
            ResumeToken token;
            const std::span<const uint8_t> rest = reader.Rest();
            if (!ResumeToken::Deserialize(rest.data(), static_cast<uint32_t>(rest.size()), token)) {
                ++protocolErrors;
                break;
            }
            const NetworkAddress address = NetworkAddress::Parse(addressText);
            NotifyRedirect(address, SessionId{token.session}, token);
            Disconnect(id, DisconnectReason::Redirect);
            break;
        }
        case NetControlType::Count:
            ++protocolErrors;
            break;
        }
    }

    void NetworkHost::NotifyConnected(ConnectionId id)
    {
        if (connectHandler) {
            connectHandler(id);
        }
        connectObservers.Notify(id);
    }

    void NetworkHost::NotifyDisconnected(ConnectionId id, DisconnectReason reason)
    {
        if (disconnectHandler) {
            disconnectHandler(id, reason);
        }
        disconnectObservers.Notify(id, reason);
    }

    void NetworkHost::NotifySession(ConnectionId id, SessionId session)
    {
        if (sessionHandler) {
            sessionHandler(id, session);
        }
        sessionObservers.Notify(id, session);
    }

    void NetworkHost::NotifyRedirect(const NetworkAddress &address, SessionId session, const ResumeToken &token)
    {
        if (redirectHandler) {
            redirectHandler(address, session, token);
        }
        redirectObservers.Notify(address, session, token);
    }

    void NetworkHost::TransitionLifecycle(NetworkLifecycle next)
    {
        if (lifecycle == next) {
            return;
        }
        lifecycle = next;
        lifecycleObservers.Notify(lifecycle);
    }

    void NetworkHost::EnqueueConnected(uint32_t laneIndex, INetBackend *backend, ConnectionId id)
    {
        QueuedEvent event;
        event.type       = NetEventType::Connected;
        event.connection = id;
        event.backend    = backend;
        PushEvent(laneIndex, std::move(event));
    }

    void NetworkHost::EnqueueDisconnected(uint32_t laneIndex, ConnectionId id, DisconnectReason reason)
    {
        QueuedEvent event;
        event.type       = NetEventType::Disconnected;
        event.connection = id;
        event.reason     = reason;
        PushEvent(laneIndex, std::move(event));
    }

    void NetworkHost::EnqueueMessage(uint32_t laneIndex, ConnectionId id, ChannelId channel, MessageSequence sequence,
                                     std::span<const uint8_t> payload)
    {
        QueuedEvent event;
        event.type       = NetEventType::Message;
        event.connection = id;
        event.channel    = channel;
        event.sequence   = sequence;
        event.payload    = bufferPool.CopyFrom(payload, laneIndex);
        PushEvent(laneIndex, std::move(event));
    }

    void NetworkHost::EnqueueError(uint32_t laneIndex, ConnectionId id, NetResult error)
    {
        QueuedEvent event;
        event.type       = NetEventType::Error;
        event.connection = id;
        event.error      = error;
        PushEvent(laneIndex, std::move(event));
    }

} // namespace sky::net
