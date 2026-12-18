//
// Created on 2026/12/18.
//

#include <network/TransportRegistry.h>

#include <network/LoopbackTransport.h>

#include <limits>

namespace sky::net {

    TransportRegistry &TransportRegistry::Get()
    {
        return *Singleton<TransportRegistry>::Get();
    }

    TransportRegistry::TransportRegistry()
    {
        TransportFactoryDescriptor loopback;
        loopback.name     = "loopback";
        loopback.priority = -1000;
        loopback.caps     = GetLoopbackTransportCaps();
        loopback.create   = [](const TransportConfig &cfg) -> TransportPtr {
            return MakeTransportPtr<LoopbackTransport>(cfg);
        };
        factories.emplace(loopback.name, std::move(loopback));
    }

    bool TransportRegistry::RegisterFactory(TransportFactoryDescriptor descriptor)
    {
        if (descriptor.name.empty() || !descriptor.create) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex);
        factories[descriptor.name] = std::move(descriptor);
        return true;
    }

    void TransportRegistry::UnregisterFactory(std::string_view name)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  it = factories.find(std::string(name));
        if (it != factories.end()) {
            factories.erase(it);
        }
    }

    bool TransportRegistry::Has(std::string_view name) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return factories.find(std::string(name)) != factories.end();
    }

    bool TransportRegistry::GetCaps(std::string_view name, NetworkBackendCaps &out) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  it = factories.find(std::string(name));
        if (it == factories.end()) {
            return false;
        }
        out = it->second.caps;
        return true;
    }

    TransportPtr TransportRegistry::Create(std::string_view name, const TransportConfig &config) const
    {
        TransportCreateFn createFn;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto                  it = factories.find(std::string(name));
            if (it == factories.end() || !it->second.create) {
                return TransportPtr(nullptr, nullptr);
            }
            createFn = it->second.create;
        }

        TransportPtr transport = createFn(config);
        if (!transport) {
            return TransportPtr(nullptr, nullptr);
        }
        if (!transport->Init()) {
            transport->Shutdown();
            return TransportPtr(nullptr, nullptr);
        }
        return transport;
    }

    std::string TransportRegistry::FindDefault(bool requireEncryption, bool requireUnreliable) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::string                 bestName;
        int32_t                     bestPriority = std::numeric_limits<int32_t>::min();
        for (const auto &entry : factories) {
            if (entry.first == "loopback") {
                continue;
            }
            const auto &caps = entry.second.caps;
            if (requireEncryption && !caps.encryption) {
                continue;
            }
            if (requireUnreliable && !caps.unreliable) {
                continue;
            }
            if (entry.second.priority > bestPriority ||
                (entry.second.priority == bestPriority && (bestName.empty() || entry.first < bestName))) {
                bestPriority = entry.second.priority;
                bestName     = entry.first;
            }
        }
        return bestName;
    }

} // namespace sky::net
