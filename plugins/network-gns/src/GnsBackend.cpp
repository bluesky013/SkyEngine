//
// Created on 2026/12/13.
//

#include <network/gns/GnsBackend.h>

#include <core/environment/Singleton.h>
#include <core/logger/Logger.h>

#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingsockets.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace sky::net {

    namespace {

        constexpr const char *LOG_TAG = "GnsBackend";
        constexpr int         GNS_LANE_COUNT = 2;

        struct PendingStatus {
            HSteamNetConnection             hConn         = k_HSteamNetConnection_Invalid;
            HSteamListenSocket              hListenSocket = k_HSteamListenSocket_Invalid;
            ESteamNetworkingConnectionState newState      = k_ESteamNetworkingConnectionState_None;
            int                             endReason     = 0;
            int                             flags         = 0;
        };

        uint32_t QueryConnectionRttMs(HSteamNetConnection handle)
        {
            if (handle == k_HSteamNetConnection_Invalid) {
                return 0u;
            }
            ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
            if (sockets == nullptr) {
                return 0u;
            }
            SteamNetConnectionRealTimeStatus_t status = {};
            if (sockets->GetConnectionRealTimeStatus(handle, &status, 0, nullptr) != k_EResultOK) {
                return 0u;
            }
            return status.m_nPing > 0 ? static_cast<uint32_t>(status.m_nPing) : 0u;
        }

        bool ToGnsAddress(const NetworkAddress &addr, SteamNetworkingIPAddr &out)
        {
            out.Clear();
            if (addr.host.empty() || addr.host == "::") {
                out.m_port = addr.port;
                return true;
            }
            if (addr.host == "0.0.0.0") {
                out.SetIPv4(0, addr.port);
                return true;
            }
            if (addr.host == "localhost") {
                out.SetIPv4(0x7F000001u, addr.port);
                return true;
            }
            const std::string text = addr.ToString();
            if (out.ParseString(text.c_str())) {
                return true;
            }
            return false;
        }

        NetworkAddress FromGnsAddress(const SteamNetworkingIPAddr &addr)
        {
            char buf[SteamNetworkingIPAddr::k_cchMaxString] = {};
            addr.ToString(buf, sizeof(buf), true);
            return NetworkAddress::Parse(buf);
        }

        DisconnectReason MapEndReason(ESteamNetworkingConnectionState state, int endReason)
        {
            if (endReason == k_ESteamNetConnectionEnd_Remote_Timeout ||
                endReason == k_ESteamNetConnectionEnd_Misc_Timeout) {
                return DisconnectReason::Timeout;
            }
            if (endReason == k_ESteamNetConnectionEnd_Remote_BadCrypt ||
                endReason == k_ESteamNetConnectionEnd_Remote_BadCert ||
                endReason == k_ESteamNetConnectionEnd_Remote_BadProtocolVersion) {
                return DisconnectReason::ProtocolError;
            }
            if (state == k_ESteamNetworkingConnectionState_ClosedByPeer) {
                return DisconnectReason::RemoteClose;
            }
            return DisconnectReason::Unknown;
        }

        int MapSendFlags(DeliveryMode mode, uint16_t &lane)
        {
            switch (mode) {
            case DeliveryMode::ReliableOrdered:
                lane = 0;
                return k_nSteamNetworkingSend_ReliableNoNagle;
            case DeliveryMode::ReliableUnordered:
                lane = 1;
                return k_nSteamNetworkingSend_ReliableNoNagle;
            case DeliveryMode::Unreliable:
            case DeliveryMode::UnreliableSequenced:
                lane = 1;
                return k_nSteamNetworkingSend_UnreliableNoNagle;
            case DeliveryMode::Count:
                break;
            }
            lane = 0;
            return k_nSteamNetworkingSend_ReliableNoNagle;
        }

        NetResult MapSendError(EResult err)
        {
            switch (err) {
            case k_EResultOK:
                return NetResult::Ok;
            case k_EResultNoConnection:
            case k_EResultInvalidState:
                return NetResult::NotConnected;
            case k_EResultLimitExceeded:
                return NetResult::QueueFull;
            case k_EResultInvalidParam:
                return NetResult::PayloadTooLarge;
            default:
                return NetResult::WouldBlock;
            }
        }

    } // namespace

    struct GnsBackend::Impl {
        struct GnsConn final : public INetConnection {
            ConnectionId        id               = INVALID_CONNECTION_ID;
            HSteamNetConnection handle           = k_HSteamNetConnection_Invalid;
            HSteamListenSocket  listenSocket     = k_HSteamListenSocket_Invalid;
            Impl               *owner            = nullptr;
            bool                connectedEmitted = false;
            bool                encrypted        = false;
            bool                lanesConfigured  = false;
            bool                closed           = false;

            ConnectionId GetId() const override { return id; }
            NetResult Send(ChannelId channel, std::span<const uint8_t> payload, DeliveryMode mode) override;
            void Close(DisconnectReason reason) override;
            uint32_t GetRttMs() const override;
        };

        struct GnsListener final : public INetListener {
            HSteamListenSocket handle         = k_HSteamListenSocket_Invalid;
            NetworkAddress     address;
            uint32_t           maxConnections = 64;
            bool               closed         = false;
            Impl              *owner          = nullptr;

            void Broadcast(ChannelId channel, std::span<const uint8_t> payload, DeliveryMode mode) override;
            NetworkAddress GetAddress() const override { return address; }
            void Close() override;
        };

        struct Slot {
            uint32_t                 generation = 0;
            std::unique_ptr<GnsConn> conn;
        };

        GnsBackendConfig       config;
        NetworkBackendCaps     caps;
        bool                   initialized = false;
        HSteamNetPollGroup     pollGroup   = k_HSteamNetPollGroup_Invalid;

        mutable std::mutex     stateMutex;
        std::vector<Slot>      slots;
        std::unordered_map<HSteamNetConnection, ConnectionId> handleToId;
        std::vector<std::unique_ptr<GnsListener>>             listeners;

        std::mutex                statusMutex;
        std::deque<PendingStatus> pendingStatus;

        explicit Impl(const GnsBackendConfig &cfg) : config(cfg)
        {
            caps.reliable                     = true;
            caps.unreliable                   = true;
            caps.ordered                      = true;
            caps.encryption                   = true;
            caps.client                       = true;
            caps.server                       = true;
            caps.peerToPeer                   = false;
            caps.realSendSequence             = true;
            caps.maxChannels                  = 255;
            caps.maxPayload                   = cfg.maxPayload > 0 ? cfg.maxPayload : 1200u;
            caps.threading.supportsCallerPump = true;
            caps.threading.supportsHostThread = true;
            caps.threading.backendOwnsThreads = true;
            caps.threading.threadSafeSend     = true;
            caps.threading.wakeupSupport      = false;
            caps.threading.ioThreadCount      = 1;
        }

        void EnqueueStatus(const PendingStatus &status)
        {
            std::lock_guard<std::mutex> lock(statusMutex);
            pendingStatus.push_back(status);
        }

        GnsConn *FindConnLocked(ConnectionId id) const
        {
            if (!IsValid(id) || id.index == 0u || id.index > slots.size()) {
                return nullptr;
            }
            const Slot &slot = slots[id.index - 1u];
            if (slot.generation != id.generation || slot.conn == nullptr || slot.conn->closed) {
                return nullptr;
            }
            return slot.conn.get();
        }

        ConnectionId AllocateConnLocked(HSteamNetConnection handle, HSteamListenSocket listenSock)
        {
            uint32_t chosenIdx = 0;
            for (uint32_t i = 0; i < static_cast<uint32_t>(slots.size()); ++i) {
                if (slots[i].conn == nullptr) {
                    chosenIdx = i + 1u;
                    break;
                }
            }
            if (chosenIdx == 0u) {
                slots.emplace_back();
                chosenIdx = static_cast<uint32_t>(slots.size());
            }
            Slot &slot = slots[chosenIdx - 1u];
            ++slot.generation;
            if (slot.generation == 0u) {
                ++slot.generation;
            }
            auto conn = std::make_unique<GnsConn>();
            conn->id           = ConnectionId{chosenIdx, slot.generation};
            conn->handle       = handle;
            conn->listenSocket = listenSock;
            conn->owner        = this;
            const ConnectionId id = conn->id;
            slot.conn = std::move(conn);
            handleToId[handle] = id;
            return id;
        }

        void ReleaseConnLocked(ConnectionId id)
        {
            if (!IsValid(id) || id.index == 0u || id.index > slots.size()) {
                return;
            }
            Slot &slot = slots[id.index - 1u];
            if (slot.generation != id.generation || slot.conn == nullptr) {
                return;
            }
            handleToId.erase(slot.conn->handle);
            slot.conn.reset();
        }

        uint32_t CountListenerConnectionsLocked(HSteamListenSocket listenSock) const
        {
            uint32_t count = 0;
            for (const auto &slot : slots) {
                if (slot.conn != nullptr && !slot.conn->closed && slot.conn->listenSocket == listenSock) {
                    ++count;
                }
            }
            return count;
        }

        GnsListener *FindListenerLocked(HSteamListenSocket listenSock) const
        {
            for (const auto &listener : listeners) {
                if (listener != nullptr && listener->handle == listenSock) {
                    return listener.get();
                }
            }
            return nullptr;
        }

        void ConfigureLanes(GnsConn *conn)
        {
            if (conn == nullptr || conn->lanesConfigured || conn->handle == k_HSteamNetConnection_Invalid) {
                return;
            }
            ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
            if (sockets == nullptr) {
                return;
            }
            const int      priorities[GNS_LANE_COUNT] = {0, 1};
            const uint16_t weights[GNS_LANE_COUNT]    = {1, 1};
            if (sockets->ConfigureConnectionLanes(conn->handle, GNS_LANE_COUNT, priorities, weights) == k_EResultOK) {
                conn->lanesConfigured = true;
            }
        }

        void      BuildConfigOptions(std::vector<SteamNetworkingConfigValue_t> &opts) const;
        bool      PrepareEndpoint(const NetworkAddress &addr, SteamNetworkingIPAddr &ipOut,
                                  std::vector<SteamNetworkingConfigValue_t> &optsOut,
                                  ISteamNetworkingSockets *&socketsOut) const;
        void      CloseConnInternal(GnsConn *conn, DisconnectReason reason, bool linger);
        void      CloseConnectionById(ConnectionId id, DisconnectReason reason);
        NetResult SendToHandle(HSteamNetConnection handle, bool lanesConfigured, std::span<const uint8_t> payload,
                               DeliveryMode mode) const;
    };

    // Process-wide cross-DLL singleton for GNS runtime ref-counting and callback dispatch.
    class GnsRuntime final : public sky::Singleton<GnsRuntime> {
        friend class sky::Singleton<GnsRuntime>;

    public:
        bool Acquire()
        {
            std::lock_guard<std::mutex> lock(runtimeMutex);
            if (refCount == 0u) {
                SteamDatagramErrMsg errMsg = {};
                if (!GameNetworkingSockets_Init(nullptr, errMsg)) {
                    LOG_E(LOG_TAG, "GameNetworkingSockets_Init failed: %s", errMsg);
                    return false;
                }
                ISteamNetworkingUtils *utils = SteamNetworkingUtils();
                if (utils != nullptr) {
                    utils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_Unencrypted, 0);
                }
            }
            ++refCount;
            return true;
        }

        void Release()
        {
            std::lock_guard<std::mutex> lock(runtimeMutex);
            if (refCount == 0u) {
                return;
            }
            --refCount;
            if (refCount == 0u) {
                {
                    std::lock_guard<std::mutex> cbLock(callbacksMutex);
                    listenOwners.clear();
                    connOwners.clear();
                }
                GameNetworkingSockets_Kill();
            }
        }

        void RegisterListenOwnerLocked(HSteamListenSocket sock, GnsBackend::Impl *owner)
        {
            if (sock != k_HSteamListenSocket_Invalid) {
                listenOwners[sock] = owner;
            }
        }

        void UnregisterListenOwner(HSteamListenSocket sock)
        {
            std::lock_guard<std::mutex> lock(callbacksMutex);
            listenOwners.erase(sock);
        }

        void RegisterConnOwnerLocked(HSteamNetConnection conn, GnsBackend::Impl *owner)
        {
            if (conn != k_HSteamNetConnection_Invalid) {
                connOwners[conn] = owner;
            }
        }

        void UnregisterConnOwner(HSteamNetConnection conn)
        {
            std::lock_guard<std::mutex> lock(callbacksMutex);
            connOwners.erase(conn);
        }

        void UnregisterAllForOwner(GnsBackend::Impl *owner)
        {
            std::lock_guard<std::mutex> lock(callbacksMutex);
            for (auto it = listenOwners.begin(); it != listenOwners.end();) {
                it = (it->second == owner) ? listenOwners.erase(it) : std::next(it);
            }
            for (auto it = connOwners.begin(); it != connOwners.end();) {
                it = (it->second == owner) ? connOwners.erase(it) : std::next(it);
            }
        }

        void RunCallbacks()
        {
            std::lock_guard<std::mutex> lock(callbacksMutex);
            ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
            if (sockets != nullptr) {
                sockets->RunCallbacks();
            }
        }

        std::mutex &CallbacksMutex() { return callbacksMutex; }

        static void OnStatusChanged(SteamNetConnectionStatusChangedCallback_t *info)
        {
            if (info == nullptr) {
                return;
            }
            auto *rt = Get();
            if (rt == nullptr) {
                return;
            }
            GnsBackend::Impl *owner = nullptr;
            const auto connIt = rt->connOwners.find(info->m_hConn);
            if (connIt != rt->connOwners.end()) {
                owner = connIt->second;
            } else if (info->m_info.m_hListenSocket != k_HSteamListenSocket_Invalid) {
                const auto listenIt = rt->listenOwners.find(info->m_info.m_hListenSocket);
                if (listenIt != rt->listenOwners.end()) {
                    owner = listenIt->second;
                }
            }
            if (owner == nullptr) {
                return;
            }
            PendingStatus pending;
            pending.hConn         = info->m_hConn;
            pending.hListenSocket = info->m_info.m_hListenSocket;
            pending.newState      = info->m_info.m_eState;
            pending.endReason     = info->m_info.m_eEndReason;
            pending.flags         = info->m_info.m_nFlags;
            owner->EnqueueStatus(pending);
        }

    private:
        GnsRuntime()           = default;
        ~GnsRuntime() override = default;

        std::mutex                                                  runtimeMutex;
        uint32_t                                                    refCount = 0;
        std::mutex                                                  callbacksMutex;
        std::unordered_map<HSteamListenSocket, GnsBackend::Impl *>  listenOwners;
        std::unordered_map<HSteamNetConnection, GnsBackend::Impl *> connOwners;
    };

    void GnsBackend::Impl::BuildConfigOptions(std::vector<SteamNetworkingConfigValue_t> &opts) const
    {
        opts.clear();
        opts.reserve(6);

        SteamNetworkingConfigValue_t cb;
        cb.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                  reinterpret_cast<void *>(&GnsRuntime::OnStatusChanged));
        opts.push_back(cb);

        // Always enforce transport encryption (X25519 + AES-256-GCM).
        SteamNetworkingConfigValue_t enc;
        enc.SetInt32(k_ESteamNetworkingConfig_Unencrypted, 0);
        opts.push_back(enc);

        SteamNetworkingConfigValue_t nagle;
        nagle.SetInt32(k_ESteamNetworkingConfig_NagleTime, config.nagleTimeUs);
        opts.push_back(nagle);

        SteamNetworkingConfigValue_t sendBuf;
        sendBuf.SetInt32(k_ESteamNetworkingConfig_SendBufferSize, static_cast<int32_t>(config.sendBufferSize));
        opts.push_back(sendBuf);

        SteamNetworkingConfigValue_t timeout;
        timeout.SetInt32(k_ESteamNetworkingConfig_TimeoutConnected, static_cast<int32_t>(config.connectionTimeoutMs));
        opts.push_back(timeout);

        if (config.allowWithoutAuth) {
            SteamNetworkingConfigValue_t noAuth;
            noAuth.SetInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
            opts.push_back(noAuth);
        }
        if (config.sendRateMinBytesPerSec > 0u) {
            SteamNetworkingConfigValue_t rateMin;
            rateMin.SetInt32(k_ESteamNetworkingConfig_SendRateMin, static_cast<int32_t>(config.sendRateMinBytesPerSec));
            opts.push_back(rateMin);
        }
        if (config.sendRateMaxBytesPerSec > 0u) {
            SteamNetworkingConfigValue_t rateMax;
            rateMax.SetInt32(k_ESteamNetworkingConfig_SendRateMax, static_cast<int32_t>(config.sendRateMaxBytesPerSec));
            opts.push_back(rateMax);
        }
        if (config.mtuPacketSize > 0u) {
            SteamNetworkingConfigValue_t mtu;
            mtu.SetInt32(k_ESteamNetworkingConfig_MTU_PacketSize, static_cast<int32_t>(config.mtuPacketSize));
            opts.push_back(mtu);
        }
        if (config.enableSymmetricMode) {
            SteamNetworkingConfigValue_t sym;
            sym.SetInt32(k_ESteamNetworkingConfig_SymmetricConnect, 1);
            opts.push_back(sym);
        }
        if (!config.stunServers.empty()) {
            SteamNetworkingConfigValue_t stun;
            stun.SetString(k_ESteamNetworkingConfig_P2P_STUN_ServerList, config.stunServers.c_str());
            opts.push_back(stun);
        }
    }

    bool GnsBackend::Impl::PrepareEndpoint(const NetworkAddress &addr, SteamNetworkingIPAddr &ipOut,
                                           std::vector<SteamNetworkingConfigValue_t> &optsOut,
                                           ISteamNetworkingSockets *&socketsOut) const
    {
        if (!initialized) {
            return false;
        }
        socketsOut = SteamNetworkingSockets();
        if (socketsOut == nullptr || !ToGnsAddress(addr, ipOut)) {
            return false;
        }
        BuildConfigOptions(optsOut);
        return true;
    }

    void GnsBackend::Impl::CloseConnectionById(ConnectionId id, DisconnectReason reason)
    {
        const bool linger = (reason == DisconnectReason::LocalClose || reason == DisconnectReason::Redirect);
        std::lock_guard<std::mutex> lock(stateMutex);
        GnsConn *conn = FindConnLocked(id);
        if (conn == nullptr) {
            return;
        }
        CloseConnInternal(conn, reason, linger);
        ReleaseConnLocked(id);
    }

    void GnsBackend::Impl::CloseConnInternal(GnsConn *conn, DisconnectReason reason, bool linger)
    {
        if (conn == nullptr || conn->closed) {
            return;
        }
        conn->closed = true;
        const HSteamNetConnection hConn = conn->handle;
        if (hConn != k_HSteamNetConnection_Invalid) {
            ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
            if (sockets != nullptr) {
                const int code = k_ESteamNetConnectionEnd_App_Min + static_cast<int>(reason);
                sockets->CloseConnection(hConn, code, "closed", linger);
            }
            GnsRuntime::Get()->UnregisterConnOwner(hConn);
        }
    }

    NetResult GnsBackend::Impl::SendToHandle(HSteamNetConnection handle, bool lanesConfigured,
                                             std::span<const uint8_t> payload, DeliveryMode mode) const
    {
        if (handle == k_HSteamNetConnection_Invalid) {
            return NetResult::NotConnected;
        }
        if (payload.size() > caps.maxPayload) {
            return NetResult::PayloadTooLarge;
        }
        ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
        ISteamNetworkingUtils   *utils   = SteamNetworkingUtils();
        if (sockets == nullptr || utils == nullptr) {
            return NetResult::Closed;
        }
        uint16_t  lane  = 0;
        const int flags = MapSendFlags(mode, lane);

        if (payload.empty()) {
            const EResult res = sockets->SendMessageToConnection(handle, "", 0u, flags, nullptr);
            return MapSendError(res);
        }

        SteamNetworkingMessage_t *msg = utils->AllocateMessage(static_cast<int>(payload.size()));
        if (msg == nullptr) {
            return NetResult::QueueFull;
        }
        std::memcpy(msg->m_pData, payload.data(), payload.size());
        msg->m_conn    = handle;
        msg->m_nFlags  = flags;
        msg->m_idxLane = lanesConfigured ? lane : 0u;

        int64 outResult = 0;
        sockets->SendMessages(1, &msg, &outResult, true);
        if (outResult > 0) {
            return NetResult::Ok;
        }
        return MapSendError(static_cast<EResult>(-outResult));
    }

    NetResult GnsBackend::Impl::GnsConn::Send(ChannelId /*channel*/, std::span<const uint8_t> payload,
                                              DeliveryMode mode)
    {
        if (owner == nullptr || closed) {
            return NetResult::NotConnected;
        }
        return owner->SendToHandle(handle, lanesConfigured, payload, mode);
    }

    void GnsBackend::Impl::GnsConn::Close(DisconnectReason reason)
    {
        if (owner != nullptr) {
            owner->CloseConnectionById(id, reason);
        }
    }

    uint32_t GnsBackend::Impl::GnsConn::GetRttMs() const
    {
        return closed ? 0u : QueryConnectionRttMs(handle);
    }

    void GnsBackend::Impl::GnsListener::Broadcast(ChannelId channel, std::span<const uint8_t> payload,
                                                  DeliveryMode mode)
    {
        if (owner == nullptr || closed) {
            return;
        }
        std::lock_guard<std::mutex> lock(owner->stateMutex);
        for (const auto &slot : owner->slots) {
            if (slot.conn != nullptr && !slot.conn->closed && slot.conn->listenSocket == handle) {
                slot.conn->Send(channel, payload, mode);
            }
        }
    }

    void GnsBackend::Impl::GnsListener::Close()
    {
        if (owner == nullptr || closed) {
            return;
        }
        closed = true;
        if (handle != k_HSteamListenSocket_Invalid) {
            GnsRuntime::Get()->UnregisterListenOwner(handle);
            ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
            if (sockets != nullptr) {
                sockets->CloseListenSocket(handle);
            }
            handle = k_HSteamListenSocket_Invalid;
        }
    }

    GnsBackend::GnsBackend(const GnsBackendConfig &config) : impl(std::make_unique<Impl>(config)) {}

    GnsBackend::~GnsBackend()
    {
        Shutdown();
    }

    const NetworkBackendCaps &GnsBackend::GetCaps() const
    {
        return impl->caps;
    }

    bool GnsBackend::Init()
    {
        if (impl->initialized) {
            return true;
        }
        if (!GnsRuntime::Get()->Acquire()) {
            return false;
        }
        ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
        if (sockets == nullptr) {
            GnsRuntime::Get()->Release();
            return false;
        }
        impl->pollGroup = sockets->CreatePollGroup();
        if (impl->pollGroup == k_HSteamNetPollGroup_Invalid) {
            GnsRuntime::Get()->Release();
            return false;
        }
        impl->initialized = true;
        return true;
    }

    void GnsBackend::Shutdown()
    {
        if (!impl->initialized) {
            return;
        }
        GnsRuntime::Get()->UnregisterAllForOwner(impl.get());
        ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
        {
            std::lock_guard<std::mutex> lock(impl->stateMutex);
            for (auto &slot : impl->slots) {
                if (slot.conn != nullptr && !slot.conn->closed && slot.conn->handle != k_HSteamNetConnection_Invalid) {
                    if (sockets != nullptr) {
                        sockets->CloseConnection(slot.conn->handle, k_ESteamNetConnectionEnd_App_Generic, "shutdown",
                                                 false);
                    }
                    slot.conn->closed = true;
                }
                slot.conn.reset();
            }
            impl->handleToId.clear();
            for (auto &listener : impl->listeners) {
                if (listener != nullptr && !listener->closed && listener->handle != k_HSteamListenSocket_Invalid) {
                    if (sockets != nullptr) {
                        sockets->CloseListenSocket(listener->handle);
                    }
                    listener->handle = k_HSteamListenSocket_Invalid;
                    listener->closed = true;
                }
            }
            impl->listeners.clear();
        }
        {
            std::lock_guard<std::mutex> lock(impl->statusMutex);
            impl->pendingStatus.clear();
        }
        if (impl->pollGroup != k_HSteamNetPollGroup_Invalid && sockets != nullptr) {
            sockets->DestroyPollGroup(impl->pollGroup);
            impl->pollGroup = k_HSteamNetPollGroup_Invalid;
        }
        impl->initialized = false;
        GnsRuntime::Get()->Release();
    }

    INetListener *GnsBackend::Listen(const ListenDesc &desc)
    {
        ISteamNetworkingSockets *sockets = nullptr;
        SteamNetworkingIPAddr    ipAddr;
        std::vector<SteamNetworkingConfigValue_t> opts;
        if (!impl->PrepareEndpoint(desc.address, ipAddr, opts, sockets)) {
            return nullptr;
        }

        HSteamListenSocket hListen = k_HSteamListenSocket_Invalid;
        {
            std::lock_guard<std::mutex> cbLock(GnsRuntime::Get()->CallbacksMutex());
            hListen = sockets->CreateListenSocketIP(ipAddr, static_cast<int>(opts.size()), opts.data());
            if (hListen == k_HSteamListenSocket_Invalid) {
                LOG_E(LOG_TAG, "CreateListenSocketIP failed for %s", desc.address.ToString().c_str());
                return nullptr;
            }
            GnsRuntime::Get()->RegisterListenOwnerLocked(hListen, impl.get());
        }

        auto listener = std::make_unique<Impl::GnsListener>();
        listener->handle         = hListen;
        listener->maxConnections = desc.maxConnections > 0u ? desc.maxConnections : 64u;
        listener->owner          = impl.get();

        SteamNetworkingIPAddr boundAddr;
        if (sockets->GetListenSocketAddress(hListen, &boundAddr)) {
            listener->address = FromGnsAddress(boundAddr);
        } else {
            listener->address = desc.address;
        }

        std::lock_guard<std::mutex> lock(impl->stateMutex);
        INetListener *raw = listener.get();
        impl->listeners.push_back(std::move(listener));
        return raw;
    }

    ConnectionId GnsBackend::Connect(const ConnectDesc &desc)
    {
        ISteamNetworkingSockets *sockets = nullptr;
        SteamNetworkingIPAddr    ipAddr;
        std::vector<SteamNetworkingConfigValue_t> opts;
        if (!impl->PrepareEndpoint(desc.address, ipAddr, opts, sockets)) {
            return INVALID_CONNECTION_ID;
        }

        HSteamNetConnection hConn = k_HSteamNetConnection_Invalid;
        {
            std::lock_guard<std::mutex> cbLock(GnsRuntime::Get()->CallbacksMutex());
            hConn = sockets->ConnectByIPAddress(ipAddr, static_cast<int>(opts.size()), opts.data());
            if (hConn == k_HSteamNetConnection_Invalid) {
                LOG_E(LOG_TAG, "ConnectByIPAddress failed for %s", desc.address.ToString().c_str());
                return INVALID_CONNECTION_ID;
            }
            sockets->SetConnectionPollGroup(hConn, impl->pollGroup);
            GnsRuntime::Get()->RegisterConnOwnerLocked(hConn, impl.get());
        }

        std::lock_guard<std::mutex> lock(impl->stateMutex);
        return impl->AllocateConnLocked(hConn, k_HSteamListenSocket_Invalid);
    }

    uint32_t GnsBackend::Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        if (!impl->initialized || maxEvents == 0u) {
            return 0;
        }
        ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
        if (sockets == nullptr) {
            return 0;
        }

        GnsRuntime::Get()->RunCallbacks();

        uint32_t delivered = 0;

        // 1. Drain connection state transitions queued for this backend.
        std::deque<PendingStatus> statuses;
        {
            std::lock_guard<std::mutex> lock(impl->statusMutex);
            statuses.swap(impl->pendingStatus);
        }

        for (auto it = statuses.begin(); it != statuses.end(); ++it) {
            if (delivered >= maxEvents) {
                std::lock_guard<std::mutex> lock(impl->statusMutex);
                impl->pendingStatus.insert(impl->pendingStatus.begin(), it, statuses.end());
                break;
            }
            const PendingStatus &st = *it;
            if (st.newState == k_ESteamNetworkingConnectionState_Connecting &&
                st.hListenSocket != k_HSteamListenSocket_Invalid) {
                bool acceptAllowed = false;
                {
                    std::lock_guard<std::mutex> lock(impl->stateMutex);
                    const Impl::GnsListener *listener = impl->FindListenerLocked(st.hListenSocket);
                    if (listener != nullptr && !listener->closed) {
                        acceptAllowed = impl->CountListenerConnectionsLocked(st.hListenSocket) < listener->maxConnections;
                    }
                }
                if (!acceptAllowed) {
                    sockets->CloseConnection(st.hConn, k_ESteamNetConnectionEnd_App_Generic, "max connections", false);
                    continue;
                }
                if (sockets->AcceptConnection(st.hConn) != k_EResultOK) {
                    sockets->CloseConnection(st.hConn, 0, nullptr, false);
                    continue;
                }
                if (!sockets->SetConnectionPollGroup(st.hConn, impl->pollGroup)) {
                    sockets->CloseConnection(st.hConn, 0, nullptr, false);
                    continue;
                }
                {
                    std::lock_guard<std::mutex> cbLock(GnsRuntime::Get()->CallbacksMutex());
                    GnsRuntime::Get()->RegisterConnOwnerLocked(st.hConn, impl.get());
                }
                std::lock_guard<std::mutex> lock(impl->stateMutex);
                const ConnectionId id = impl->AllocateConnLocked(st.hConn, st.hListenSocket);
                impl->ConfigureLanes(impl->FindConnLocked(id));
                continue;
            }

            if (st.newState == k_ESteamNetworkingConnectionState_Connected) {
                ConnectionId notifyId   = INVALID_CONNECTION_ID;
                bool         unencrypted = (st.flags & k_nSteamNetworkConnectionInfoFlags_Unencrypted) != 0;
                {
                    std::lock_guard<std::mutex> lock(impl->stateMutex);
                    const auto idIt = impl->handleToId.find(st.hConn);
                    if (idIt == impl->handleToId.end()) {
                        continue;
                    }
                    Impl::GnsConn *conn = impl->FindConnLocked(idIt->second);
                    if (conn == nullptr) {
                        continue;
                    }
                    if (unencrypted) {
                        impl->CloseConnInternal(conn, DisconnectReason::ProtocolError, false);
                        impl->ReleaseConnLocked(idIt->second);
                        notifyId = idIt->second;
                    } else if (!conn->connectedEmitted) {
                        conn->connectedEmitted = true;
                        conn->encrypted        = true;
                        impl->ConfigureLanes(conn);
                        notifyId = conn->id;
                    }
                }
                if (IsValid(notifyId)) {
                    if (unencrypted) {
                        sink.OnError(notifyId, NetResult::NotAccepting);
                    } else {
                        sink.OnConnected(notifyId);
                    }
                    ++delivered;
                }
                continue;
            }

            if (st.newState == k_ESteamNetworkingConnectionState_ClosedByPeer ||
                st.newState == k_ESteamNetworkingConnectionState_ProblemDetectedLocally) {
                ConnectionId     notifyId         = INVALID_CONNECTION_ID;
                bool             connectedBefore  = false;
                const DisconnectReason reason = MapEndReason(st.newState, st.endReason);
                {
                    std::lock_guard<std::mutex> lock(impl->stateMutex);
                    const auto idIt = impl->handleToId.find(st.hConn);
                    if (idIt != impl->handleToId.end()) {
                        Impl::GnsConn *conn = impl->FindConnLocked(idIt->second);
                        if (conn != nullptr) {
                            notifyId        = conn->id;
                            connectedBefore = conn->connectedEmitted;
                            conn->closed    = true;
                        }
                        impl->ReleaseConnLocked(idIt->second);
                    }
                }
                GnsRuntime::Get()->UnregisterConnOwner(st.hConn);
                sockets->CloseConnection(st.hConn, 0, nullptr, false);
                if (IsValid(notifyId)) {
                    if (connectedBefore) {
                        sink.OnDisconnected(notifyId, reason);
                    } else {
                        sink.OnError(notifyId, NetResult::NotConnected);
                    }
                    ++delivered;
                }
                continue;
            }
        }

        // 2. Drain inbound messages on this backend's poll group.
        constexpr uint32_t BATCH_SIZE = 32;
        std::array<SteamNetworkingMessage_t *, BATCH_SIZE> msgs{};
        while (delivered < maxEvents) {
            const int want = static_cast<int>(std::min<uint32_t>(BATCH_SIZE, maxEvents - delivered));
            const int got  = sockets->ReceiveMessagesOnPollGroup(impl->pollGroup, msgs.data(), want);
            if (got <= 0) {
                break;
            }
            for (int i = 0; i < got; ++i) {
                SteamNetworkingMessage_t *msg = msgs[static_cast<size_t>(i)];
                if (msg == nullptr) {
                    continue;
                }
                ConnectionId id = INVALID_CONNECTION_ID;
                {
                    std::lock_guard<std::mutex> lock(impl->stateMutex);
                    const auto idIt = impl->handleToId.find(msg->m_conn);
                    if (idIt != impl->handleToId.end() && impl->FindConnLocked(idIt->second) != nullptr) {
                        id = idIt->second;
                    }
                }
                if (IsValid(id)) {
                    const auto *bytes = static_cast<const uint8_t *>(msg->m_pData);
                    const size_t len  = msg->m_cbSize > 0 ? static_cast<size_t>(msg->m_cbSize) : 0u;
                    const auto   seq  = static_cast<MessageSequence>(msg->m_nMessageNumber);
                    sink.OnMessage(id, 0, seq, std::span<const uint8_t>(bytes, len));
                    ++delivered;
                }
                msg->Release();
            }
        }

        if (delivered == 0u && waitMs > 0u) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(waitMs, 5u)));
        }
        return delivered;
    }

    INetConnection *GnsBackend::GetConnection(ConnectionId id)
    {
        std::lock_guard<std::mutex> lock(impl->stateMutex);
        return impl->FindConnLocked(id);
    }

    NetResult GnsBackend::SendById(ConnectionId id, ChannelId /*channel*/, std::span<const uint8_t> payload,
                                   DeliveryMode mode)
    {
        HSteamNetConnection hConn           = k_HSteamNetConnection_Invalid;
        bool                lanesConfigured = false;
        {
            std::lock_guard<std::mutex> lock(impl->stateMutex);
            const Impl::GnsConn *conn = impl->FindConnLocked(id);
            if (conn == nullptr) {
                return NetResult::NotConnected;
            }
            hConn           = conn->handle;
            lanesConfigured = conn->lanesConfigured;
        }
        return impl->SendToHandle(hConn, lanesConfigured, payload, mode);
    }

    void GnsBackend::CloseById(ConnectionId id, DisconnectReason reason)
    {
        impl->CloseConnectionById(id, reason);
    }

    uint32_t GnsBackend::GetConnectionRttMs(ConnectionId id)
    {
        HSteamNetConnection hConn = k_HSteamNetConnection_Invalid;
        {
            std::lock_guard<std::mutex> lock(impl->stateMutex);
            const Impl::GnsConn *conn = impl->FindConnLocked(id);
            if (conn == nullptr) {
                return 0u;
            }
            hConn = conn->handle;
        }
        return QueryConnectionRttMs(hConn);
    }

    bool GnsBackend::IsConnectionEncrypted(ConnectionId id) const
    {
        HSteamNetConnection hConn = k_HSteamNetConnection_Invalid;
        {
            std::lock_guard<std::mutex> lock(impl->stateMutex);
            const Impl::GnsConn *conn = impl->FindConnLocked(id);
            if (conn == nullptr || !conn->encrypted) {
                return false;
            }
            hConn = conn->handle;
        }
        ISteamNetworkingSockets *sockets = SteamNetworkingSockets();
        if (sockets == nullptr || hConn == k_HSteamNetConnection_Invalid) {
            return false;
        }
        SteamNetConnectionInfo_t info = {};
        if (!sockets->GetConnectionInfo(hConn, &info)) {
            return false;
        }
        return (info.m_nFlags & k_nSteamNetworkConnectionInfoFlags_Unencrypted) == 0;
    }

} // namespace sky::net
