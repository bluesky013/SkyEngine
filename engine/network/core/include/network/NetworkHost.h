//
// Created on 2026/09/25.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/ITransport.h>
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
#include <unordered_set>
#include <vector>

namespace sky::net {

    // Host frame header (logicalChannel u8 + frameFlags u8) decouples logical channels from transport framing.
    inline constexpr uint32_t HOST_FRAME_HEADER_SIZE = 2;

    enum class NetControlType : uint8_t {
        Hello     = 1,
        HelloAck  = 2,
        Redirect  = 3,
        Heartbeat = 4,
        Count
    };

    // Host-agnostic network driver: manages transport instances, session handshake, framing, and timers.
    class NetworkHost final {
    public:
        using ObserverToken     = sky::net::ObserverToken;
        using ConnectHandler    = std::function<void(ConnectionId)>;
        using DisconnectHandler = std::function<void(ConnectionId, DisconnectReason)>;
        using MessageHandler    = std::function<void(ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t>)>;
        using ErrorHandler      = std::function<void(ConnectionId, NetResult)>;
        using RedirectHandler   = std::function<void(const NetworkAddress &, SessionId, const ResumeToken &)>;
        using SessionHandler    = std::function<void(ConnectionId, SessionId)>;
        using LifecycleHandler  = std::function<void(NetworkLifecycle)>;

        explicit NetworkHost(const NetworkHostConfig &config = {});
        ~NetworkHost();

        NetworkHost(const NetworkHost &)            = delete;
        NetworkHost &operator=(const NetworkHost &) = delete;

        bool        AttachTransport(NetworkRole role, ITransport *transport);
        bool        AttachOwnedTransport(NetworkRole role, TransportPtr transport);
        ITransport *GetTransport(NetworkRole role) const;

        void SetThreadingModel(NetworkThreading model);

        void     SetClock(std::function<uint64_t()> clock);
        uint64_t Now() const;

        void                 SetTokenCodec(const ResumeTokenCodec &codec);
        bool                 SetKeyRing(const ResumeKeyRing &ring);
        const ResumeKeyRing &GetKeyRing() const { return tokenCodec.KeyRing(); }
        void                 SetServer(bool isServer);
        bool                 IsServer() const { return server; }

        void                      RevokeSession(SessionId session, uint64_t expiresAtMs = 0);
        bool                      IsSessionRevoked(SessionId session, uint64_t nowMs) const;
        std::vector<ConnectionId> GetActiveConnections() const;
        bool                      IsAuthenticated(ConnectionId id) const;

        void SetConnectHandler(ConnectHandler handler);
        void SetDisconnectHandler(DisconnectHandler handler);
        void SetMessageHandler(MessageHandler handler);
        void SetErrorHandler(ErrorHandler handler);
        void SetRedirectHandler(RedirectHandler handler);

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

        void             DrainToClosed(uint32_t timeoutMs = 0);
        NetworkLifecycle GetLifecycleState() const { return lifecycle.load(std::memory_order_acquire); }

        bool           Listen(const NetworkAddress &address, uint32_t maxConnections = 0,
                              NetworkAddress *boundAddressOut = nullptr);
        void           StopListen();
        bool           IsListening() const;
        NetworkAddress GetListenAddress() const;

        ConnectionId Connect(const NetworkAddress &address, const ResumeToken *resume = nullptr);
        NetResult    Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                          DeliveryMode mode = DeliveryMode::ReliableOrdered);
        void         Disconnect(ConnectionId id, DisconnectReason reason = DisconnectReason::LocalClose);
        NetResult    RedirectTo(ConnectionId id, const NetworkAddress &target);

        uint32_t GetMaxUserPayload(NetworkRole role) const;
        uint32_t GetMaxUserPayload(ConnectionId id) const;

        SessionId    GetSession(ConnectionId id) const;
        ConnectionId GetConnection(SessionId session) const;
        bool         BindSession(ConnectionId id, SessionId session);

        ResumeToken GetResumeToken() const { return lastResumeToken; }

