//
// Created on 2026/12/18.
//

#include <network/LoopbackTransport.h>

#include <core/environment/Singleton.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace sky::net {

    namespace detail {

        // Process-wide default LoopbackHub managed through Singleton/Environment for cross-DLL visibility.
        class DefaultLoopbackHubSingleton : public Singleton<DefaultLoopbackHubSingleton> {
        public:
            LoopbackHub hub;

        private:
            friend class Singleton<DefaultLoopbackHubSingleton>;
            DefaultLoopbackHubSingleton() = default;
        };

    } // namespace detail

    namespace {

        uint64_t DefaultMonotonicMs()
        {
            const auto now = std::chrono::steady_clock::now().time_since_epoch();
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
        }

        uint64_t SplitMix64(uint64_t &state)
        {
            uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
            z          = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ULL;
            z          = (z ^ (z >> 27u)) * 0x94D049BB133111EBULL;
            return z ^ (z >> 31u);
        }

        float NextFloat01(uint64_t &state)
        {
            const uint32_t bits = static_cast<uint32_t>(SplitMix64(state) >> 40u);
            return static_cast<float>(bits) / static_cast<float>(1u << 24u);
        }

        std::string NormalizeBindKey(const NetworkAddress &addr) { return addr.ToString(); }

    } // namespace

    NetworkBackendCaps GetLoopbackTransportCaps(const TransportConfig &config)
    {
        NetworkBackendCaps caps;
        caps.reliable                     = true;
        caps.unreliable                   = config.supportUnreliable;
        caps.ordered                      = true;
        caps.encryption                   = config.simulateEncrypted || config.tls.enabled;
        caps.client                       = true;
        caps.server                       = true;
        caps.maxPayload                   = config.maxPayload > 0 ? config.maxPayload : 1400u;
        caps.threading.supportsHostThread = true;
        caps.threading.threadSafeSend     = true;
        caps.threading.wakeupSupport      = true;
        return caps;
    }

    struct LoopbackPacket {
        ChannelId            channel   = 0;
        MessageSequence      sequence  = 0;
        DeliveryMode         mode      = DeliveryMode::ReliableOrdered;
        uint64_t             deliverAt = 0;
        std::vector<uint8_t> payload;
    };

    struct LoopbackEndpoint {
        ConnectionId               id            = INVALID_CONNECTION_ID;
        uint64_t                   peerKey       = 0;
        uint32_t                   nextSeq       = 1;
        uint32_t                   highestSeq    = 0;
        bool                       hasHighestSeq = false;
        bool                       connectSent   = false;
        bool                       discPending   = false;
        DisconnectReason           discReason    = DisconnectReason::Unknown;
        bool                       closed        = false;
        std::deque<LoopbackPacket> inbox;
    };

    struct LoopbackListenerEntry {
        LoopbackTransport *owner          = nullptr;
        NetworkAddress     address;
        uint32_t           maxConnections = 0;
    };

    struct LoopbackHub::Impl {
        mutable std::mutex                                      mutex;
        std::condition_variable                                 cv;
        std::function<uint64_t()>                               clockFn;
        NetworkSimulatorConfig                                  simulator;
        uint64_t                                                rngState       = 0x9E3779B97F4A7C15ULL;
        uint64_t                                                nextKey        = 1;
        uint16_t                                                nextEphemeral  = 40000;
        std::unordered_map<std::string, LoopbackListenerEntry>  listeners;
        std::unordered_map<uint64_t, std::unique_ptr<LoopbackEndpoint>> endpoints;

        uint64_t NowMsLocked() const
        {
            return clockFn ? clockFn() : DefaultMonotonicMs();
        }
    };

    LoopbackHub::LoopbackHub() : impl(std::make_unique<Impl>()) {}
    LoopbackHub::~LoopbackHub() = default;

    void LoopbackHub::SetClock(std::function<uint64_t()> clockFn)
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->clockFn = std::move(clockFn);
    }

    uint64_t LoopbackHub::NowMs() const
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        return impl->NowMsLocked();
    }

    void LoopbackHub::SetSimulator(const NetworkSimulatorConfig &config)
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->simulator = config;
        impl->rngState  = config.seed != 0 ? config.seed : 0x9E3779B97F4A7C15ULL;
    }

    LoopbackHub &LoopbackHub::Default()
    {
        return Singleton<detail::DefaultLoopbackHubSingleton>::Get()->hub;
    }

    struct LoopbackTransport::Impl {
        bool                         initialized = false;
        bool                         listening   = false;
        NetworkAddress               listenAddr;
        std::string                  listenKey;
        NetworkSimulatorConfig       localSim;
        bool                         hasLocalSim = false;
        uint64_t                     localRng    = 0x9E3779B97F4A7C15ULL;
        bool                         wakeupFlag  = false;
        std::unordered_set<uint64_t> endpointKeys;
    };

    LoopbackTransport::LoopbackTransport(const TransportConfig &config)
        : LoopbackTransport(config.hub != nullptr ? *static_cast<LoopbackHub *>(config.hub) : LoopbackHub::Default(),
                            config)
    {
    }

    LoopbackTransport::LoopbackTransport(LoopbackHub &inHub, const TransportConfig &config)
        : hub(&inHub), caps(GetLoopbackTransportCaps(config)), impl(std::make_unique<Impl>())
    {
        if (config.simulator.enabled) {
            impl->localSim    = config.simulator;
            impl->hasLocalSim = true;
            impl->localRng    = config.simulator.seed != 0 ? config.simulator.seed : 0x9E3779B97F4A7C15ULL;
        }
    }

    LoopbackTransport::~LoopbackTransport()
    {
        Shutdown();
    }

    bool LoopbackTransport::Init()
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        impl->initialized = true;
        return true;
    }

    void LoopbackTransport::Shutdown()
    {
        if (!hub || !impl) {
            return;
        }
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        if (impl->listening) {
            const auto lit = hub->impl->listeners.find(impl->listenKey);
            if (lit != hub->impl->listeners.end() && lit->second.owner == this) {
                hub->impl->listeners.erase(lit);
            }
            impl->listening = false;
            impl->listenKey.clear();
            impl->listenAddr = NetworkAddress{};
        }

        for (const uint64_t key : impl->endpointKeys) {
            const auto it = hub->impl->endpoints.find(key);
            if (it == hub->impl->endpoints.end()) {
                continue;
            }
            const uint64_t peerKey = it->second->peerKey;
            if (peerKey != 0) {
                const auto pit = hub->impl->endpoints.find(peerKey);
                if (pit != hub->impl->endpoints.end() && !pit->second->closed) {
                    pit->second->discPending = true;
                    pit->second->discReason  = DisconnectReason::RemoteClose;
                    pit->second->peerKey     = 0;
                }
            }
            hub->impl->endpoints.erase(it);
        }
        impl->endpointKeys.clear();
        impl->initialized = false;
        hub->impl->cv.notify_all();
    }

    bool LoopbackTransport::Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut)
    {
        if (!desc.address.IsValidBind()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        if (!impl->initialized) {
            return false;
        }
        if (impl->listening) {
            const auto prev = hub->impl->listeners.find(impl->listenKey);
            if (prev != hub->impl->listeners.end() && prev->second.owner == this) {
                hub->impl->listeners.erase(prev);
            }
            impl->listening = false;
            impl->listenKey.clear();
        }

        NetworkAddress bound = desc.address;
        if (bound.port == 0) {
            bool found = false;
            for (uint32_t tries = 0; tries < 20000; ++tries) {
                uint16_t candidate = hub->impl->nextEphemeral++;
                if (candidate < 1024u) {
                    candidate = 40000u;
                    hub->impl->nextEphemeral = 40001u;
                }
                bound.port = candidate;
                if (hub->impl->listeners.find(NormalizeBindKey(bound)) == hub->impl->listeners.end()) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return false;
            }
        }

        const std::string key = NormalizeBindKey(bound);
        if (hub->impl->listeners.find(key) != hub->impl->listeners.end()) {
            return false;
        }
        hub->impl->listeners[key] = LoopbackListenerEntry{this, bound, desc.maxConnections};
        impl->listening           = true;
        impl->listenAddr          = bound;
        impl->listenKey           = key;
        if (boundAddressOut != nullptr) {
            *boundAddressOut = bound;
        }
        return true;
    }

    void LoopbackTransport::StopListen()
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        if (!impl->listening) {
            return;
        }
        const auto it = hub->impl->listeners.find(impl->listenKey);
        if (it != hub->impl->listeners.end() && it->second.owner == this) {
            hub->impl->listeners.erase(it);
        }
        impl->listening = false;
        impl->listenKey.clear();
        impl->listenAddr = NetworkAddress{};
    }

    bool LoopbackTransport::IsListening() const
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        return impl->listening;
    }

    NetworkAddress LoopbackTransport::GetListenAddress() const
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        return impl->listenAddr;
    }

    ConnectionId LoopbackTransport::Connect(const ConnectDesc &desc)
    {
        if (!desc.address.IsValid()) {
            return INVALID_CONNECTION_ID;
        }
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        if (!impl->initialized) {
            return INVALID_CONNECTION_ID;
        }

        auto lit = hub->impl->listeners.find(NormalizeBindKey(desc.address));
        if (lit == hub->impl->listeners.end() || lit->second.owner == nullptr) {
            NetworkAddress wildcard;
            wildcard.port = desc.address.port;
            if (desc.address.family == NetworkAddress::Family::IPv6) {
                wildcard.host   = "::";
                wildcard.family = NetworkAddress::Family::IPv6;
                lit             = hub->impl->listeners.find(NormalizeBindKey(wildcard));
            }
            if (lit == hub->impl->listeners.end() || lit->second.owner == nullptr) {
                wildcard.host   = "0.0.0.0";
                wildcard.family = NetworkAddress::Family::IPv4;
                lit             = hub->impl->listeners.find(NormalizeBindKey(wildcard));
            }
            if (lit == hub->impl->listeners.end() || lit->second.owner == nullptr) {
                return INVALID_CONNECTION_ID;
            }
        }

        LoopbackTransport *server = lit->second.owner;
        if (lit->second.maxConnections > 0 && server->impl->endpointKeys.size() >= lit->second.maxConnections) {
            return INVALID_CONNECTION_ID;
        }

        const uint64_t clientKey = hub->impl->nextKey++;
        const uint64_t serverKey = hub->impl->nextKey++;

        auto clientEp     = std::make_unique<LoopbackEndpoint>();
        clientEp->id      = ConnectionId{clientKey, 1u};
        clientEp->peerKey = serverKey;

        auto serverEp     = std::make_unique<LoopbackEndpoint>();
        serverEp->id      = ConnectionId{serverKey, 1u};
        serverEp->peerKey = clientKey;

        const ConnectionId cid = clientEp->id;
        impl->endpointKeys.insert(clientKey);
        server->impl->endpointKeys.insert(serverKey);
        hub->impl->endpoints[clientKey] = std::move(clientEp);
        hub->impl->endpoints[serverKey] = std::move(serverEp);
        hub->impl->cv.notify_all();
        return cid;
    }

    NetResult LoopbackTransport::Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                      DeliveryMode mode)
    {
        if (!IsValid(id)) {
            return NetResult::InvalidHandle;
        }
        if (mode >= DeliveryMode::Count) {
            return NetResult::InvalidArgument;
        }
        if (!caps.Supports(mode)) {
            return NetResult::UnsupportedDeliveryMode;
        }
        if (payload.size() > caps.maxPayload) {
            return NetResult::PayloadTooLarge;
        }

        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        if (impl->endpointKeys.find(id.index) == impl->endpointKeys.end()) {
            return NetResult::NotConnected;
        }
        const auto it = hub->impl->endpoints.find(id.index);
        if (it == hub->impl->endpoints.end() || it->second->id != id || it->second->closed) {
            return NetResult::NotConnected;
        }
        const auto pit = hub->impl->endpoints.find(it->second->peerKey);
        if (pit == hub->impl->endpoints.end() || pit->second->closed) {
            return NetResult::NotConnected;
        }

        const MessageSequence seq = it->second->nextSeq++;
        const uint64_t        now = hub->impl->NowMsLocked();

        const NetworkSimulatorConfig &sim = impl->hasLocalSim ? impl->localSim : hub->impl->simulator;
        uint64_t                     &rng = impl->hasLocalSim ? impl->localRng : hub->impl->rngState;

        const bool isUnreliable = (mode == DeliveryMode::Unreliable || mode == DeliveryMode::UnreliableSequenced);
        if (sim.enabled && isUnreliable && sim.dropRate > 0.0f && NextFloat01(rng) < sim.dropRate) {
            return NetResult::Ok;
        }

        uint64_t delayMs = 0;
        if (sim.enabled) {
            delayMs = sim.latencyMs;
            if (sim.jitterMs > 0) {
                const uint64_t jitter = SplitMix64(rng) % (static_cast<uint64_t>(sim.jitterMs) + 1ull);
                delayMs += jitter;
            }
            if (isUnreliable && sim.reorderRate > 0.0f && NextFloat01(rng) < sim.reorderRate) {
                delayMs += (sim.jitterMs > 0 ? sim.jitterMs : 15u);
            }
        }

        LoopbackPacket pkt;
        pkt.channel   = channel;
        pkt.sequence  = seq;
        pkt.mode      = mode;
        pkt.deliverAt = now + delayMs;
        pkt.payload.assign(payload.begin(), payload.end());

        auto &destInbox = pit->second->inbox;
        if (mode == DeliveryMode::ReliableOrdered && !destInbox.empty()) {
            // Preserve ordering for reliable-ordered traffic even under simulated jitter.
            for (auto rit = destInbox.rbegin(); rit != destInbox.rend(); ++rit) {
                if (rit->mode == DeliveryMode::ReliableOrdered && rit->deliverAt > pkt.deliverAt) {
                    pkt.deliverAt = rit->deliverAt;
                    break;
                }
            }
        }

        if (sim.enabled && isUnreliable && sim.duplicateRate > 0.0f && NextFloat01(rng) < sim.duplicateRate) {
            LoopbackPacket dup = pkt;
            dup.deliverAt += 1u;
            destInbox.push_back(std::move(dup));
        }

        destInbox.push_back(std::move(pkt));
        hub->impl->cv.notify_all();
        return NetResult::Ok;
    }

    void LoopbackTransport::Close(ConnectionId id, DisconnectReason reason)
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        const auto                  kit = impl->endpointKeys.find(id.index);
        if (kit == impl->endpointKeys.end()) {
            return;
        }
        const auto it = hub->impl->endpoints.find(id.index);
        if (it != hub->impl->endpoints.end() && it->second->id == id) {
            it->second->closed     = true;
            const uint64_t peerKey = it->second->peerKey;
            it->second->peerKey    = 0;
            if (peerKey != 0) {
                const auto pit = hub->impl->endpoints.find(peerKey);
                if (pit != hub->impl->endpoints.end() && !pit->second->closed) {
                    pit->second->discPending = true;
                    if (reason == DisconnectReason::Timeout || reason == DisconnectReason::ServerShutdown ||
                        reason == DisconnectReason::Redirect) {
                        pit->second->discReason = reason;
                    } else {
                        pit->second->discReason = DisconnectReason::RemoteClose;
                    }
                    pit->second->peerKey = 0;
                }
            }
            hub->impl->endpoints.erase(it);
        }
        impl->endpointKeys.erase(kit);
        hub->impl->cv.notify_all();
    }

    uint32_t LoopbackTransport::GetRttMs(ConnectionId id) const
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        if (impl->endpointKeys.find(id.index) == impl->endpointKeys.end()) {
            return 0u;
        }
        const auto it = hub->impl->endpoints.find(id.index);
        if (it == hub->impl->endpoints.end() || it->second->id != id) {
            return 0u;
        }
        const NetworkSimulatorConfig &sim = impl->hasLocalSim ? impl->localSim : hub->impl->simulator;
        if (sim.enabled && sim.latencyMs > 0) {
            return sim.latencyMs * 2u;
        }
        return 0u;
    }

    uint32_t LoopbackTransport::Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
    {
        if (maxEvents == 0u) {
            return 0u;
        }
        struct ReadyEvent {
            NetEventType         type    = NetEventType::Message;
            ConnectionId         id      = INVALID_CONNECTION_ID;
            ChannelId            channel = 0;
            MessageSequence      seq     = 0;
            DisconnectReason     reason  = DisconnectReason::Unknown;
            std::vector<uint8_t> payload;
        };

        std::vector<ReadyEvent> batch;
        batch.reserve(std::min<uint32_t>(maxEvents, 64u));

        const auto collect = [&]() -> bool {
            const uint64_t        now = hub->impl->NowMsLocked();
            std::vector<uint64_t> toEraseKeys;

            for (const uint64_t key : impl->endpointKeys) {
                if (batch.size() >= maxEvents) {
                    break;
                }
                const auto it = hub->impl->endpoints.find(key);
                if (it == hub->impl->endpoints.end()) {
                    continue;
                }
                LoopbackEndpoint &ep = *it->second;
                if (!ep.connectSent) {
                    ep.connectSent = true;
                    ReadyEvent ev;
                    ev.type = NetEventType::Connected;
                    ev.id   = ep.id;
                    batch.push_back(std::move(ev));
                    if (batch.size() >= maxEvents) {
                        break;
                    }
                }

                // Deliver ready packets before disconnect so final frames (e.g. Redirect) are never lost.
                for (auto pit = ep.inbox.begin(); pit != ep.inbox.end() && batch.size() < maxEvents;) {
                    if (pit->deliverAt > now) {
                        ++pit;
                        continue;
                    }
                    LoopbackPacket pkt = std::move(*pit);
                    pit                = ep.inbox.erase(pit);

                    if (pkt.mode == DeliveryMode::UnreliableSequenced) {
                        if (ep.hasHighestSeq && !SeqGreater(pkt.sequence, ep.highestSeq)) {
                            continue;
                        }
                        ep.highestSeq    = pkt.sequence;
                        ep.hasHighestSeq = true;
                    }

                    ReadyEvent ev;
                    ev.type    = NetEventType::Message;
                    ev.id      = ep.id;
                    ev.channel = pkt.channel;
                    ev.seq     = pkt.sequence;
                    ev.payload = std::move(pkt.payload);
                    batch.push_back(std::move(ev));
                }

                if (ep.discPending && ep.inbox.empty() && batch.size() < maxEvents) {
                    ep.discPending = false;
                    ep.closed      = true;
                    ReadyEvent ev;
                    ev.type   = NetEventType::Disconnected;
                    ev.id     = ep.id;
                    ev.reason = ep.discReason;
                    batch.push_back(std::move(ev));
                    toEraseKeys.push_back(key);
                }
            }

            for (const uint64_t k : toEraseKeys) {
                hub->impl->endpoints.erase(k);
                impl->endpointKeys.erase(k);
            }
            return !batch.empty();
        };

        {
            std::unique_lock<std::mutex> lock(hub->impl->mutex);
            if (!collect() && waitMs > 0) {
                if (!impl->wakeupFlag && impl->initialized) {
                    hub->impl->cv.wait_for(lock, std::chrono::milliseconds(waitMs), [&]() {
                        return impl->wakeupFlag || !impl->initialized || collect();
                    });
                }
                impl->wakeupFlag = false;
            }
        }

        uint32_t delivered = 0;
        for (const auto &ev : batch) {
            switch (ev.type) {
            case NetEventType::Connected:
                sink.OnConnected(ev.id);
                ++delivered;
                break;
            case NetEventType::Disconnected:
                sink.OnDisconnected(ev.id, ev.reason);
                ++delivered;
                break;
            case NetEventType::Message:
                sink.OnMessage(ev.id, ev.channel, ev.seq, ev.payload);
                ++delivered;
                break;
            case NetEventType::Error:
            case NetEventType::Count:
                break;
            }
        }
        return delivered;
    }

    void LoopbackTransport::Wakeup()
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        impl->wakeupFlag = true;
        hub->impl->cv.notify_all();
    }

    void LoopbackTransport::SetSimulator(const NetworkSimulatorConfig &config)
    {
        std::lock_guard<std::mutex> lock(hub->impl->mutex);
        impl->localSim    = config;
        impl->hasLocalSim = config.enabled;
        impl->localRng    = config.seed != 0 ? config.seed : 0x9E3779B97F4A7C15ULL;
    }

} // namespace sky::net
