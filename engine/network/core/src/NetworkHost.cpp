//
// Created on 2026/09/25.
//

#include <network/NetworkHost.h>

#include <network/detail/ByteCodec.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <string>

namespace sky::net {

    namespace {

        constexpr size_t MAX_OUTBOUND_QUEUE_PER_LANE = 16384u;

        uint64_t DefaultClockMs()
        {
            const auto now = std::chrono::steady_clock::now().time_since_epoch();
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
        }

        uint32_t GenerateInstanceId()
        {
            const ResumeSecretKey entropy = ResumeKeyRing::GenerateRandomKey();
            uint32_t              id      = 0;
            std::memcpy(&id, entropy.data(), sizeof(id));
            return id == 0 ? 1u : id;
        }

    } // namespace

    struct NetworkHost::TransportEventSink : INetEventSink {
        NetworkHost *host      = nullptr;
        ITransport  *transport = nullptr;
        uint32_t     laneIndex = 0;

        void OnConnected(ConnectionId id) override { host->EnqueueConnected(laneIndex, transport, id); }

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

    NetworkHost::NetworkHost(const NetworkHostConfig &inConfig)
        : config(inConfig), server(inConfig.role == NetworkRole::Server), clock(DefaultClockMs),
          hostInstanceId(GenerateInstanceId()),
          ownedTransports{TransportPtr(nullptr, nullptr), TransportPtr(nullptr, nullptr),
                          TransportPtr(nullptr, nullptr), TransportPtr(nullptr, nullptr)}
    {
        const uint32_t count = std::clamp(config.laneCount, 1u, NETWORK_MAX_LANES);
        config.laneCount     = count;
        lanes.resize(count);
        laneInbounds.reserve(count);
        laneOutbounds.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            lanes[i].id = i;
            laneInbounds.push_back(std::make_unique<LaneInboundQueue>());
            laneOutbounds.push_back(std::make_unique<LaneOutboundQueue>());
        }
        const uint32_t globalCap = config.eventQueueCapacity > 0 ? config.eventQueueCapacity : 1u;
        perLaneQueueCapacity     = std::max<uint32_t>(1u, (globalCap + count - 1u) / count);
        RefreshStatsSnapshot();
    }

    NetworkHost::~NetworkHost()
    {
        Stop();
        for (auto &owned : ownedTransports) {
            if (owned) {
                owned->Shutdown();
                owned.reset();
            }
        }
    }

    bool NetworkHost::AttachTransport(NetworkRole role, ITransport *transport)
    {
        if (role >= NetworkRole::Count) {
            return false;
        }
        if (transport != nullptr && config.requireEncryption && !transport->GetCaps().encryption) {
            return false;
        }
        std::lock_guard<std::mutex> lock(transportMutex);
        if (running.load(std::memory_order_acquire)) {
            return false;
        }
        if (ownedTransports[static_cast<size_t>(role)]) {
            ownedTransports[static_cast<size_t>(role)]->Shutdown();
            ownedTransports[static_cast<size_t>(role)].reset();
        }
        transports[static_cast<size_t>(role)] = transport;
        return true;
    }

    bool NetworkHost::AttachOwnedTransport(NetworkRole role, TransportPtr transport)
    {
        if (role >= NetworkRole::Count || !transport) {
            return false;
        }
        if (config.requireEncryption && !transport->GetCaps().encryption) {
            return false;
        }
        std::lock_guard<std::mutex> lock(transportMutex);
        if (running.load(std::memory_order_acquire)) {
            return false;
        }
        if (ownedTransports[static_cast<size_t>(role)]) {
            ownedTransports[static_cast<size_t>(role)]->Shutdown();
        }
        transports[static_cast<size_t>(role)]      = transport.get();
        ownedTransports[static_cast<size_t>(role)] = std::move(transport);
        return true;
    }