        uint32_t GetLaneIndex(ConnectionId id) const;
        uint32_t GetLaneCount() const { return static_cast<uint32_t>(lanes.size()); }

        NetworkHostStats GetStats() const;

    private:
        struct QueuedEvent {
            NetEventType     type       = NetEventType::Error;
            ConnectionId     connection = INVALID_CONNECTION_ID;
            ITransport      *transport  = nullptr;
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

        struct ConnectionEntry {
            ITransport *transport       = nullptr;
            uint64_t    connectTimeMs   = 0;
            uint64_t    lastActivityMs  = 0;
            uint64_t    lastHeartbeatMs = 0;
            bool        outbound        = false;
            bool        authenticated   = false;
            RateBucket  rate;
        };

        struct PendingConnect {
            ITransport *transport    = nullptr;
            uint64_t    startedAtMs  = 0;
            ResumeToken resumeToken;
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

        struct SyncOp {
            std::mutex              mutex;
            std::condition_variable cv;
            bool                    done             = false;
            bool                    listenResult     = false;
            NetworkAddress          boundAddress;
            ConnectionId            connectionResult = INVALID_CONNECTION_ID;
        };

        struct Outbound {
            enum class Kind : uint8_t { Send = 0, Close, Connect, Listen, StopListen, Count } kind = Kind::Send;
            ITransport             *transport      = nullptr;
            ConnectionId            connection     = INVALID_CONNECTION_ID;
            ChannelId               channel        = 0;
            DeliveryMode            mode           = DeliveryMode::ReliableOrdered;
            DisconnectReason        reason         = DisconnectReason::Unknown;
            PooledNetBuffer         payload;
            NetworkAddress          address;
            uint32_t                maxConnections = 0;
            std::shared_ptr<SyncOp> sync;
        };

        struct TransportEventSink;

        void EnqueueConnected(uint32_t laneIndex, ITransport *transport, ConnectionId id);
        void EnqueueDisconnected(uint32_t laneIndex, ConnectionId id, DisconnectReason reason);
        void EnqueueMessage(uint32_t laneIndex, ConnectionId id, ChannelId channel, MessageSequence sequence,
                            std::span<const uint8_t> payload);
        void EnqueueError(uint32_t laneIndex, ConnectionId id, NetResult error);

        void PushLifecycleEvent(uint32_t laneIndex, QueuedEvent &&event);
        void PushMessageEvent(uint32_t laneIndex, QueuedEvent &&event);
        void PumpAll(uint32_t waitMs);
        void DrainEvents();
        void HandleOverflow();
        void CleanupConnection(ConnectionId id);
        void ScheduleAutoReconnect(uint64_t now);
        void RunTimers();
        void ProcessReconnect();
        void RefreshStatsSnapshot();

        void      HandleControl(ConnectionId id, std::span<const uint8_t> payload);
        NetResult SendControl(ConnectionId id, NetControlType type, std::span<const uint8_t> body);
        uint64_t  NextNonce();
        SessionId AllocateSessionId();

        void NotifyConnected(ConnectionId id);
        void NotifyDisconnected(ConnectionId id, DisconnectReason reason);
        void NotifySession(ConnectionId id, SessionId session);
        void NotifyRedirect(const NetworkAddress &address, SessionId session, const ResumeToken &token);
        void NotifyError(ConnectionId id, NetResult error);
        void TransitionLifecycle(NetworkLifecycle next);

        ITransport  *TransportFor(ConnectionId id) const;
        NetworkLane *LaneFor(ConnectionId id);
        uint32_t     LaneIndexFor(ConnectionId id) const;

        bool         NeedsDefer(ITransport *transport) const;
        NetResult    EnqueueDeferredOutbound(ITransport *transport, ConnectionId id, Outbound &&command);
        bool         DeliverListen(ITransport *transport, const ListenDesc &desc, NetworkAddress *boundAddressOut);
        void         DeliverStopListen(ITransport *transport);
        ConnectionId DeliverConnect(ITransport *transport, const ConnectDesc &desc);
        NetResult    DeliverSend(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                 DeliveryMode mode);
        void         DeliverCloseOn(ITransport *transport, ConnectionId id, DisconnectReason reason);
        void         FlushOutbound(uint32_t laneIndex);
        bool         HasPendingOutbound(uint32_t laneIndex) const;

