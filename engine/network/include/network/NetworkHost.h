//
// Created on 2026/09/25.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/INetBackend.h>
#include <network/NetBufferPool.h>
#include <network/NetworkAddress.h>
#include <network/NetworkCaps.h>
#include <network/NetworkChannels.h>
#include <network/NetworkHostConfig.h>
#include <network/NetworkLane.h>
#include <network/NetworkSession.h>
#include <network/NetworkStats.h>
#include <network/NetworkTypes.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

namespace sky::net {

    // Host frame header (logicalChannel u8 + frameFlags u8) decouples logical channels from backend physical channels.
    inline constexpr uint32_t HOST_FRAME_HEADER_SIZE = 2;

    enum class NetControlType : uint8_t {
        Hello = 1,
        HelloAck = 2,
        Redirect = 3,
        Heartbeat = 4,
        Count
    };

    // Host-agnostic network host: composes one backend per role, drains events on the caller thread, and
    // owns the threading and timing policy. It has no World/ECS/render dependency.
    class NetworkHost final {
    public:
        using ObserverToken     = uint64_t;
        using ConnectHandler    = std::function<void(ConnectionId)>;
        using DisconnectHandler = std::function<void(ConnectionId, DisconnectReason)>;
        using MessageHandler    = std::function<void(ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t>)>;
        using ErrorHandler      = std::function<void(ConnectionId, NetResult)>;
        using RedirectHandler   = std::function<void(const NetworkAddress &, SessionId, const ResumeToken &)>;
        using SessionHandler    = std::function<void(ConnectionId, SessionId)>;
        using LifecycleHandler  = std::function<void(NetworkLifecycle)>;

        explicit NetworkHost(const NetworkHostConfig &config = {});
        ~NetworkHost();

        // Backends are owned elsewhere (the registry) and attached for a role. Several roles may be
        // active concurrently.
        bool         AttachBackend(NetworkRole role, INetBackend *backend);
        void         DetachBackend(NetworkRole role);
        INetBackend *GetBackend(NetworkRole role) const;

        void            SetThreadingModel(NetworkThreading model);
        NetworkThreading GetThreadingModel() const { return threading; }

        void     SetClock(std::function<uint64_t()> clock);
        uint64_t Now() const;

        // Server-side token authority. Clients only need the codec to decode HelloAck.
        void SetTokenCodec(const ResumeTokenCodec &codec);
        void SetKeyRing(const ResumeKeyRing &ring);
        const ResumeKeyRing &GetKeyRing() const { return tokenCodec.KeyRing(); }
        void SetServer(bool isServer);
        bool IsServer() const { return server; }

        void RevokeSession(SessionId session, uint64_t expiresAtMs = 0);
        bool IsSessionRevoked(SessionId session, uint64_t nowMs) const;
        std::vector<ConnectionId> GetActiveConnections() const;

        // Single-slot handlers (SetMessageHandler acts as fallback for channels without a registered handler).
        void SetConnectHandler(ConnectHandler handler);
        void SetDisconnectHandler(DisconnectHandler handler);
        void SetMessageHandler(MessageHandler handler);
        void SetErrorHandler(ErrorHandler handler);
        void SetRedirectHandler(RedirectHandler handler);
        void SetSessionHandler(SessionHandler handler);

        // Multiplexed per-channel message routing and multi-observer lifecycle hooks.
        NetResult RegisterChannelHandler(ChannelId channel, MessageHandler handler);
        void      UnregisterChannelHandler(ChannelId channel);

        ObserverToken AddConnectObserver(ConnectHandler handler);
        void          RemoveConnectObserver(ObserverToken token);
        ObserverToken AddDisconnectObserver(DisconnectHandler handler);
        void          RemoveDisconnectObserver(ObserverToken token);
        ObserverToken AddSessionObserver(SessionHandler handler);
        void          RemoveSessionObserver(ObserverToken token);
        ObserverToken AddRedirectObserver(RedirectHandler handler);
        void          RemoveRedirectObserver(ObserverToken token);
        ObserverToken AddLifecycleObserver(LifecycleHandler handler);
        void          RemoveLifecycleObserver(ObserverToken token);

        bool Start();
        void Update();
        void Stop();

        void               DrainToClosed(uint32_t timeoutMs = 0);
        NetworkLifecycle   GetLifecycleState() const { return lifecycle; }

        INetListener *Listen(const NetworkAddress &address, uint32_t maxConnections = 0);
        ConnectionId  Connect(const NetworkAddress &address, const ResumeToken *resume = nullptr);
        NetResult    Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                          DeliveryMode mode = DeliveryMode::ReliableOrdered);
        void         Disconnect(ConnectionId id, DisconnectReason reason = DisconnectReason::LocalClose);
        NetResult    RedirectTo(ConnectionId id, const NetworkAddress &target);