    ITransport *NetworkHost::GetTransport(NetworkRole role) const
    {
        if (role >= NetworkRole::Count) {
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(transportMutex);
        return transports[static_cast<size_t>(role)];
    }

    void NetworkHost::SetThreadingModel(NetworkThreading model)
    {
        if (!running.load(std::memory_order_acquire) && model < NetworkThreading::Count) {
            threading = model;
        }
    }

    void NetworkHost::SetClock(std::function<uint64_t()> newClock)
    {
        clock = newClock ? std::move(newClock) : std::function<uint64_t()>(DefaultClockMs);
    }

    uint64_t NetworkHost::Now() const { return clock(); }

    void NetworkHost::SetTokenCodec(const ResumeTokenCodec &codec) { tokenCodec = codec; }

    bool NetworkHost::SetKeyRing(const ResumeKeyRing &ring)
    {
        if (ring.KeyCount() == 0) {
            return false;
        }
        tokenCodec = ResumeTokenCodec(ring);
        return true;
    }

    void NetworkHost::SetServer(bool isServer) { server = isServer; }

    void NetworkHost::RevokeSession(SessionId session, uint64_t expiresAtMs)
    {
        if (!IsValid(session)) {
            return;
        }
        revokedSessions[session.value] = expiresAtMs;
        std::vector<ConnectionId> toClose;
        const auto                it = sessionConnections.find(session.value);
        if (it != sessionConnections.end()) {
            toClose = it->second;
        }
        for (const ConnectionId id : toClose) {
            Disconnect(id, DisconnectReason::ServerShutdown);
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
        std::vector<ConnectionId> out;
        out.reserve(connections.size());
        for (const auto &entry : connections) {
            out.push_back(entry.first);
        }
        return out;
    }

    bool NetworkHost::IsAuthenticated(ConnectionId id) const
    {
        const auto it = connections.find(id);
        return it != connections.end() && it->second.authenticated;
    }

    void NetworkHost::SetConnectHandler(ConnectHandler handler) { connectHandler = std::move(handler); }
    void NetworkHost::SetDisconnectHandler(DisconnectHandler handler) { disconnectHandler = std::move(handler); }
    void NetworkHost::SetMessageHandler(MessageHandler handler) { messageHandler = std::move(handler); }
    void NetworkHost::SetErrorHandler(ErrorHandler handler) { errorHandler = std::move(handler); }
    void NetworkHost::SetRedirectHandler(RedirectHandler handler) { redirectHandler = std::move(handler); }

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

    void NetworkHost::UnregisterChannelHandler(ChannelId channel) { channelHandlers.erase(channel); }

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

    bool NetworkHost::Start()
    {
        std::vector<ITransport *> uniqueTransports;
        {
            std::lock_guard<std::mutex> lock(transportMutex);
            if (running.load(std::memory_order_acquire)) {
                return true;
            }
            for (ITransport *transport : transports) {
                if (transport == nullptr) {
                    continue;
                }
                if (std::find(uniqueTransports.begin(), uniqueTransports.end(), transport) == uniqueTransports.end()) {
                    uniqueTransports.push_back(transport);
                }
            }

            for (ITransport *transport : uniqueTransports) {
                const auto &caps = transport->GetCaps();
                if (config.requireEncryption && !caps.encryption) {
                    return false;
                }
                if (threading == NetworkThreading::OwnedThread && !caps.threading.supportsHostThread) {
                    return false;
                }
            }
            if (config.requireEncryption && uniqueTransports.empty()) {
                return false;
            }

            lifecycle.store(NetworkLifecycle::Accepting, std::memory_order_release);
            drainDeadlineMs = 0;

            for (auto &outQ : laneOutbounds) {
                std::lock_guard<std::mutex> olock(outQ->mutex);
                outQ->accepting = (threading == NetworkThreading::OwnedThread);
            }
            running.store(true, std::memory_order_release);
        }

        if (threading == NetworkThreading::OwnedThread) {
            bool anyPerLane = false;
            for (ITransport *transport : uniqueTransports) {
                if (transport->GetCaps().threading.supportsPerLanePump) {
                    anyPerLane = true;
                    break;
                }
            }
            const uint32_t workerCount = (anyPerLane && lanes.size() > 1u) ? static_cast<uint32_t>(lanes.size()) : 1u;
            activeIoWorkers            = workerCount;
            ioThreads.reserve(workerCount);

            for (uint32_t workerIdx = 0; workerIdx < workerCount; ++workerIdx) {
                ioThreads.emplace_back([this, workerIdx, workerCount, uniqueTransports]() {
                    while (running.load(std::memory_order_acquire)) {
                        if (workerCount == 1u) {
                            for (uint32_t l = 0; l < laneOutbounds.size(); ++l) {
                                FlushOutbound(l);
                            }
                        } else {
                            FlushOutbound(workerIdx);
                        }

                        bool anyPending = false;
                        if (workerCount == 1u) {
                            for (uint32_t l = 0; l < laneOutbounds.size(); ++l) {
                                if (HasPendingOutbound(l)) {
                                    anyPending = true;
                                    break;
                                }
                            }
                        } else {
                            anyPending = HasPendingOutbound(workerIdx);
                        }

                        const uint32_t baseWait  = anyPending ? 0u : std::max<uint32_t>(config.ioWaitMs, 1u);
                        uint32_t       delivered = 0;
                        bool           waited    = false;

                        for (ITransport *transport : uniqueTransports) {
                            const auto &tCaps = transport->GetCaps().threading;
                            if (tCaps.supportsPerLanePump && workerCount > 1u) {
                                const uint32_t tLanes = std::max<uint32_t>(1u, tCaps.ioThreadCount);
                                for (uint32_t tl = workerIdx; tl < tLanes; tl += workerCount) {
                                    const uint32_t wait =
                                        (!waited && tCaps.wakeupSupport && baseWait > 0) ? baseWait : 0u;
                                    TransportEventSink sink;
                                    sink.host      = this;
                                    sink.transport = transport;
                                    sink.laneIndex = workerIdx;
                                    delivered += transport->PumpLane(tl, sink, config.pumpEventBudget, wait);
                                    if (wait > 0) {
                                        waited = true;
                                    }
                                }
                            } else if (workerIdx == 0u) {
                                const uint32_t wait =
                                    (!waited && tCaps.wakeupSupport && baseWait > 0) ? baseWait : 0u;
                                TransportEventSink sink;
                                sink.host      = this;
                                sink.transport = transport;
                                sink.laneIndex = 0u;
                                delivered += transport->Pump(sink, config.pumpEventBudget, wait);
                                if (wait > 0) {
                                    waited = true;
                                }
                            }
                        }

                        if (delivered == 0 && !waited && !anyPending && running.load(std::memory_order_acquire)) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(baseWait));
                        }
                    }

                    if (workerCount == 1u) {
                        for (uint32_t l = 0; l < laneOutbounds.size(); ++l) {
                            FlushOutbound(l);
                        }
                    } else {
                        FlushOutbound(workerIdx);
                    }
                });
            }
        }
        RefreshStatsSnapshot();
        return true;
    }

    void NetworkHost::Stop()
    {
        for (auto &outQ : laneOutbounds) {
            std::lock_guard<std::mutex> lock(outQ->mutex);
            outQ->accepting = false;
        }
        running.store(false, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lock(transportMutex);
            std::vector<ITransport *>   seen;
            for (ITransport *transport : transports) {
                if (transport == nullptr || std::find(seen.begin(), seen.end(), transport) != seen.end()) {
                    continue;
                }
                seen.push_back(transport);
                const auto &tCaps = transport->GetCaps().threading;
                if (tCaps.wakeupSupport) {
                    if (tCaps.supportsPerLanePump) {
                        const uint32_t lanesToWake = std::max(activeIoWorkers, std::max<uint32_t>(1u, tCaps.ioThreadCount));
                        for (uint32_t i = 0; i < lanesToWake; ++i) {
                            transport->WakeupLane(i);
                        }
                    } else {
                        transport->Wakeup();
                    }
                }
            }
        }

        for (auto &thread : ioThreads) {
            if (thread.joinable()) {
                thread.join();
            }
        }
        ioThreads.clear();
        activeIoWorkers = 0;

        for (auto &outQ : laneOutbounds) {
            std::deque<Outbound> leftover;
            {
                std::lock_guard<std::mutex> lock(outQ->mutex);
                leftover.swap(outQ->commands);
            }
            for (auto &cmd : leftover) {
                if (cmd.sync) {
                    std::lock_guard<std::mutex> slock(cmd.sync->mutex);
                    cmd.sync->done = true;
                    cmd.sync->cv.notify_one();
                }
            }
        }

        std::vector<ConnectionId> active = GetActiveConnections();
        for (const ConnectionId id : active) {
            ITransport *transport = TransportFor(id);
            if (transport != nullptr) {
                transport->Close(id, DisconnectReason::ServerShutdown);
            }
            CleanupConnection(id);
        }
        for (const auto &entry : pendingConnects) {
            if (entry.second.transport != nullptr) {
                entry.second.transport->Close(entry.first, DisconnectReason::ServerShutdown);
            }
        }
        pendingConnects.clear();
        hasConnectTarget   = false;
        nextReconnectAtMs  = 0;
        reconnectBackoffMs = 0;

        for (auto &inQ : laneInbounds) {
            std::lock_guard<std::mutex> lock(inQ->mutex);
            inQ->events.clear();
            inQ->messageCount = 0;
            inQ->queuedPerConnection.clear();
            inQ->overflowConnections.clear();
        }
        TransitionLifecycle(NetworkLifecycle::Closed);
        RefreshStatsSnapshot();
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
        RefreshStatsSnapshot();
    }

    void NetworkHost::DrainToClosed(uint32_t timeoutMs)
    {
        if (lifecycle.load(std::memory_order_acquire) == NetworkLifecycle::Closed) {
            return;
        }
        TransitionLifecycle(NetworkLifecycle::Draining);
        drainDeadlineMs = timeoutMs > 0 ? Now() + timeoutMs : 0;
        if (connections.empty()) {
            TransitionLifecycle(NetworkLifecycle::Closed);
        }
        RefreshStatsSnapshot();
    }

