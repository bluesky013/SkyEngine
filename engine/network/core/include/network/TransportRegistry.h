//
// Created on 2026/12/18.
//

#pragma once

#include <network/ITransport.h>
#include <network/NetworkCaps.h>

#include <core/environment/Singleton.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sky::net {

    using TransportCreateFn = std::function<TransportPtr(const TransportConfig &)>;

    struct TransportFactoryDescriptor {
        std::string        name;
        NetworkBackendCaps caps;
        TransportCreateFn  create;
        int32_t            priority = 0;
    };

    // Cross-DLL mutex-protected factory registry creating independent per-session transport instances.
    class TransportRegistry : public Singleton<TransportRegistry> {
    public:
        static TransportRegistry &Get();

        bool RegisterFactory(TransportFactoryDescriptor descriptor);
        void UnregisterFactory(std::string_view name);

        bool Has(std::string_view name) const;
        bool GetCaps(std::string_view name, NetworkBackendCaps &out) const;

        // Creates and initializes an independent ITransport instance; returns nullptr on error.
        TransportPtr Create(std::string_view name, const TransportConfig &config = {}) const;

        // Selects the highest-priority non-loopback factory matching capability constraints (or empty).
        std::string FindDefault(bool requireEncryption = false, bool requireUnreliable = true) const;

        ~TransportRegistry() override = default;

    private:
        friend class Singleton<TransportRegistry>;

        TransportRegistry();

        mutable std::mutex                                              mutex;
        std::unordered_map<std::string, TransportFactoryDescriptor>     factories;
    };

} // namespace sky::net
