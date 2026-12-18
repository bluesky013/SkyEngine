//
// Created on 2026/12/14.
//

#pragma once

#include <network/ITransport.h>

#include <asio.hpp>
#include <asio/ssl.hpp>

#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(ASIO_NO_EXCEPTIONS)
namespace asio::detail {

    template <typename Exception>
    inline void throw_exception(const Exception &e ASIO_SOURCE_LOCATION_PARAM)
    {
        (void)e;
        std::abort();
    }

} // namespace asio::detail
#endif

namespace sky::net::asio_detail {

    inline constexpr size_t MAX_WRITE_QUEUE_BYTES = 4u * 1024u * 1024u;

    inline bool EqualsIgnoreCase(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size()) {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    }

    inline std::string_view TrimAscii(std::string_view sv)
    {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
            sv.remove_prefix(1);
        }
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
            sv.remove_suffix(1);
        }
        return sv;
    }

    inline bool IsIpLiteral(const std::string &host)
    {
        asio::error_code ec;
        (void)asio::ip::make_address(host, ec);
        return !ec;
    }

    inline bool ParseIpAddress(const NetworkAddress &addr, asio::ip::address &out)
    {
        asio::error_code ec;
        out = asio::ip::make_address(addr.host, ec);
        if (!ec) {
            return true;
        }
        if (EqualsIgnoreCase(addr.host, "localhost")) {
            out = asio::ip::address_v4::loopback();
            return true;
        }
        return false;
    }

    inline bool ResolveEndpointNoThrow(asio::io_context &io, const NetworkAddress &addr,
                                       asio::ip::tcp::endpoint &outEndpoint)
    {
        asio::ip::address ip;
        if (ParseIpAddress(addr, ip)) {
            outEndpoint = asio::ip::tcp::endpoint(ip, addr.port);
            return true;
        }
        if (addr.host.empty()) {
            return false;
        }
        asio::ip::tcp::resolver resolver(io);
        asio::error_code        ec;
        const std::string       service = std::to_string(addr.port);
        auto                    results = resolver.resolve(addr.host, service, ec);
        if (ec || results.begin() == results.end()) {
            return false;
        }
        outEndpoint = results.begin()->endpoint();
        return true;
    }

    inline std::unique_ptr<asio::ssl::context> CreateSslContextNoThrow(bool isServer)
    {
        SSL_CTX *raw = ::SSL_CTX_new(isServer ? ::TLS_server_method() : ::TLS_client_method());
        if (raw == nullptr) {
            return nullptr;
        }
        if (::SSL_CTX_set_min_proto_version(raw, TLS1_2_VERSION) != 1) {
            ::SSL_CTX_free(raw);
            return nullptr;
        }
        return std::make_unique<asio::ssl::context>(raw);
    }

    // Pre-allocates SSL* so Asio's engine(SSL*) ctor never calls throw_error under ASIO_NO_EXCEPTIONS.
    template <typename Arg>
    inline std::unique_ptr<asio::ssl::stream<asio::ip::tcp::socket>> CreateSslStreamNoThrow(Arg               &&arg,
                                                                                            asio::ssl::context &ctx)
    {
        SSL *raw = ::SSL_new(ctx.native_handle());
        if (raw == nullptr) {
            return nullptr;
        }
        return std::make_unique<asio::ssl::stream<asio::ip::tcp::socket>>(std::forward<Arg>(arg), raw);
    }

    inline bool ConfigureSslContext(const TransportTlsConfig &cfg, asio::ssl::context &ctx, bool isServer)
    {
        asio::error_code ec;
        ctx.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 |
                            asio::ssl::context::no_sslv3 | asio::ssl::context::no_tlsv1 |
                            asio::ssl::context::no_tlsv1_1 | asio::ssl::context::single_dh_use |
                            asio::ssl::context::no_compression,
                        ec);
        if (ec) {
            return false;
        }

        bool hasCert = false;
        bool hasKey  = false;
        if (!cfg.certPem.empty()) {
            ctx.use_certificate_chain(asio::buffer(cfg.certPem.data(), cfg.certPem.size()), ec);
            if (ec) {
                return false;
            }
            hasCert = true;
        } else if (!cfg.certFile.empty()) {
            ctx.use_certificate_chain_file(cfg.certFile, ec);
            if (ec) {
                return false;
            }
            hasCert = true;
        }
        if (!cfg.keyPem.empty()) {
            ctx.use_private_key(asio::buffer(cfg.keyPem.data(), cfg.keyPem.size()), asio::ssl::context::pem, ec);
            if (ec) {
                return false;
            }
            hasKey = true;
        } else if (!cfg.keyFile.empty()) {
            ctx.use_private_key_file(cfg.keyFile, asio::ssl::context::pem, ec);
            if (ec) {
                return false;
            }
            hasKey = true;
        }
        if (hasCert != hasKey) {
            return false;
        }
        if (hasCert && ::SSL_CTX_check_private_key(ctx.native_handle()) != 1) {
            return false;
        }

        if (!cfg.caPem.empty()) {
            ctx.add_certificate_authority(asio::buffer(cfg.caPem.data(), cfg.caPem.size()), ec);
            if (ec) {
                return false;
            }
        } else if (!cfg.caFile.empty()) {
            ctx.load_verify_file(cfg.caFile, ec);
            if (ec) {
                return false;
            }
        } else if (cfg.verifyPeer) {
            ctx.set_default_verify_paths(ec);
            if (ec) {
                return false;
            }
        }

        if (cfg.verifyPeer) {
            const asio::ssl::verify_mode mode =
                isServer ? (asio::ssl::verify_peer | asio::ssl::verify_fail_if_no_peer_cert) : asio::ssl::verify_peer;
            ctx.set_verify_mode(mode, ec);
        } else {
            ctx.set_verify_mode(asio::ssl::verify_none, ec);
        }
        return !ec;
    }

    inline bool InitSslContexts(const TransportTlsConfig &cfg, std::unique_ptr<asio::ssl::context> &serverSsl,
                                std::unique_ptr<asio::ssl::context> &clientSsl)
    {
        serverSsl.reset();
        clientSsl.reset();
        if (!cfg.enabled) {
            return true;
        }
        auto client = CreateSslContextNoThrow(false);
        if (!client || !ConfigureSslContext(cfg, *client, false)) {
            return false;
        }
        const bool hasServerCreds = !cfg.certPem.empty() || !cfg.certFile.empty();
        std::unique_ptr<asio::ssl::context> server;
        if (hasServerCreds) {
            server = CreateSslContextNoThrow(true);
            if (!server || !ConfigureSslContext(cfg, *server, true)) {
                return false;
            }
        }
        serverSsl = std::move(server);
        clientSsl = std::move(client);
        return true;
    }

    inline bool ConfigureClientSslPeer(SSL *ssl, const TransportTlsConfig &cfg, const NetworkAddress &peerAddress)
    {
        if (ssl == nullptr) {
            return false;
        }
        const std::string &targetName = !cfg.expectedServerName.empty() ? cfg.expectedServerName : peerAddress.host;
        const bool         targetIsIp = !targetName.empty() && IsIpLiteral(targetName);

        // RFC 6066 prohibits IP literals in TLS SNI.
        if (!targetName.empty() && !targetIsIp) {
            if (::SSL_set_tlsext_host_name(ssl, targetName.c_str()) != 1) {
                return false;
            }
        }
        if (cfg.verifyPeer) {
            if (targetName.empty()) {
                return false;
            }
            if (targetIsIp) {
                if (::X509_VERIFY_PARAM_set1_ip_asc(::SSL_get0_param(ssl), targetName.c_str()) != 1) {
                    return false;
                }
            } else {
                if (::SSL_set1_host(ssl, targetName.c_str()) != 1) {
                    return false;
                }
            }
        }
        return true;
    }

    inline size_t RunIoWithTimeoutNoThrow(asio::io_context &io, asio::steady_timer &timer, uint32_t waitMs,
                                          size_t maxHandlers = 256u)
    {
        asio::error_code ec;
        size_t           ran = 0u;
        if (waitMs > 0u) {
            timer.expires_at(asio::steady_timer::clock_type::now() + std::chrono::milliseconds(waitMs), ec);
            if (!ec) {
                // Timer completion wakes io.run_one() without stopping io_context.
                timer.async_wait([](const asio::error_code &) {});
                ran += io.run_one(ec);
                asio::error_code cancelEc;
                timer.cancel(cancelEc);
            }
        }
        while (ran < maxHandlers) {
            const size_t n = io.poll_one(ec);
            if (n == 0u || ec) {
                break;
            }
            ran += n;
        }
        return ran;
    }

    inline bool BindTcpAcceptor(asio::io_context &io, const NetworkAddress &bindAddress,
                                std::shared_ptr<asio::ip::tcp::acceptor> &outAcceptor, NetworkAddress &outBound)
    {
        asio::ip::tcp::endpoint ep;
        if (!ResolveEndpointNoThrow(io, bindAddress, ep)) {
            return false;
        }
        auto             acceptor = std::make_shared<asio::ip::tcp::acceptor>(io);
        asio::error_code ec;
        acceptor->open(ep.protocol(), ec);
        if (ec) {
            return false;
        }
        acceptor->set_option(asio::socket_base::reuse_address(true), ec);
        acceptor->bind(ep, ec);
        if (ec) {
            return false;
        }
        acceptor->listen(asio::socket_base::max_listen_connections, ec);
        if (ec) {
            return false;
        }
        const auto boundEp = acceptor->local_endpoint(ec);
        if (ec || (bindAddress.port == 0u && boundEp.port() == 0u)) {
            asio::error_code closeEc;
            acceptor->close(closeEc);
            return false;
        }
        outBound      = bindAddress;
        outBound.port = boundEp.port();
        outAcceptor   = std::move(acceptor);
        return true;
    }

    struct PendingNetEvent {
        enum class Kind : uint8_t { Connected, Disconnected, Message, Error, Count } kind = Kind::Error;
        ConnectionId         id;
        ChannelId            channel  = 0;
        MessageSequence      sequence = 0;
        DisconnectReason     reason   = DisconnectReason::Unknown;
        NetResult            error    = NetResult::Ok;
        std::vector<uint8_t> payload;
    };

    inline void DispatchNetEvent(INetEventSink &sink, const PendingNetEvent &ev)
    {
        switch (ev.kind) {
        case PendingNetEvent::Kind::Connected:
            sink.OnConnected(ev.id);
            break;
        case PendingNetEvent::Kind::Disconnected:
            sink.OnDisconnected(ev.id, ev.reason);
            break;
        case PendingNetEvent::Kind::Message:
            sink.OnMessage(ev.id, ev.channel, ev.sequence, ev.payload);
            break;
        case PendingNetEvent::Kind::Error:
            sink.OnError(ev.id, ev.error);
            break;
        case PendingNetEvent::Kind::Count:
            break;
        }
    }

    template <typename ConnT>
    inline std::shared_ptr<ConnT> FindConnById(std::mutex &mutex,
                                               const std::unordered_map<uint64_t, std::shared_ptr<ConnT>> &map,
                                               ConnectionId id)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  it = map.find(id.index);
        if (it == map.end() || it->second->id != id) {
            return nullptr;
        }
        return it->second;
    }

    inline void CloseSocketNoThrow(asio::ip::tcp::socket &sock)
    {
        if (!sock.is_open()) {
            return;
        }
        asio::error_code ec;
        sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        sock.close(ec);
    }

} // namespace sky::net::asio_detail