    bool NetworkHost::Listen(const NetworkAddress &address, uint32_t maxConnections, NetworkAddress *boundAddressOut)
    {
        if (lifecycle.load(std::memory_order_acquire) != NetworkLifecycle::Accepting) {
            return false;
        }
        ITransport *transport = GetTransport(NetworkRole::Server);
        if (transport == nullptr) {
            transport = GetTransport(config.role);
        }
        if (transport == nullptr) {
            return false;
        }
        ListenDesc desc;
        desc.address        = address;
        desc.maxConnections = maxConnections;
        return DeliverListen(transport, desc, boundAddressOut);
    }

    void NetworkHost::StopListen()
    {
        ITransport *transport = GetTransport(NetworkRole::Server);
        if (transport == nullptr) {
            transport = GetTransport(config.role);
        }
        if (transport != nullptr) {
            DeliverStopListen(transport);
        }
    }

    bool NetworkHost::IsListening() const
    {
        ITransport *transport = GetTransport(NetworkRole::Server);
        if (transport == nullptr) {
            transport = GetTransport(config.role);
        }
        return transport != nullptr && transport->IsListening();
    }

    NetworkAddress NetworkHost::GetListenAddress() const
    {
        ITransport *transport = GetTransport(NetworkRole::Server);
        if (transport == nullptr) {
            transport = GetTransport(config.role);
        }
        return transport != nullptr ? transport->GetListenAddress() : NetworkAddress{};
    }

    ConnectionId NetworkHost::Connect(const NetworkAddress &address, const ResumeToken *resume)
    {
        if (lifecycle.load(std::memory_order_acquire) != NetworkLifecycle::Accepting || !address.IsValid()) {
            return INVALID_CONNECTION_ID;
        }
        ITransport *transport = GetTransport(NetworkRole::Client);
        if (transport == nullptr) {
            transport = GetTransport(config.role);
        }
        if (transport == nullptr) {
            return INVALID_CONNECTION_ID;
        }
        ConnectDesc desc;
        desc.address   = address;
        desc.timeoutMs = config.connectTimeoutMs;
        const ConnectionId id = DeliverConnect(transport, desc);
        if (IsValid(id)) {
            PendingConnect pending;
            pending.transport   = transport;
            pending.startedAtMs = Now();
            if (resume != nullptr && !resume->IsZero()) {
                pending.resumeToken = *resume;
                lastResumeToken     = *resume;
            }
            pendingConnects[id] = pending;
            lastConnectAddress  = address;
            hasConnectTarget    = true;
            nextReconnectAtMs   = 0;
        }
        return id;
    }

