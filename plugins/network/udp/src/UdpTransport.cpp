//
// Created on 2026/09/25.
//

#include <network/udp/UdpTransport.h>

#include <network/TransportRegistry.h>

#include <core/environment/Singleton.h>

#include <enet.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace sky::net {

    namespace detail {

        // Cross-DLL refcounted ENet lifecycle guard preventing unbalanced enet_deinitialize / WSACleanup.
        class EnetRuntime final : public Singleton<EnetRuntime> {
        public:
            bool Acquire()
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (refCount == 0u) {
                    if (enet_initialize() != 0) {
                        return false;
                    }
                }
                ++refCount;
                return true;
            }

            void Release()
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (refCount == 0u) {
                    return;
                }
                --refCount;
                if (refCount == 0u) {
                    enet_deinitialize();
                }
            }

        private:
            friend class Singleton<EnetRuntime>;
            EnetRuntime() = default;

            std::mutex mutex;
            uint32_t   refCount = 0;
        };

    } // namespace detail

    namespace {

        constexpr uint32_t CHANNEL_COUNT           = 4;
        constexpr uint32_t DEFAULT_MAX_CONNECTIONS = 64;
        constexpr uint32_t CLIENT_MAX_PEERS        = 8;
        constexpr uint32_t DEFAULT_MAX_PAYLOAD     = 1024;

        struct EnetSendMode {
            enet_uint8  channel = 0;
            enet_uint32 flags   = 0;
        };

        // Channel 1 separates ReliableUnordered from channel 0 to avoid head-of-line blocking.
        EnetSendMode MapMode(DeliveryMode mode)
        {
            switch (mode) {
            case DeliveryMode::ReliableOrdered:     return {0, ENET_PACKET_FLAG_RELIABLE};
            case DeliveryMode::ReliableUnordered:   return {1, ENET_PACKET_FLAG_RELIABLE};
            case DeliveryMode::UnreliableSequenced: return {2, 0};
            case DeliveryMode::Unreliable:          return {3, ENET_PACKET_FLAG_UNSEQUENCED};
            case DeliveryMode::Count:               break;
            }
            return {0, ENET_PACKET_FLAG_RELIABLE};
        }

        DisconnectReason MapDisconnectData(enet_uint32 data)
        {
            if (data == 0u) {
                return DisconnectReason::RemoteClose;
            }
            if (data < static_cast<enet_uint32>(DisconnectReason::Count)) {
                const auto reason = static_cast<DisconnectReason>(data);
                if (reason == DisconnectReason::LocalClose) {
                    return DisconnectReason::RemoteClose;
                }
                return reason;
            }
            return DisconnectReason::ProtocolError;
        }

        bool ResolveAddress(const NetworkAddress &address, ENetAddress &out)
        {
            std::memset(&out, 0, sizeof(out));
            out.port = address.port;
            return enet_address_set_host(&out, address.host.c_str()) == 0;
        }

        void ApplyHostLimits(ENetHost *host, uint32_t maxPayload)
        {
            if (host == nullptr) {
                return;
            }
            host->maximumPacketSize  = maxPayload;
            host->maximumWaitingData = std::max<size_t>(static_cast<size_t>(maxPayload) * 64u, 256u * 1024u);
        }

    } // namespace

    NetworkBackendCaps GetUdpTransportCaps(const TransportConfig &config)
    {
        NetworkBackendCaps c;
        c.reliable                     = true;
        c.unreliable                   = true;
        c.ordered                      = true;
        c.encryption                   = false;
        c.client                       = true;
        c.server                       = true;
        c.threading.supportsHostThread = true;
        c.threading.threadSafeSend     = false;
        c.threading.wakeupSupport      = false;
        c.maxPayload                   = config.maxPayload > 0u ? config.maxPayload : DEFAULT_MAX_PAYLOAD;
        return c;
    }

    struct UdpTransport::Impl {
        struct Record {
            ENetPeer             *peer = nullptr;
            ConnectionId          id;
            uint32_t              recvSeq = 0;
            std::atomic<uint32_t> rttMs{0};
            bool                  connectedEmitted = false;
            bool                  locallyClosed    = false;
            bool                  customConnectTmo = false;
        };

        NetworkBackendCaps caps;
        ENetHost          *host        = nullptr;
        bool               initialized = false;
        bool               listening   = false;
        NetworkAddress     listenAddress;
        uint64_t           nextIndex = 1;

        mutable std::mutex                             lookupMutex;
        std::unordered_map<uint64_t, Record *>         byIndex;
        std::vector<std::unique_ptr<Record>>           records;

        explicit Impl(const TransportConfig &config) : caps(GetUdpTransportCaps(config)) {}

        Record *CreateRecord(ENetPeer *peer)
        {
            auto    owned  = std::make_unique<Record>();
            Record *record = owned.get();
            record->peer   = peer;
            record->id     = ConnectionId{nextIndex++, 1};
            peer->data     = record;
            {
                std::lock_guard<std::mutex> lock(lookupMutex);
                byIndex[record->id.index] = record;
            }
            records.push_back(std::move(owned));
            return record;
        }

        Record *FindRecordLocked(ConnectionId id) const
        {
            const auto it = byIndex.find(id.index);
            if (it == byIndex.end() || it->second->id != id) {
                return nullptr;
            }
            return it->second;
        }

        void CleanupRecord(Record *record)
        {
            if (record == nullptr) {
                return;
            }
            if (record->peer != nullptr) {
                record->peer->data = nullptr;
                record->peer       = nullptr;
            }
            {
                std::lock_guard<std::mutex> lock(lookupMutex);
                const auto                  it = byIndex.find(record->id.index);
                if (it != byIndex.end() && it->second == record) {
                    byIndex.erase(it);
                }
            }
            for (size_t i = 0; i < records.size(); ++i) {
                if (records[i].get() == record) {
                    if (i + 1u < records.size()) {
                        records[i] = std::move(records.back());
                    }
                    records.pop_back();
                    break;
                }
            }
        }

        void DestroyHostAndRecords()
        {
            {
                std::lock_guard<std::mutex> lock(lookupMutex);
                byIndex.clear();
                listening     = false;
                listenAddress = {};
            }
            for (auto &record : records) {
                if (record->peer != nullptr) {
                    record->peer->data = nullptr;
                }
            }
            records.clear();
            if (host != nullptr) {
                enet_host_destroy(host);
                host = nullptr;
            }
        }

        NetResult SendOnRecord(Record *record, std::span<const uint8_t> payload, DeliveryMode mode)
        {
            if (record == nullptr || record->peer == nullptr || record->locallyClosed || host == nullptr) {
                return NetResult::NotConnected;
            }
            if (static_cast<uint8_t>(mode) >= static_cast<uint8_t>(DeliveryMode::Count) || !caps.Supports(mode)) {
                return NetResult::UnsupportedDeliveryMode;
            }
            if (payload.size() > caps.maxPayload) {
                return NetResult::PayloadTooLarge;
            }

            const EnetSendMode mapped = MapMode(mode);
            ENetPacket        *packet = enet_packet_create(payload.data(), payload.size(), mapped.flags);
            if (packet == nullptr) {
                return NetResult::QueueFull;
            }
            if (enet_peer_send(record->peer, mapped.channel, packet) != 0) {
                enet_packet_destroy(packet);
                return NetResult::NotConnected;
            }
            enet_host_flush(host);
            return NetResult::Ok;
        }
    };

    UdpTransport::UdpTransport(const TransportConfig &config) : impl(std::make_unique<Impl>(config)) {}

    UdpTransport::~UdpTransport()
    {
        Shutdown();
    }

    const NetworkBackendCaps &UdpTransport::GetCaps() const
    {
        return impl->caps;
    }

    bool UdpTransport::Init()
    {
        if (impl->initialized) {
            return true;
        }
        if (!Singleton<detail::EnetRuntime>::Get()->Acquire()) {
            return false;
        }
        impl->initialized = true;
        return true;
    }

    void UdpTransport::Shutdown()
    {
        if (!impl) {
            return;
        }
        impl->DestroyHostAndRecords();
        if (impl->initialized) {
            impl->initialized = false;
            Singleton<detail::EnetRuntime>::Get()->Release();
        }
    }

    bool UdpTransport::Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut)
    {
        if (!impl->initialized || !desc.address.IsValidBind()) {
            return false;
        }
        if (impl->host != nullptr) {
            impl->DestroyHostAndRecords();
        }

        ENetAddress address;
        if (!ResolveAddress(desc.address, address)) {
            return false;
        }
#if defined(__APPLE__)
        // macOS dual-stack ENet sockets reject handshakes on specific IPv4 binds; bind ANY and report desc.address.
        if (desc.address.family != NetworkAddress::Family::IPv6) {
            address.host = ENET_HOST_ANY;
        }
#endif

        const size_t peerCount = desc.maxConnections > 0u ? desc.maxConnections : DEFAULT_MAX_CONNECTIONS;
        ENetHost    *created   = enet_host_create(&address, peerCount, CHANNEL_COUNT, 0, 0);
        if (created == nullptr) {
            return false;
        }
        ApplyHostLimits(created, impl->caps.maxPayload);

        NetworkAddress resolved = desc.address;
        if (created->address.port != 0u) {
            resolved.port = created->address.port;
        } else {
            ENetAddress sockAddr{};
            if (enet_socket_get_address(created->socket, &sockAddr) != 0 || sockAddr.port == 0u) {
                enet_host_destroy(created);
                return false;
            }
            resolved.port = sockAddr.port;
        }

        impl->host = created;
        {
            std::lock_guard<std::mutex> lock(impl->lookupMutex);
            impl->listening     = true;
            impl->listenAddress = resolved;
        }
        if (boundAddressOut != nullptr) {
            *boundAddressOut = resolved;
        }
        return true;
    }

    void UdpTransport::StopListen()
    {
        bool hadRecords = false;
        {
            std::lock_guard<std::mutex> lock(impl->lookupMutex);
            if (!impl->listening) {
                return;
            }
            impl->listening     = false;
            impl->listenAddress = {};
            hadRecords          = !impl->records.empty();
        }
        // Keep the ENetHost alive while existing peers drain; destroy immediately if idle.
        if (!hadRecords) {
            impl->DestroyHostAndRecords();
        }
    }

    bool UdpTransport::IsListening() const
    {
        std::lock_guard<std::mutex> lock(impl->lookupMutex);
        return impl->listening && impl->host != nullptr;
    }

    NetworkAddress UdpTransport::GetListenAddress() const
    {
        std::lock_guard<std::mutex> lock(impl->lookupMutex);
        return impl->listening ? impl->listenAddress : NetworkAddress{};
    }

    ConnectionId UdpTransport::Connect(const ConnectDesc &desc)
    {
        if (!impl->initialized || !desc.address.IsValid()) {
            return INVALID_CONNECTION_ID;
        }
        if (impl->host == nullptr) {
            impl->host = enet_host_create(nullptr, CLIENT_MAX_PEERS, CHANNEL_COUNT, 0, 0);
            if (impl->host == nullptr) {
                return INVALID_CONNECTION_ID;
            }
            ApplyHostLimits(impl->host, impl->caps.maxPayload);
            std::lock_guard<std::mutex> lock(impl->lookupMutex);
            impl->listening     = false;
            impl->listenAddress = {};
        }

        ENetAddress address;
        if (!ResolveAddress(desc.address, address)) {
            return INVALID_CONNECTION_ID;
        }
        ENetPeer *peer = enet_host_connect(impl->host, &address, CHANNEL_COUNT, 0);
        if (peer == nullptr) {
            return INVALID_CONNECTION_ID;
        }
        Impl::Record *rec = impl->CreateRecord(peer);
        if (desc.timeoutMs > 0u) {
            enet_peer_timeout(peer, 0, 0, desc.timeoutMs);
            rec->customConnectTmo = true;
        }
        return rec->id;
    }

    uint32_t UdpTransport::Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        if (impl->host == nullptr || maxEvents == 0u) {
            return 0u;
        }

        uint32_t count = 0u;
        uint32_t wait  = waitMs;
        while (count < maxEvents && impl->host != nullptr) {
            ENetEvent event;
            const int result = enet_host_service(impl->host, &event, wait);
            wait             = 0u;
            if (result <= 0) {
                break;
            }

            switch (event.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                auto *record = static_cast<Impl::Record *>(event.peer->data);
                if (record == nullptr) {
                    bool acceptIncoming = false;
                    {
                        std::lock_guard<std::mutex> lock(impl->lookupMutex);
                        acceptIncoming = impl->listening;
                    }
                    if (!acceptIncoming) {
                        enet_peer_disconnect_now(event.peer, static_cast<enet_uint32>(DisconnectReason::ServerShutdown));
                        break;
                    }
                    record = impl->CreateRecord(event.peer);
                } else if (record->customConnectTmo) {
                    // Restore ENet defaults after connect handshake so steady-state tolerance is not narrowed.
                    enet_peer_timeout(event.peer, 0, 0, 0);
                    record->customConnectTmo = false;
                }
                record->rttMs.store(static_cast<uint32_t>(event.peer->roundTripTime));
                if (!record->connectedEmitted && !record->locallyClosed) {
                    record->connectedEmitted = true;
                    sink.OnConnected(record->id);
                    ++count;
                }
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                auto *record = static_cast<Impl::Record *>(event.peer->data);
                if (record != nullptr && !record->locallyClosed) {
                    if (event.packet->dataLength > impl->caps.maxPayload) {
                        enet_packet_destroy(event.packet);
                        Close(record->id, DisconnectReason::ProtocolError);
                        break;
                    }
                    record->rttMs.store(static_cast<uint32_t>(event.peer->roundTripTime));
                    sink.OnMessage(record->id, 0u, ++record->recvSeq,
                                   std::span<const uint8_t>(event.packet->data, event.packet->dataLength));
                    ++count;
                }
                enet_packet_destroy(event.packet);
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT:
            case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT: {
                auto *record = static_cast<Impl::Record *>(event.peer->data);
                if (record != nullptr) {
                    const ConnectionId     id            = record->id;
                    const bool             wasConnected  = record->connectedEmitted;
                    const bool             locallyClosed = record->locallyClosed;
                    const DisconnectReason reason        = event.type == ENET_EVENT_TYPE_DISCONNECT_TIMEOUT
                                                               ? DisconnectReason::Timeout
                                                               : MapDisconnectData(event.data);
                    impl->CleanupRecord(record);
                    if (!locallyClosed) {
                        if (wasConnected) {
                            sink.OnDisconnected(id, reason);
                        } else {
                            sink.OnError(id, NetResult::NotConnected);
                        }
                        ++count;
                    }
                }
                break;
            }
            default:
                break;
            }
        }
        return count;
    }

    NetResult UdpTransport::Send(ConnectionId id, ChannelId /*channel*/, std::span<const uint8_t> payload,
                                 DeliveryMode mode)
    {
        Impl::Record *record = nullptr;
        {
            std::lock_guard<std::mutex> lock(impl->lookupMutex);
            record = impl->FindRecordLocked(id);
        }
        return impl->SendOnRecord(record, payload, mode);
    }

    void UdpTransport::Close(ConnectionId id, DisconnectReason reason)
    {
        Impl::Record *record = nullptr;
        {
            std::lock_guard<std::mutex> lock(impl->lookupMutex);
            record = impl->FindRecordLocked(id);
            if (record != nullptr) {
                record->locallyClosed = true;
                impl->byIndex.erase(id.index);
            }
        }
        if (record == nullptr || record->peer == nullptr) {
            return;
        }
        const enet_uint32 data = static_cast<enet_uint32>(reason);
        if (reason == DisconnectReason::Redirect) {
            // Queue disconnect after pending reliable Redirect frame drains.
            enet_peer_disconnect_later(record->peer, data);
        } else {
            enet_peer_disconnect(record->peer, data);
        }
        if (impl->host != nullptr) {
            enet_host_flush(impl->host);
        }
        // ENet resets connecting peers synchronously without emitting DISCONNECT; clear peer->data immediately.
        if (record->peer != nullptr && record->peer->state == ENET_PEER_STATE_DISCONNECTED) {
            impl->CleanupRecord(record);
        }
    }

    uint32_t UdpTransport::GetRttMs(ConnectionId id) const
    {
        std::lock_guard<std::mutex> lock(impl->lookupMutex);
        const Impl::Record         *record = impl->FindRecordLocked(id);
        return record != nullptr ? record->rttMs.load() : 0u;
    }

    void RegisterUdpTransportFactories()
    {
        auto &registry = TransportRegistry::Get();

        TransportFactoryDescriptor udp;
        udp.name     = "udp";
        udp.priority = 100;
        udp.caps     = GetUdpTransportCaps();
        udp.create   = [](const TransportConfig &cfg) -> TransportPtr {
            return MakeTransportPtr<UdpTransport>(cfg);
        };
        registry.RegisterFactory(udp);

        TransportFactoryDescriptor enet = udp;
        enet.name                       = "enet";
        enet.priority                   = 90;
        registry.RegisterFactory(std::move(enet));
    }

    void UnregisterUdpTransportFactories()
    {
        auto &registry = TransportRegistry::Get();
        registry.UnregisterFactory("udp");
        registry.UnregisterFactory("enet");
    }

} // namespace sky::net
