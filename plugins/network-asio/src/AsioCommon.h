//
// Created on 2026/12/14.
//

#pragma once

#include <network/INetBackend.h>
#include <network/asio/AsioTlsConfig.h>

#include <asio.hpp>
#include <asio/ssl.hpp>

#include <openssl/ssl.h>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::net::asio_detail {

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

    inline bool ParseIpAddress(const NetworkAddress &addr, asio::ip::address &out)
    {
        asio::error_code ec;
        out = asio::ip::make_address(addr.host, ec);
        if (!ec) {
            return true;
        }
        if (addr.host == "localhost") {
            out = asio::ip::address_v4::loopback();
            return true;
        }
        return false;
    }

    inline std::unique_ptr<asio::ssl::context> CreateSslContextNoThrow(bool isServer)
    {
        SSL_CTX *raw = ::SSL_CTX_new(isServer ? ::TLS_server_method() : ::TLS_client_method());
        if (raw == nullptr) {
            return nullptr;
        }
        return std::make_unique<asio::ssl::context>(raw);
    }

    inline bool ConfigureSslContext(const AsioTlsConfig &cfg, asio::ssl::context &ctx, bool isServer)
    {
        asio::error_code ec;
        ctx.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 |
                            asio::ssl::context::no_sslv3 | asio::ssl::context::single_dh_use,
                        ec);
        if (ec) {
            return false;
        }
        if (!cfg.certPem.empty()) {
            ctx.use_certificate_chain(asio::buffer(cfg.certPem.data(), cfg.certPem.size()), ec);
            if (ec) {
                return false;
            }
        } else if (!cfg.certFile.empty()) {
            ctx.use_certificate_chain_file(cfg.certFile, ec);
            if (ec) {
                return false;
            }
        }
        if (!cfg.keyPem.empty()) {
            ctx.use_private_key(asio::buffer(cfg.keyPem.data(), cfg.keyPem.size()), asio::ssl::context::pem, ec);
            if (ec) {
                return false;
            }
        } else if (!cfg.keyFile.empty()) {
            ctx.use_private_key_file(cfg.keyFile, asio::ssl::context::pem, ec);
            if (ec) {
                return false;
            }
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

    inline bool InitSslContexts(const AsioTlsConfig &cfg, std::unique_ptr<asio::ssl::context> &serverSsl,
                                std::unique_ptr<asio::ssl::context> &clientSsl)
    {
        if (!cfg.enabled) {
            return true;
        }
        serverSsl = CreateSslContextNoThrow(true);
        clientSsl = CreateSslContextNoThrow(false);
        if (!serverSsl || !clientSsl) {
            return false;
        }
        const bool hasServerCreds = !cfg.certPem.empty() || !cfg.certFile.empty();
        if (hasServerCreds && !ConfigureSslContext(cfg, *serverSsl, true)) {
            return false;
        }
        return ConfigureSslContext(cfg, *clientSsl, false);
    }

    inline size_t RunIoWithTimeoutNoThrow(asio::io_context &io, asio::steady_timer &timer, uint32_t waitMs)
    {
        asio::error_code ec;
        if (waitMs == 0u) {
            return io.poll(ec);
        }
        timer.expires_after(std::chrono::milliseconds(waitMs));
        // Completion of the timer itself wakes io.run_one() without stopping the io_context.
        timer.async_wait([](const asio::error_code &) {});
        const size_t first = io.run_one(ec);
        asio::error_code cancelEc;
        timer.cancel(cancelEc);
        const size_t rest = io.poll(ec);
        return first + rest;
    }

    inline size_t RunIoWithTimeoutNoThrow(asio::io_context &io, uint32_t waitMs)
    {
        if (waitMs == 0u) {
            asio::error_code ec;
            return io.poll(ec);
        }
        asio::steady_timer timer(io);
        return RunIoWithTimeoutNoThrow(io, timer, waitMs);
    }

    inline bool BindTcpAcceptor(asio::io_context &io, const NetworkAddress &bindAddress,
                                std::unique_ptr<asio::ip::tcp::acceptor> &outAcceptor, NetworkAddress &outBound)
    {
        asio::ip::address ip;
        if (!ParseIpAddress(bindAddress, ip)) {
            return false;
        }
        const asio::ip::tcp::endpoint ep(ip, bindAddress.port);
        auto acceptor = std::make_unique<asio::ip::tcp::acceptor>(io);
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
        outBound = bindAddress;
        if (!ec) {
            outBound.port = boundEp.port();
        }
        outAcceptor = std::move(acceptor);
        return true;
    }

    struct PendingNetEvent {
        enum class Kind : uint8_t { Connected, Disconnected, Message, Error } kind = Kind::Error;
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
        }
    }

    template <typename ConnT>
    inline std::shared_ptr<ConnT> FindConnById(std::mutex &mutex,
                                               const std::unordered_map<uint64_t, std::shared_ptr<ConnT>> &map,
                                               ConnectionId id)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = map.find(id.index);
        if (it == map.end() || it->second->id != id) {
            return nullptr;
        }
        return it->second;
    }

    inline void CloseSocketNoThrow(asio::ip::tcp::socket &sock, bool shutdownBoth = true)
    {
        if (!sock.is_open()) {
            return;
        }
        asio::error_code ec;
        if (shutdownBoth) {
            sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        }
        sock.close(ec);
    }

    template <typename ImplT, typename ConnT>
    struct TcpListenerImpl final : public INetListener {
        ImplT         *owner = nullptr;
        NetworkAddress address;
        bool           closed = false;

        void Broadcast(ChannelId channel, std::span<const uint8_t> payload, DeliveryMode mode) override
        {
            if (owner == nullptr || closed) {
                return;
            }
            std::vector<std::shared_ptr<ConnT>> snapshot;
            {
                std::lock_guard<std::mutex> lock(owner->connectionsMutex);
                snapshot.reserve(owner->connections.size());
                for (const auto &entry : owner->connections) {
                    snapshot.push_back(entry.second);
                }
            }
            for (const auto &conn : snapshot) {
                conn->Send(channel, payload, mode);
            }
        }

        NetworkAddress GetAddress() const override { return address; }

        void Close() override
        {
            closed = true;
            if (owner != nullptr && owner->acceptor) {
                asio::error_code ec;
                owner->acceptor->close(ec);
            }
        }
    };

} // namespace sky::net::asio_detail