    NetResult NetworkHost::Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                DeliveryMode mode)
    {
        if (channel == CONTROL_CHANNEL) {
            return NetResult::InvalidArgument;
        }
        return DeliverSend(id, channel, payload, mode);
    }

    void NetworkHost::Disconnect(ConnectionId id, DisconnectReason reason)
    {
        ITransport *transport = TransportFor(id);
        const bool  wasActive = connections.find(id) != connections.end();
        if (transport == nullptr) {
            const auto pit = pendingConnects.find(id);
            if (pit != pendingConnects.end()) {
                transport = pit->second.transport;
                pendingConnects.erase(pit);
            }
        }
        if (transport != nullptr) {
            DeliverCloseOn(transport, id, reason);
        }
        if (wasActive) {
            CleanupConnection(id);
            NotifyDisconnected(id, reason);
        }
    }

    NetResult NetworkHost::RedirectTo(ConnectionId id, const NetworkAddress &target)
    {
        if (!target.IsValid()) {
            return NetResult::InvalidArgument;
        }
        if (connections.find(id) == connections.end()) {
            return NetResult::NotConnected;
        }
        const SessionId session = GetSession(id);
        if (!IsValid(session)) {
            return NetResult::NotConnected;
        }
        const ResumeToken token = tokenCodec.Issue(session, Now(), config.resumeTokenTtlMs, NextNonce());
        if (token.IsZero()) {
            return NetResult::InvalidArgument;
        }
        std::array<uint8_t, ResumeToken::SERIALIZED_SIZE> tokenBytes{};
        token.Serialize(tokenBytes.data(), static_cast<uint32_t>(tokenBytes.size()));

        const std::string addrText = target.ToString();
        if (addrText.size() > 65535u) {
            return NetResult::PayloadTooLarge;
        }
        std::vector<uint8_t> body;
        body.reserve(2 + addrText.size() + tokenBytes.size());
        ByteWriter writer(body);
        writer.U16(static_cast<uint16_t>(addrText.size()));
        writer.Bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(addrText.data()), addrText.size()));
        writer.Bytes(tokenBytes);

        const NetResult sendResult = SendControl(id, NetControlType::Redirect, body);
        if (sendResult != NetResult::Ok) {
            return sendResult;
        }
        Disconnect(id, DisconnectReason::Redirect);
        return NetResult::Ok;
    }

    uint32_t NetworkHost::GetMaxUserPayload(NetworkRole role) const
    {
        ITransport *transport = GetTransport(role);
        if (transport == nullptr) {
            return 0;
        }
        const uint32_t raw = transport->GetCaps().maxPayload;
        return raw > HOST_FRAME_HEADER_SIZE ? (raw - HOST_FRAME_HEADER_SIZE) : 0u;
    }

    uint32_t NetworkHost::GetMaxUserPayload(ConnectionId id) const
    {
        ITransport *transport = TransportFor(id);
        if (transport == nullptr) {
            return 0;
        }
        const uint32_t raw = transport->GetCaps().maxPayload;
        return raw > HOST_FRAME_HEADER_SIZE ? (raw - HOST_FRAME_HEADER_SIZE) : 0u;
    }

    SessionId NetworkHost::GetSession(ConnectionId id) const
    {
        const auto it = connectionSessions.find(id);
        return it != connectionSessions.end() ? it->second : INVALID_SESSION_ID;
    }

    ConnectionId NetworkHost::GetConnection(SessionId session) const
    {
        const auto it = sessionConnections.find(session.value);
        if (it == sessionConnections.end() || it->second.empty()) {
            return INVALID_CONNECTION_ID;
        }
        return it->second.back();
    }

    bool NetworkHost::BindSession(ConnectionId id, SessionId session)
    {
        if (!IsValid(id) || !IsValid(session) || connections.find(id) == connections.end()) {
            return false;
        }
        const auto old = connectionSessions.find(id);
        if (old != connectionSessions.end()) {
            auto &list = sessionConnections[old->second.value];
            list.erase(std::remove(list.begin(), list.end(), id), list.end());
            if (list.empty()) {
                sessionConnections.erase(old->second.value);
            }
        }
        connectionSessions[id] = session;
        sessionConnections[session.value].push_back(id);
        return true;
    }

    uint32_t NetworkHost::GetLaneIndex(ConnectionId id) const { return LaneIndexFor(id); }

    NetworkHostStats NetworkHost::GetStats() const
    {
        std::lock_guard<std::mutex> lock(statsMutex);
        NetworkHostStats            out = cachedStats;
        const NetBufferPoolStats    ps  = bufferPool.GetStats();
        out.messagesDropped             = messagesDropped.load(std::memory_order_relaxed);
        out.poolHits                    = ps.hits;
        out.poolMisses                  = ps.misses;
        return out;
    }

    void NetworkHost::RefreshStatsSnapshot()
    {
        NetworkHostStats stats;
        stats.activeConnections = static_cast<uint32_t>(connections.size());
        stats.laneCount         = std::min<uint32_t>(static_cast<uint32_t>(lanes.size()), NETWORK_MAX_LANES);
        stats.bytesIn           = bytesIn;
        stats.bytesOut          = bytesOut;
        stats.messagesDropped   = messagesDropped.load(std::memory_order_relaxed);
        stats.reconnectAttempts = reconnectAttempts;
        stats.protocolErrors    = protocolErrors;

        uint64_t rttSum   = 0;
        uint32_t rttCount = 0;
        for (const auto &entry : connections) {
            if (entry.second.transport != nullptr) {
                rttSum += entry.second.transport->GetRttMs(entry.first);
                ++rttCount;
            }
        }
        stats.rttMs = rttCount > 0 ? static_cast<uint32_t>(rttSum / rttCount) : 0u;

        for (uint32_t i = 0; i < stats.laneCount; ++i) {
            stats.lanes[i].connections = static_cast<uint32_t>(lanes[i].connections.size());
            stats.lanes[i].bytesIn     = lanes[i].bytesIn;
            stats.lanes[i].bytesOut    = lanes[i].bytesOut;
            {
                std::lock_guard<std::mutex> qlock(laneInbounds[i]->mutex);
                stats.lanes[i].queuedInbound = static_cast<uint32_t>(laneInbounds[i]->events.size());
            }
        }

        const NetBufferPoolStats poolStats = bufferPool.GetStats();
        stats.poolHits                     = poolStats.hits;
        stats.poolMisses                   = poolStats.misses;

        std::lock_guard<std::mutex> lock(statsMutex);
        cachedStats = stats;
    }

    ITransport *NetworkHost::TransportFor(ConnectionId id) const
    {
        const auto it = connections.find(id);
        return it != connections.end() ? it->second.transport : nullptr;
    }

    NetworkLane *NetworkHost::LaneFor(ConnectionId id) { return &lanes[LaneIndexFor(id)]; }

    uint32_t NetworkHost::LaneIndexFor(ConnectionId id) const
    {
        if (lanes.size() <= 1u) {
            return 0u;
        }
        return static_cast<uint32_t>(ConnectionIdHash{}(id) % lanes.size());
    }

    bool NetworkHost::NeedsDefer(ITransport *transport) const
    {
        return threading == NetworkThreading::OwnedThread && running.load(std::memory_order_acquire) &&
               transport != nullptr && !transport->GetCaps().threading.threadSafeSend;
    }

    NetResult NetworkHost::EnqueueDeferredOutbound(ITransport *transport, ConnectionId id, Outbound &&command)
    {
        const bool     perLane = transport != nullptr && transport->GetCaps().threading.supportsPerLanePump;
        const uint32_t targetLane =
            (perLane && activeIoWorkers > 1u && IsValid(id)) ? (LaneIndexFor(id) % activeIoWorkers) : 0u;
        {
            std::lock_guard<std::mutex> lock(laneOutbounds[targetLane]->mutex);
            if (!laneOutbounds[targetLane]->accepting) {
                return NetResult::Closed;
            }
            if (command.kind == Outbound::Kind::Send &&
                laneOutbounds[targetLane]->commands.size() >= MAX_OUTBOUND_QUEUE_PER_LANE) {
                return NetResult::QueueFull;
            }
            laneOutbounds[targetLane]->commands.push_back(std::move(command));
        }
        if (transport != nullptr && transport->GetCaps().threading.wakeupSupport) {
            if (perLane) {
                transport->WakeupLane(targetLane);
            } else {
                transport->Wakeup();
            }
        }
        return NetResult::Ok;
    }

    bool NetworkHost::DeliverListen(ITransport *transport, const ListenDesc &desc, NetworkAddress *boundAddressOut)
    {
        if (!NeedsDefer(transport)) {
            return transport->Listen(desc, boundAddressOut);
        }
        const auto sync = std::make_shared<SyncOp>();
        Outbound   cmd;
        cmd.kind           = Outbound::Kind::Listen;
        cmd.transport      = transport;
        cmd.address        = desc.address;
        cmd.maxConnections = desc.maxConnections;
        cmd.sync           = sync;
        if (EnqueueDeferredOutbound(transport, INVALID_CONNECTION_ID, std::move(cmd)) != NetResult::Ok) {
            return false;
        }
        std::unique_lock<std::mutex> lock(sync->mutex);
        sync->cv.wait(lock, [&]() { return sync->done; });
        if (sync->listenResult && boundAddressOut != nullptr) {
            *boundAddressOut = sync->boundAddress;
        }
        return sync->listenResult;
    }

    void NetworkHost::DeliverStopListen(ITransport *transport)
    {
        if (!NeedsDefer(transport)) {
            transport->StopListen();
            return;
        }
        const auto sync = std::make_shared<SyncOp>();
        Outbound   cmd;
        cmd.kind      = Outbound::Kind::StopListen;
        cmd.transport = transport;
        cmd.sync      = sync;
        if (EnqueueDeferredOutbound(transport, INVALID_CONNECTION_ID, std::move(cmd)) != NetResult::Ok) {
            return;
        }
        std::unique_lock<std::mutex> lock(sync->mutex);
        sync->cv.wait(lock, [&]() { return sync->done; });
    }

    ConnectionId NetworkHost::DeliverConnect(ITransport *transport, const ConnectDesc &desc)
    {
        if (!NeedsDefer(transport)) {
            return transport->Connect(desc);
        }
        const auto sync = std::make_shared<SyncOp>();
        Outbound   cmd;
        cmd.kind      = Outbound::Kind::Connect;
        cmd.transport = transport;
        cmd.address   = desc.address;
        cmd.sync      = sync;
        if (EnqueueDeferredOutbound(transport, INVALID_CONNECTION_ID, std::move(cmd)) != NetResult::Ok) {
            return INVALID_CONNECTION_ID;
        }
        std::unique_lock<std::mutex> lock(sync->mutex);
        sync->cv.wait(lock, [&]() { return sync->done; });
        return sync->connectionResult;
    }

    NetResult NetworkHost::DeliverSend(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                       DeliveryMode mode)
    {
        if (mode >= DeliveryMode::Count) {
            return NetResult::UnsupportedDeliveryMode;
        }
        ITransport *transport = TransportFor(id);
        if (transport == nullptr) {
            return NetResult::NotConnected;
        }
        const auto &caps = transport->GetCaps();
        if (!caps.Supports(mode)) {
            return NetResult::UnsupportedDeliveryMode;
        }
        const size_t framedSize = HOST_FRAME_HEADER_SIZE + payload.size();
        if (framedSize > caps.maxPayload) {
            return NetResult::PayloadTooLarge;
        }

        const uint32_t  laneIdx = LaneIndexFor(id);
        PooledNetBuffer framed  = bufferPool.FrameWithHeader(channel, 0u, payload, laneIdx);

        if (NeedsDefer(transport)) {
            Outbound cmd;
            cmd.kind       = Outbound::Kind::Send;
            cmd.transport  = transport;
            cmd.connection = id;
            cmd.channel    = 0;
            cmd.mode       = mode;
            cmd.payload    = std::move(framed);
            const NetResult queued = EnqueueDeferredOutbound(transport, id, std::move(cmd));
            if (queued != NetResult::Ok) {
                return queued;
            }
            bytesOut += payload.size();
            LaneFor(id)->bytesOut += payload.size();
            return NetResult::Ok;
        }

        const NetResult result = transport->Send(id, 0, framed.Span(), mode);
        if (result == NetResult::Ok) {
            bytesOut += payload.size();
            LaneFor(id)->bytesOut += payload.size();
        }
        return result;
    }

    void NetworkHost::DeliverCloseOn(ITransport *transport, ConnectionId id, DisconnectReason reason)
    {
        if (transport == nullptr) {
            return;
        }
        if (NeedsDefer(transport)) {
            Outbound cmd;
            cmd.kind       = Outbound::Kind::Close;
            cmd.transport  = transport;
            cmd.connection = id;
            cmd.reason     = reason;
            (void)EnqueueDeferredOutbound(transport, id, std::move(cmd));
            return;
        }
        transport->Close(id, reason);
    }

    void NetworkHost::FlushOutbound(uint32_t laneIndex)
    {
        std::deque<Outbound> batch;
        {
            std::lock_guard<std::mutex> lock(laneOutbounds[laneIndex]->mutex);
            if (laneOutbounds[laneIndex]->commands.empty()) {
                return;
            }
            batch.swap(laneOutbounds[laneIndex]->commands);
        }
        for (auto &cmd : batch) {
            if (cmd.transport == nullptr) {
                if (cmd.sync) {
                    std::lock_guard<std::mutex> lock(cmd.sync->mutex);
                    cmd.sync->done = true;
                    cmd.sync->cv.notify_one();
                }
                continue;
            }
            switch (cmd.kind) {
            case Outbound::Kind::Send:
                (void)cmd.transport->Send(cmd.connection, cmd.channel, cmd.payload.Span(), cmd.mode);
                break;
            case Outbound::Kind::Close:
                cmd.transport->Close(cmd.connection, cmd.reason);
                break;
            case Outbound::Kind::Connect: {
                ConnectDesc desc;
                desc.address          = cmd.address;
                desc.timeoutMs        = config.connectTimeoutMs;
                const ConnectionId id = cmd.transport->Connect(desc);
                if (cmd.sync) {
                    std::lock_guard<std::mutex> lock(cmd.sync->mutex);
                    cmd.sync->connectionResult = id;
                    cmd.sync->done             = true;
                    cmd.sync->cv.notify_one();
                }
                break;
            }
            case Outbound::Kind::Listen: {
                ListenDesc     desc;
                desc.address        = cmd.address;
                desc.maxConnections = cmd.maxConnections;
                NetworkAddress bound;
                const bool     ok = cmd.transport->Listen(desc, &bound);
                if (cmd.sync) {
                    std::lock_guard<std::mutex> lock(cmd.sync->mutex);
                    cmd.sync->listenResult = ok;
                    cmd.sync->boundAddress = bound;
                    cmd.sync->done         = true;
                    cmd.sync->cv.notify_one();
                }
                break;
            }
            case Outbound::Kind::StopListen: {
                cmd.transport->StopListen();
                if (cmd.sync) {
                    std::lock_guard<std::mutex> lock(cmd.sync->mutex);
                    cmd.sync->done = true;
                    cmd.sync->cv.notify_one();
                }
                break;
            }
            case Outbound::Kind::Count:
                break;
            }
        }
    }

    bool NetworkHost::HasPendingOutbound(uint32_t laneIndex) const
    {
        std::lock_guard<std::mutex> lock(laneOutbounds[laneIndex]->mutex);
        return !laneOutbounds[laneIndex]->commands.empty();
    }

    void NetworkHost::EnqueueConnected(uint32_t laneIndex, ITransport *transport, ConnectionId id)
    {
        QueuedEvent event;
        event.type       = NetEventType::Connected;
        event.connection = id;
        event.transport  = transport;
        PushLifecycleEvent(laneIndex, std::move(event));
    }

    void NetworkHost::EnqueueDisconnected(uint32_t laneIndex, ConnectionId id, DisconnectReason reason)
    {
        QueuedEvent event;
        event.type       = NetEventType::Disconnected;
        event.connection = id;
        event.reason     = reason;
        PushLifecycleEvent(laneIndex, std::move(event));
    }

    void NetworkHost::EnqueueMessage(uint32_t laneIndex, ConnectionId id, ChannelId channel, MessageSequence sequence,
                                     std::span<const uint8_t> payload)
    {
        const uint32_t targetLane = IsValid(id) ? LaneIndexFor(id) : (laneIndex % static_cast<uint32_t>(lanes.size()));
        QueuedEvent    event;
        event.type       = NetEventType::Message;
        event.connection = id;
        event.channel    = channel;
        event.sequence   = sequence;
        event.payload    = bufferPool.CopyFrom(payload, targetLane);
        PushMessageEvent(targetLane, std::move(event));
    }

    void NetworkHost::EnqueueError(uint32_t laneIndex, ConnectionId id, NetResult error)
    {
        QueuedEvent event;
        event.type       = NetEventType::Error;
        event.connection = id;
        event.error      = error;
        PushLifecycleEvent(laneIndex, std::move(event));
    }

    void NetworkHost::PushLifecycleEvent(uint32_t laneIndex, QueuedEvent &&event)
    {
        const uint32_t targetLane =
            IsValid(event.connection) ? LaneIndexFor(event.connection)
                                      : (laneIndex % static_cast<uint32_t>(laneInbounds.size()));
        LaneInboundQueue           &lane = *laneInbounds[targetLane];
        std::lock_guard<std::mutex> lock(lane.mutex);
        lane.events.push_back(std::move(event));
    }

    void NetworkHost::PushMessageEvent(uint32_t laneIndex, QueuedEvent &&event)
    {
        const uint32_t    targetLane = laneIndex % static_cast<uint32_t>(laneInbounds.size());
        LaneInboundQueue &lane       = *laneInbounds[targetLane];
        std::lock_guard<std::mutex> lock(lane.mutex);

        const uint32_t perConnCap = config.perConnectionQueueCapacity > 0u
                                        ? std::min(config.perConnectionQueueCapacity, perLaneQueueCapacity)
                                        : perLaneQueueCapacity;
        const uint32_t connQueued =
            IsValid(event.connection) ? lane.queuedPerConnection[event.connection] : 0u;
        const bool overConn = IsValid(event.connection) && connQueued >= perConnCap;
        const bool overLane = lane.messageCount >= perLaneQueueCapacity;
        if (overConn || overLane) {
            messagesDropped.fetch_add(1u, std::memory_order_relaxed);
            if (overConn) {
                lane.overflowConnections.insert(event.connection);
            } else if (overLane && IsValid(event.connection)) {
                // Blame the connection holding the most queued messages rather than an innocent trigger peer.
                ConnectionId worst     = event.connection;
                uint32_t     worstLoad = connQueued;
                for (const auto &entry : lane.queuedPerConnection) {
                    if (entry.second > worstLoad) {
                        worst     = entry.first;
                        worstLoad = entry.second;
                    }
                }
                lane.overflowConnections.insert(worst);
            }
            return;
        }
        if (IsValid(event.connection)) {
            lane.queuedPerConnection[event.connection] = connQueued + 1u;
        }
        ++lane.messageCount;
        lane.events.push_back(std::move(event));
    }

    void NetworkHost::PumpAll(uint32_t waitMs)
    {
        std::vector<ITransport *> uniqueTransports;
        {
            std::lock_guard<std::mutex> lock(transportMutex);
            for (ITransport *transport : transports) {
                if (transport != nullptr &&
                    std::find(uniqueTransports.begin(), uniqueTransports.end(), transport) == uniqueTransports.end()) {
                    uniqueTransports.push_back(transport);
                }
            }
        }
        for (ITransport *transport : uniqueTransports) {
            TransportEventSink sink;
            sink.host      = this;
            sink.transport = transport;
            sink.laneIndex = 0u;
            transport->Pump(sink, config.pumpEventBudget, waitMs);
        }
    }

    void NetworkHost::DrainEvents()
    {
        std::deque<QueuedEvent> batch;
        for (auto &lane : laneInbounds) {
            std::lock_guard<std::mutex> lock(lane->mutex);
            while (!lane->events.empty()) {
                batch.push_back(std::move(lane->events.front()));
                lane->events.pop_front();
            }
            lane->messageCount = 0;
            lane->queuedPerConnection.clear();
        }

        const uint64_t now = Now();

        for (auto &event : batch) {
            switch (event.type) {
            case NetEventType::Connected: {
                if (lifecycle.load(std::memory_order_acquire) != NetworkLifecycle::Accepting) {
                    DeliverCloseOn(event.transport, event.connection, DisconnectReason::ServerShutdown);
                    pendingConnects.erase(event.connection);
                    break;
                }
                bool        isOutbound = false;
                ResumeToken resumeToken;
                const auto  pit = pendingConnects.find(event.connection);
                if (pit != pendingConnects.end()) {
                    isOutbound  = true;
                    resumeToken = pit->second.resumeToken;
                    pendingConnects.erase(pit);
                }
                ConnectionEntry entry;
                entry.transport          = event.transport;
                entry.connectTimeMs      = now;
                entry.lastActivityMs     = now;
                entry.lastHeartbeatMs    = now;
                entry.outbound           = isOutbound;
                entry.authenticated      = !config.requireHandshake;
                entry.rate.windowStartMs = now;
                connections[event.connection] = entry;
                LaneFor(event.connection)->Add(event.connection);
                if (isOutbound || !server) {
                    reconnectBackoffMs = 0;
                }
                NotifyConnected(event.connection);

                if ((isOutbound || !server) && connections.find(event.connection) != connections.end()) {
                    std::array<uint8_t, ResumeToken::SERIALIZED_SIZE> tokenBuf{};
                    std::span<const uint8_t>                          body;
                    if (isOutbound && !resumeToken.IsZero()) {
                        resumeToken.Serialize(tokenBuf.data(), static_cast<uint32_t>(tokenBuf.size()));
                        body = tokenBuf;
                    }
                    (void)SendControl(event.connection, NetControlType::Hello, body);
                }
                break;
            }
            case NetEventType::Disconnected: {
                pendingConnects.erase(event.connection);
                if (connections.find(event.connection) == connections.end()) {
                    break;
                }
                CleanupConnection(event.connection);
                NotifyDisconnected(event.connection, event.reason);
                if (event.reason != DisconnectReason::LocalClose && event.reason != DisconnectReason::Redirect) {
                    ScheduleAutoReconnect(now);
                }
                break;
            }
            case NetEventType::Message: {
                const auto connIt = connections.find(event.connection);
                if (connIt == connections.end()) {
                    break;
                }
                connIt->second.lastActivityMs = now;

                // Enforce rate limits before frame parsing so malformed floods cannot bypass limits.
                if (config.maxPacketsPerSec > 0 || config.maxBytesPerSec > 0) {
                    RateBucket &bucket = connIt->second.rate;
                    if (now >= bucket.windowStartMs + 1000u) {
                        bucket.windowStartMs = now;
                        bucket.packets       = 0;
                        bucket.bytes         = 0;
                    }
                    ++bucket.packets;
                    bucket.bytes += event.payload.Size();
                    const bool overPkts  = config.maxPacketsPerSec > 0 && bucket.packets > config.maxPacketsPerSec;
                    const bool overBytes = config.maxBytesPerSec > 0 && bucket.bytes > config.maxBytesPerSec;
                    if (overPkts || overBytes) {
                        ++protocolErrors;
                        Disconnect(event.connection, DisconnectReason::Backpressure);
                        break;
                    }
                }

                if (event.payload.Size() < HOST_FRAME_HEADER_SIZE) {
                    ++protocolErrors;
                    break;
                }
                const ChannelId logicalChannel = event.payload[0];
                const uint8_t   frameFlags     = event.payload[1];
                if (frameFlags != 0u) {
                    ++protocolErrors;
                    break;
                }
                const std::span<const uint8_t> body = event.payload.Span().subspan(HOST_FRAME_HEADER_SIZE);
                bytesIn += body.size();
                LaneFor(event.connection)->bytesIn += body.size();

                if (logicalChannel == CONTROL_CHANNEL) {
                    HandleControl(event.connection, body);
                    break;
                }

                // Fail-closed gate: block non-control channels prior to session authentication.
                if (config.requireHandshake && !connIt->second.authenticated) {
                    ++protocolErrors;
                    break;
                }

                const auto chIt = channelHandlers.find(logicalChannel);
                if (chIt != channelHandlers.end() && chIt->second) {
                    const MessageHandler handler = chIt->second;
                    handler(event.connection, logicalChannel, event.sequence, body);
                } else if (messageHandler) {
                    const MessageHandler handler = messageHandler;
                    handler(event.connection, logicalChannel, event.sequence, body);
                }
                break;
            }
            case NetEventType::Error: {
                const bool wasPending = pendingConnects.erase(event.connection) > 0;
                NotifyError(event.connection, event.error);
                if (wasPending) {
                    ScheduleAutoReconnect(now);
                }
                break;
            }
            case NetEventType::Count:
                break;
            }
        }
    }

    void NetworkHost::HandleOverflow()
    {
        std::vector<ConnectionId> offending;
        for (auto &lane : laneInbounds) {
            std::lock_guard<std::mutex> lock(lane->mutex);
            if (!lane->overflowConnections.empty()) {
                offending.insert(offending.end(), lane->overflowConnections.begin(), lane->overflowConnections.end());
                lane->overflowConnections.clear();
            }
        }
        std::sort(offending.begin(), offending.end());
        offending.erase(std::unique(offending.begin(), offending.end()), offending.end());
        for (const ConnectionId id : offending) {
            if (connections.find(id) != connections.end()) {
                Disconnect(id, DisconnectReason::Backpressure);
            }
        }
    }

    void NetworkHost::CleanupConnection(ConnectionId id)
    {
        connections.erase(id);
        pendingConnects.erase(id);
        LaneFor(id)->Remove(id);

        const auto sit = connectionSessions.find(id);
        if (sit != connectionSessions.end()) {
            const uint64_t sid = sit->second.value;
            connectionSessions.erase(sit);
            const auto scit = sessionConnections.find(sid);
            if (scit != sessionConnections.end()) {
                auto &list = scit->second;
                list.erase(std::remove(list.begin(), list.end(), id), list.end());
                if (list.empty()) {
                    sessionConnections.erase(scit);
                }
            }
        }

        if (lifecycle.load(std::memory_order_acquire) == NetworkLifecycle::Draining && connections.empty()) {
            TransitionLifecycle(NetworkLifecycle::Closed);
        }
    }

    void NetworkHost::ScheduleAutoReconnect(uint64_t now)
    {
        if (server || !config.autoReconnect || !hasConnectTarget ||
            lifecycle.load(std::memory_order_acquire) != NetworkLifecycle::Accepting) {
            return;
        }
        if (reconnectBackoffMs == 0) {
            reconnectBackoffMs = std::max<uint32_t>(1u, config.reconnectInitialBackoffMs);
        }
        nextReconnectAtMs = now + reconnectBackoffMs;
    }

    void NetworkHost::RunTimers()
    {
        const uint64_t now = Now();

        // Expire stalled pending outbound connects so auto-reconnect can retry cleanly.
        if (config.connectTimeoutMs > 0 && !pendingConnects.empty()) {
            std::vector<ConnectionId> expiredPending;
            for (const auto &entry : pendingConnects) {
                if (now >= entry.second.startedAtMs + config.connectTimeoutMs) {
                    expiredPending.push_back(entry.first);
                }
            }
            for (const ConnectionId id : expiredPending) {
                const auto pit = pendingConnects.find(id);
                if (pit != pendingConnects.end()) {
                    DeliverCloseOn(pit->second.transport, id, DisconnectReason::Timeout);
                    pendingConnects.erase(pit);
                    ScheduleAutoReconnect(now);
                }
            }
        }

        std::vector<ConnectionId> timedOut;
        std::vector<ConnectionId> heartbeatDue;
        for (const auto &entry : connections) {
            const ConnectionId id = entry.first;
            if (config.handshakeTimeoutMs > 0 && !entry.second.authenticated &&
                now >= entry.second.connectTimeMs + config.handshakeTimeoutMs) {
                timedOut.push_back(id);
                continue;
            }
            if (config.timeoutMs > 0 && now >= entry.second.lastActivityMs + config.timeoutMs) {
                timedOut.push_back(id);
                continue;
            }
            if (config.heartbeatIntervalMs > 0 && now >= entry.second.lastHeartbeatMs + config.heartbeatIntervalMs) {
                heartbeatDue.push_back(id);
            }
        }

        for (const ConnectionId id : timedOut) {
            Disconnect(id, DisconnectReason::Timeout);
            ScheduleAutoReconnect(now);
        }
        for (const ConnectionId id : heartbeatDue) {
            const auto it = connections.find(id);
            if (it != connections.end()) {
                it->second.lastHeartbeatMs = now;
                (void)SendControl(id, NetControlType::Heartbeat, {});
            }
        }

        if (lifecycle.load(std::memory_order_acquire) == NetworkLifecycle::Draining) {
            if (connections.empty()) {
                TransitionLifecycle(NetworkLifecycle::Closed);
            } else if (drainDeadlineMs != 0 && now >= drainDeadlineMs) {
                std::vector<ConnectionId> remaining = GetActiveConnections();
                for (const ConnectionId id : remaining) {
                    Disconnect(id, DisconnectReason::ServerShutdown);
                }
                TransitionLifecycle(NetworkLifecycle::Closed);
            }
        }

        for (auto it = usedNonces.begin(); it != usedNonces.end();) {
            if (now > it->second) {
                it = usedNonces.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = revokedSessions.begin(); it != revokedSessions.end();) {
            if (it->second != 0 && now > it->second) {
                it = revokedSessions.erase(it);
            } else {
                ++it;
            }
        }
    }

    void NetworkHost::ProcessReconnect()
    {
        if (server || !config.autoReconnect || !hasConnectTarget || nextReconnectAtMs == 0 ||
            !connections.empty() || !pendingConnects.empty() ||
            lifecycle.load(std::memory_order_acquire) != NetworkLifecycle::Accepting) {
            return;
        }
        const uint64_t now = Now();
        if (now < nextReconnectAtMs) {
            return;
        }
        nextReconnectAtMs = 0;
        ++reconnectAttempts;
        const ResumeToken *token = lastResumeToken.IsZero() ? nullptr : &lastResumeToken;
        const ConnectionId id    = Connect(lastConnectAddress, token);
        const uint32_t     maxBo = std::max<uint32_t>(1u, config.reconnectMaxBackoffMs);
        const uint32_t     base  = std::max<uint32_t>(1u, reconnectBackoffMs);
        const uint32_t     doubled = (base > (std::numeric_limits<uint32_t>::max() / 2u)) ? maxBo : (base * 2u);
        reconnectBackoffMs         = std::min(doubled, maxBo);
        if (!IsValid(id)) {
            nextReconnectAtMs = now + reconnectBackoffMs;
        }
    }

    uint64_t NetworkHost::NextNonce()
    {
        ++nonceCounter;
        if (nonceCounter == 0) {
            ++nonceCounter;
        }
        return (static_cast<uint64_t>(hostInstanceId) << 32u) | static_cast<uint64_t>(nonceCounter);
    }

    SessionId NetworkHost::AllocateSessionId()
    {
        for (;;) {
            ++sessionCounter;
            if ((sessionCounter & 0xFFFFFFFFull) == 0ull) {
                ++sessionCounter;
            }
            const uint64_t candidate =
                (static_cast<uint64_t>(hostInstanceId) << 32u) | (sessionCounter & 0xFFFFFFFFull);
            if (sessionConnections.find(candidate) == sessionConnections.end() &&
                revokedSessions.find(candidate) == revokedSessions.end()) {
                return SessionId{candidate};
            }
        }
    }

    NetResult NetworkHost::SendControl(ConnectionId id, NetControlType type, std::span<const uint8_t> body)
    {
        constexpr size_t STACK_CAP = 128u;
        if (1u + body.size() <= STACK_CAP) {
            std::array<uint8_t, STACK_CAP> stackBuf{};
            stackBuf[0] = static_cast<uint8_t>(type);
            if (!body.empty()) {
                std::memcpy(stackBuf.data() + 1u, body.data(), body.size());
            }
            return DeliverSend(id, CONTROL_CHANNEL, std::span<const uint8_t>(stackBuf.data(), 1u + body.size()),
                               DeliveryMode::ReliableOrdered);
        }
        std::vector<uint8_t> packet;
        packet.reserve(1u + body.size());
        ByteWriter writer(packet);
        writer.U8(static_cast<uint8_t>(type));
        writer.Bytes(body);
        return DeliverSend(id, CONTROL_CHANNEL, packet, DeliveryMode::ReliableOrdered);
    }

    void NetworkHost::HandleControl(ConnectionId id, std::span<const uint8_t> payload)
    {
        ByteReader     reader(payload);
        NetControlType type = NetControlType::Hello;
        if (!ReadEnumChecked(reader, type, NetControlType::Hello)) {
            ++protocolErrors;
            return;
        }
        const std::span<const uint8_t> body = reader.Rest();

        switch (type) {
        case NetControlType::Hello: {
            const auto connIt = connections.find(id);
            if (!server || connIt == connections.end() || connIt->second.outbound) {
                ++protocolErrors;
                return;
            }
            // Reject duplicate Hello on an already-authenticated connection to prevent session spam.
            if (connIt->second.authenticated && IsValid(GetSession(id))) {
                ++protocolErrors;
                return;
            }
            const uint64_t now     = Now();
            SessionId      session = INVALID_SESSION_ID;
            if (!body.empty()) {
                ResumeToken token;
                if (!ResumeToken::Deserialize(body.data(), static_cast<uint32_t>(body.size()), token)) {
                    ++protocolErrors;
                    return;
                }
                if (!tokenCodec.Verify(token, now)) {
                    ++protocolErrors;
                } else {
                    const SessionId candidate{token.session};
                    const bool      replayed = usedNonces.find(token.nonce) != usedNonces.end();
                    if (!replayed && !IsSessionRevoked(candidate, now)) {
                        session                 = candidate;
                        usedNonces[token.nonce] = token.expiresAtMs;
                    } else {
                        ++protocolErrors;
                    }
                }
            }
            if (!IsValid(session)) {
                session = AllocateSessionId();
            }
            const ResumeToken issued = tokenCodec.Issue(session, now, config.resumeTokenTtlMs, NextNonce());
            if (issued.IsZero()) {
                ++protocolErrors;
                return;
            }
            BindSession(id, session);
            connIt->second.authenticated = true;

            std::array<uint8_t, 8u + ResumeToken::SERIALIZED_SIZE> ack{};
            for (uint32_t i = 0; i < 8u; ++i) {
                ack[i] = static_cast<uint8_t>((session.value >> (i * 8u)) & 0xFFu);
            }
            issued.Serialize(ack.data() + 8u, ResumeToken::SERIALIZED_SIZE);
            (void)SendControl(id, NetControlType::HelloAck, ack);
            NotifySession(id, session);
            break;
        }
        case NetControlType::HelloAck: {
            const auto connIt = connections.find(id);
            if (connIt == connections.end() || (server && !connIt->second.outbound)) {
                ++protocolErrors;
                return;
            }
            if (connIt->second.authenticated && IsValid(GetSession(id))) {
                ++protocolErrors;
                return;
            }
            ByteReader               ackReader(body);
            uint64_t                 sessionValue = 0;
            std::span<const uint8_t> tokenSpan;
            if (!ackReader.U64(sessionValue) || !ackReader.Bytes(ResumeToken::SERIALIZED_SIZE, tokenSpan) ||
                !ackReader.Rest().empty() || sessionValue == 0) {
                ++protocolErrors;
                return;
            }
            ResumeToken token;
            if (!ResumeToken::Deserialize(tokenSpan.data(), static_cast<uint32_t>(tokenSpan.size()), token) ||
                token.session != sessionValue) {
                ++protocolErrors;
                return;
            }
            const SessionId session{sessionValue};
            BindSession(id, session);
            connIt->second.authenticated = true;
            lastResumeToken              = token;
            reconnectBackoffMs           = 0;
            NotifySession(id, session);
            break;
        }
        case NetControlType::Redirect: {
            const auto connIt = connections.find(id);
            if (connIt == connections.end() || (server && !connIt->second.outbound) ||
                (config.requireHandshake && !connIt->second.authenticated)) {
                ++protocolErrors;
                return;
            }
            ByteReader               redReader(body);
            uint16_t                 addrLen = 0;
            std::span<const uint8_t> addrSpan;
            std::span<const uint8_t> tokenSpan;
            if (!redReader.U16(addrLen) || !redReader.Bytes(addrLen, addrSpan) ||
                !redReader.Bytes(ResumeToken::SERIALIZED_SIZE, tokenSpan) || !redReader.Rest().empty()) {
                ++protocolErrors;
                return;
            }
            ResumeToken token;
            if (!ResumeToken::Deserialize(tokenSpan.data(), static_cast<uint32_t>(tokenSpan.size()), token) ||
                token.session == 0u) {
                ++protocolErrors;
                return;
            }
            const std::string    addrText(reinterpret_cast<const char *>(addrSpan.data()), addrSpan.size());
            const NetworkAddress target = NetworkAddress::Parse(addrText);
            if (!target.IsValid()) {
                ++protocolErrors;
                return;
            }
            const SessionId session{token.session};
            lastResumeToken = token;
            NotifyRedirect(target, session, token);
            Disconnect(id, DisconnectReason::Redirect);
            break;
        }
        case NetControlType::Heartbeat:
            break;
        case NetControlType::Count:
            ++protocolErrors;
            break;
        }
    }

    void NetworkHost::NotifyConnected(ConnectionId id)
    {
        if (connectHandler) {
            const ConnectHandler handler = connectHandler;
            handler(id);
        }
        connectObservers.Notify(id);
    }

    void NetworkHost::NotifyDisconnected(ConnectionId id, DisconnectReason reason)
    {
        if (disconnectHandler) {
            const DisconnectHandler handler = disconnectHandler;
            handler(id, reason);
        }
        disconnectObservers.Notify(id, reason);
    }

    void NetworkHost::NotifySession(ConnectionId id, SessionId session)
    {
        sessionObservers.Notify(id, session);
    }

    void NetworkHost::NotifyRedirect(const NetworkAddress &address, SessionId session, const ResumeToken &token)
    {
        if (redirectHandler) {
            const RedirectHandler handler = redirectHandler;
            handler(address, session, token);
        }
        redirectObservers.Notify(address, session, token);
    }

    void NetworkHost::NotifyError(ConnectionId id, NetResult error)
    {
        if (errorHandler) {
            const ErrorHandler handler = errorHandler;
            handler(id, error);
        }
    }

    void NetworkHost::TransitionLifecycle(NetworkLifecycle next)
    {
        if (lifecycle.load(std::memory_order_acquire) == next) {
            return;
        }
        lifecycle.store(next, std::memory_order_release);
        lifecycleObservers.Notify(next);
    }

} // namespace sky::net