        uint32_t GetMaxUserPayload(NetworkRole role) const;
        uint32_t GetMaxUserPayload(ConnectionId id) const;

        SessionId    GetSession(ConnectionId id) const;
        ConnectionId GetConnection(SessionId session) const;
        bool         BindSession(ConnectionId id, SessionId session);

        // Last resume token assigned by a server (client side), useful for reconnect.
        ResumeToken  GetResumeToken() const { return lastResumeToken; }

        // Lane partitioning (fixed at startup).
        uint32_t GetLaneIndex(ConnectionId id) const;
        uint32_t GetLaneCount() const { return static_cast<uint32_t>(lanes.size()); }

        NetworkHostStats   GetStats() const;
        NetBufferPoolStats GetBufferPoolStats() const { return bufferPool.GetStats(); }

    private:
        struct QueuedEvent {
            NetEventType     type       = NetEventType::Error;
            ConnectionId     connection = INVALID_CONNECTION_ID;
            INetBackend     *backend    = nullptr;
            ChannelId        channel    = 0;
            MessageSequence  sequence   = 0;
            DisconnectReason reason     = DisconnectReason::Unknown;
            NetResult        error      = NetResult::Ok;
            PooledNetBuffer  payload;
        };

        struct RateBucket {
            uint64_t windowStartMs = 0;
            uint32_t packets       = 0;
            uint64_t bytes         = 0;
        };

        // Consolidated per-connection runtime state (single lookup & atomic cleanup).
        struct ConnectionEntry {
            INetBackend *backend         = nullptr;
            uint64_t     connectTimeMs   = 0;
            uint64_t     lastActivityMs  = 0;
            uint64_t     lastHeartbeatMs = 0;
            RateBucket   rate;
        };

        template <typename Fn>
        class ObserverList {
        public:
            struct Entry {
                ObserverToken token = 0;
                Fn            handler;
            };

            ObserverToken Add(ObserverToken &counter, Fn handler)
            {
                if (!handler) {
                    return 0;
                }
                const ObserverToken token = ++counter;
                entries.push_back(Entry{token, std::move(handler)});
                return token;
            }

            void Remove(ObserverToken token)
            {
                entries.erase(std::remove_if(entries.begin(), entries.end(),
                                             [token](const Entry &e) { return e.token == token; }),
                              entries.end());
            }

            template <typename... Args>
            void Notify(const Args &...args) const
            {
                const auto snapshot = entries;
                for (const auto &entry : snapshot) {
                    entry.handler(args...);
                }
            }

        private:
            std::vector<Entry> entries;
        };

        // Synchronous completion rendezvous for Connect/Listen marshaled to an OwnedThread I/O worker.
        struct SyncOp {
            std::mutex              mutex;
            std::condition_variable cv;
            bool                    done             = false;
            ConnectionId            connectionResult = INVALID_CONNECTION_ID;
            INetListener           *listenerResult   = nullptr;
        };

        // Deferred outbound command executed on the owning lane's I/O thread in OwnedThread mode.
        struct Outbound {
            enum class Kind { Send, Close, Connect, Listen } kind = Kind::Send;
            INetBackend            *backend        = nullptr;
            ConnectionId            connection     = INVALID_CONNECTION_ID;
            ChannelId               channel        = 0;
            DeliveryMode            mode           = DeliveryMode::ReliableOrdered;
            DisconnectReason        reason         = DisconnectReason::Unknown;
            PooledNetBuffer         payload;
            NetworkAddress          address;
            uint32_t                maxConnections = 0;
            std::shared_ptr<SyncOp> sync;
        };

        struct BackendEventSink;

        void EnqueueConnected(uint32_t laneIndex, INetBackend *backend, ConnectionId id);
        void EnqueueDisconnected(uint32_t laneIndex, ConnectionId id, DisconnectReason reason);
        void EnqueueMessage(uint32_t laneIndex, ConnectionId id, ChannelId channel, MessageSequence sequence,
                            std::span<const uint8_t> payload);
        void EnqueueError(uint32_t laneIndex, ConnectionId id, NetResult error);

        void PushEvent(uint32_t laneIndex, QueuedEvent &&event);
        void PumpAll(uint32_t waitMs);
        void DrainEvents();
        void HandleOverflow();
        void CleanupConnection(ConnectionId id);
        void RunTimers();
        void ProcessReconnect();

        void HandleControl(ConnectionId id, std::span<const uint8_t> payload);
        void SendControl(ConnectionId id, NetControlType type, std::span<const uint8_t> body);

