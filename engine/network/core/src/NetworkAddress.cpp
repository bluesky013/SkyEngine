//
// Created on 2026/09/25.
//

#include <network/NetworkAddress.h>

#include <array>
#include <cstdio>

namespace sky::net {

    namespace {

        bool LooksLikeIPv4(std::string_view host)
        {
            if (host.empty()) {
                return false;
            }
            int    octets = 0;
            size_t pos    = 0;
            while (pos < host.size()) {
                const size_t dot   = host.find('.', pos);
                const size_t end   = (dot == std::string_view::npos) ? host.size() : dot;
                const size_t len   = end - pos;
                if (len == 0 || len > 3) {
                    return false;
                }
                uint32_t value = 0;
                for (size_t i = pos; i < end; ++i) {
                    const char c = host[i];
                    if (c < '0' || c > '9') {
                        return false;
                    }
                    value = value * 10u + static_cast<uint32_t>(c - '0');
                }
                if (value > 255u) {
                    return false;
                }
                ++octets;
                if (dot == std::string_view::npos) {
                    break;
                }
                pos = dot + 1;
                if (pos == host.size()) {
                    return false;
                }
            }
            return octets == 4;
        }

        bool LooksLikeIPv6(std::string_view host)
        {
            if (host.size() < 2u) {
                return false;
            }
            // Strip optional zone id (e.g. fe80::1%eth0).
            const size_t zone = host.find('%');
            if (zone != std::string_view::npos) {
                if (zone == 0 || zone + 1 >= host.size()) {
                    return false;
                }
                host = host.substr(0, zone);
            }
            uint32_t colons      = 0;
            uint32_t groupDigits = 0;
            for (size_t i = 0; i < host.size(); ++i) {
                const char c = host[i];
                if (c == ':') {
                    ++colons;
                    groupDigits = 0;
                    continue;
                }
                if (c == '.') {
                    // Allow IPv4-mapped suffix such as ::ffff:127.0.0.1.
                    const size_t lastColon = host.rfind(':', i);
                    if (lastColon == std::string_view::npos || colons < 2u) {
                        return false;
                    }
                    return LooksLikeIPv4(host.substr(lastColon + 1));
                }
                const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
                if (!hex || ++groupDigits > 4u) {
                    return false;
                }
            }
            return colons >= 2u;
        }

        bool ParsePort(std::string_view text, uint16_t &out)
        {
            if (text.empty()) {
                return false;
            }
            unsigned long value = 0;
            for (char c : text) {
                if (c < '0' || c > '9') {
                    return false;
                }
                value = value * 10u + static_cast<unsigned long>(c - '0');
                if (value > 65535ul) {
                    return false;
                }
            }
            out = static_cast<uint16_t>(value);
            return true;
        }

    } // namespace

    NetworkAddress NetworkAddress::Parse(std::string_view text)
    {
        NetworkAddress result;
        if (text.empty()) {
            return result;
        }

        if (text.front() == '[') {
            const size_t close = text.find(']');
            if (close == std::string_view::npos || close + 1 >= text.size() || text[close + 1] != ':') {
                return result;
            }
            result.host = std::string(text.substr(1, close - 1));
            if (result.host.empty() || !ParsePort(text.substr(close + 2), result.port)) {
                return NetworkAddress{};
            }
        } else {
            const size_t colon = text.rfind(':');
            if (colon == std::string_view::npos || colon == 0 || text.find(':') != colon) {
                return result;
            }
            result.host = std::string(text.substr(0, colon));
            if (!ParsePort(text.substr(colon + 1), result.port)) {
                return NetworkAddress{};
            }
        }

        if (LooksLikeIPv4(result.host)) {
            result.family = Family::IPv4;
        } else if (LooksLikeIPv6(result.host)) {
            result.family = Family::IPv6;
        } else {
            result.family = Family::Host;
        }
        return result;
    }

    std::string NetworkAddress::ToString() const
    {
        std::array<char, 16> portText{};
        std::snprintf(portText.data(), portText.size(), "%u", static_cast<unsigned>(port));
        if (family == Family::IPv6 || host.find(':') != std::string::npos) {
            return "[" + host + "]:" + portText.data();
        }
        return host + ":" + portText.data();
    }

} // namespace sky::net