        NetworkHostConfig              config;
        NetworkThreading               threading     = NetworkThreading::CallerPump;
        bool                           server        = false;
        std::atomic<NetworkLifecycle>  lifecycle{NetworkLifecycle::Accepting};
        uint64_t                       drainDeadlineMs = 0;

        std::function<uint64_t()> clock;
        ResumeTokenCodec          tokenCodec;
        uint32_t                  hostInstanceId = 1;
        uint32_t                  nonceCounter   = 0;

        mutable std::mutex                                              transportMutex;
        std::array<ITransport *, static_cast<size_t>(NetworkRole::Count)> transports{};
        std::array<TransportPtr, static_cast<size_t>(NetworkRole::Count)> ownedTransports;

        std::vector<NetworkLane> lanes;

        ConnectHandler    connectHandler;
        DisconnectHandler disconnectHandler;
        MessageHandler    messageHandler;
        ErrorHandler      errorHandler;
        RedirectHandler   redirectHandler;

        std::unordered_map<ChannelId, MessageHandler> channelHandlers;
        ObserverToken                                 nextObserverToken = 0;
        ObserverList<ConnectHandler>                  connectObservers;
        ObserverList<DisconnectHandler>               disconnectObservers;
        ObserverList<SessionHandler>                  sessionObservers;
        ObserverList<RedirectHandler>                 redirectObservers;
        ObserverList<LifecycleHandler>                lifecycleObservers;

        // Buffer pool MUST outlive queued events and outbound commands.
        NetBufferPool bufferPool;

        struct alignas(64) LaneInboundQueue {
            mutable std::mutex                                           mutex;
            std::deque<QueuedEvent>                                      events;
            uint32_t                                                     messageCount = 0;
            std::unordered_map<ConnectionId, uint32_t, ConnectionIdHash> queuedPerConnection;
            std::unordered_set<ConnectionId, ConnectionIdHash>           overflowConnections;
        };
        std::vector<std::unique_ptr<LaneInboundQueue>> laneInbounds;
        uint32_t                                       perLaneQueueCapacity = 1;

        struct alignas(64) LaneOutboundQueue {
            mutable std::mutex   mutex;
            bool                 accepting = false;
            std::deque<Outbound> commands;
        };
        std::vector<std::unique_ptr<LaneOutboundQueue>> laneOutbounds;

        std::vector<std::thread> ioThreads;
        uint32_t                 activeIoWorkers = 0;
        std::atomic<bool>        running{false};

        std::unordered_map<ConnectionId, ConnectionEntry, ConnectionIdHash> connections;
        std::unordered_map<ConnectionId, SessionId, ConnectionIdHash>       connectionSessions;
        std::unordered_map<uint64_t, std::vector<ConnectionId>>             sessionConnections;
        std::unordered_map<ConnectionId, PendingConnect, ConnectionIdHash>  pendingConnects;
        std::unordered_map<uint64_t, uint64_t>                              usedNonces;
        std::unordered_map<uint64_t, uint64_t>                              revokedSessions;
        uint64_t                                                            sessionCounter = 0;

        NetworkAddress lastConnectAddress;
        ResumeToken    lastResumeToken;
        bool           hasConnectTarget   = false;
        uint64_t       nextReconnectAtMs  = 0;
        uint32_t       reconnectBackoffMs = 0;

        uint64_t              bytesIn           = 0;
        uint64_t              bytesOut          = 0;
        std::atomic<uint64_t> messagesDropped{0};
        uint64_t              reconnectAttempts = 0;
        uint64_t              protocolErrors    = 0;

        mutable std::mutex statsMutex;
        NetworkHostStats   cachedStats;
    };

} // namespace sky::net