        void NotifyConnected(ConnectionId id);
        void NotifyDisconnected(ConnectionId id, DisconnectReason reason);
        void NotifySession(ConnectionId id, SessionId session);
        void NotifyRedirect(const NetworkAddress &address, SessionId session, const ResumeToken &token);
        void TransitionLifecycle(NetworkLifecycle next);

        INetBackend *BackendFor(ConnectionId id) const;
        NetworkLane *LaneFor(ConnectionId id);
        uint32_t     LaneIndexFor(ConnectionId id) const;

        bool          NeedsDefer(INetBackend *backend) const;
        void          EnqueueDeferredOutbound(INetBackend *backend, ConnectionId id, Outbound &&command);
        INetListener *DeliverListen(INetBackend *backend, const ListenDesc &desc);
        ConnectionId  DeliverConnect(INetBackend *backend, const ConnectDesc &desc);
        NetResult     DeliverSend(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                  DeliveryMode mode);
        void      DeliverClose(ConnectionId id, DisconnectReason reason);
        void      DeliverCloseOn(INetBackend *backend, ConnectionId id, DisconnectReason reason);
        void      FlushOutbound(uint32_t laneIndex);
        bool      HasPendingOutbound(uint32_t laneIndex) const;

        NetworkHostConfig config;
        NetworkThreading  threading = NetworkThreading::CallerPump;
        bool              server    = false;
        NetworkLifecycle  lifecycle = NetworkLifecycle::Accepting;
        uint64_t          drainDeadlineMs = 0;

        std::function<uint64_t()> clock;
        ResumeTokenCodec          tokenCodec{0};
        uint64_t                  nonceCounter = 0;

        std::array<INetBackend *, static_cast<size_t>(NetworkRole::Count)> backends{};

        std::vector<NetworkLane> lanes;

        ConnectHandler    connectHandler;
        DisconnectHandler disconnectHandler;
        MessageHandler    messageHandler;
        ErrorHandler      errorHandler;
        RedirectHandler   redirectHandler;
        SessionHandler    sessionHandler;

        std::unordered_map<ChannelId, MessageHandler> channelHandlers;
        ObserverToken                                 nextObserverToken = 0;
        ObserverList<ConnectHandler>                  connectObservers;
        ObserverList<DisconnectHandler>               disconnectObservers;
        ObserverList<SessionHandler>                  sessionObservers;
        ObserverList<RedirectHandler>                 redirectObservers;
        ObserverList<LifecycleHandler>                lifecycleObservers;

        // Buffer pool MUST outlive queued events and outbound commands.
        NetBufferPool bufferPool;

        // Per-lane cache-line-isolated inbound event queues avoid cross-lane mutex contention.
        struct alignas(64) LaneInboundQueue {
            mutable std::mutex                                           mutex;
            std::deque<QueuedEvent>                                      events;
            std::unordered_map<ConnectionId, uint32_t, ConnectionIdHash> queuedPerConnection;
            std::vector<ConnectionId>                                    overflowConnections;
        };
        std::vector<std::unique_ptr<LaneInboundQueue>> laneInbounds;
        uint32_t                                       queueCapacity = 1;

        struct alignas(64) LaneOutboundQueue {
            mutable std::mutex   mutex;
            std::deque<Outbound> commands;
        };
        std::vector<std::unique_ptr<LaneOutboundQueue>> laneOutbounds;

        std::vector<std::thread> ioThreads;
        uint32_t                 activeIoWorkers = 0;
        std::atomic<bool>        running{false};

        std::unordered_map<ConnectionId, ConnectionEntry, ConnectionIdHash> connections;
        std::unordered_map<ConnectionId, SessionId, ConnectionIdHash>       connectionSessions;
        std::unordered_map<uint64_t, std::vector<ConnectionId>>             sessionConnections;
        std::unordered_map<ConnectionId, ResumeToken, ConnectionIdHash>     pendingTokens;
        std::unordered_map<uint64_t, uint64_t>                              usedNonces;
        std::unordered_map<uint64_t, uint64_t>                              revokedSessions;
        uint64_t                                                            sessionCounter = 0;

        NetworkAddress lastConnectAddress;
        ResumeToken    lastResumeToken;
        bool           hasConnectTarget      = false;
        uint64_t       nextReconnectAtMs     = 0;
        uint32_t       reconnectBackoffMs    = 0;

        uint64_t              bytesIn           = 0;
        uint64_t              bytesOut          = 0;
        std::atomic<uint64_t> messagesDropped{0};
        uint64_t              reconnectAttempts = 0;
        uint64_t              protocolErrors    = 0;
    };

} // namespace sky::net
