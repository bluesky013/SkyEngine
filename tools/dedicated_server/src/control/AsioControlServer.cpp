//
// Created on 2026/12/13.
//

#include <dedicated_server/control/AsioControlServer.h>

#include "control/HttpUtil.h"

#include <asio.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_set>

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

namespace sky::net {

    namespace {

        constexpr size_t   MAX_HTTP_REQUEST_BYTES   = 65536;
        constexpr size_t   MAX_HTTP_RESPONSE_BYTES  = 1024 * 1024;
        constexpr uint32_t HTTP_CLIENT_TIMEOUT_MS   = 5000;
        constexpr uint32_t SESSION_IDLE_TIMEOUT_MS  = 5000;
        constexpr uint32_t SESSION_TOTAL_TIMEOUT_MS = 10000;
        constexpr uint32_t ACCEPT_BACKOFF_MS        = 25;
        constexpr size_t   MAX_CONCURRENT_SESSIONS  = 64;
        constexpr size_t   MAX_POLL_HANDLERS        = 256;

        bool ParseEndpoint(const NetworkAddress &addr, asio::ip::tcp::endpoint &out)
        {
            asio::error_code  ec;
            asio::ip::address ip = asio::ip::make_address(addr.host, ec);
            if (!ec) {
                out = asio::ip::tcp::endpoint(ip, addr.port);
                return true;
            }
            if (http_detail::EqualsIgnoreCaseAscii(addr.host, "localhost")) {
                out = asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), addr.port);
                return true;
            }
            return false;
        }

        std::string FormatHostHeader(const NetworkAddress &target)
        {
            if (target.host.find(':') != std::string::npos) {
                return "[" + target.host + "]:" + std::to_string(target.port);
            }
            return target.host + ":" + std::to_string(target.port);
        }

    } // namespace

    struct AsioControlServer::Impl {
        struct HttpSession;

        ControlPlaneService                              &service;
        asio::io_context                                  io;
        asio::steady_timer                                pollTimer{io};
        asio::steady_timer                                acceptBackoffTimer{io};
        std::shared_ptr<asio::ip::tcp::acceptor>          acceptor;
        NetworkAddress                                    boundAddress;
        bool                                              running = false;
        std::unordered_set<std::shared_ptr<HttpSession>>  activeSessions;

        explicit Impl(ControlPlaneService &svc) : service(svc) {}

        struct HttpSession : public std::enable_shared_from_this<HttpSession> {
            Impl                                 *owner = nullptr;
            asio::ip::tcp::socket                 socket;
            asio::steady_timer                    idleTimer;
            std::chrono::steady_clock::time_point totalDeadline;
            uint64_t                              idleTimerGen         = 0;
            bool                                  headersParsed        = false;
            size_t                                expectedRequestBytes = 0;
            char                                  chunk[2048]          = {};
            std::string                           requestBuf;
            std::string                           responseBuf;
            bool                                  finished = false;

            HttpSession(Impl *o, asio::ip::tcp::socket sock)
                : owner(o)
                , socket(std::move(sock))
                , idleTimer(o->io)
                , totalDeadline(asio::steady_timer::clock_type::now() +
                                std::chrono::milliseconds(SESSION_TOTAL_TIMEOUT_MS))
            {
            }

            void Start()
            {
                ArmIdleTimer();
                ReadMore();
            }

            void ArmIdleTimer()
            {
                const auto now    = asio::steady_timer::clock_type::now();
                const auto expiry = std::min(now + std::chrono::milliseconds(SESSION_IDLE_TIMEOUT_MS), totalDeadline);
                const uint64_t gen = ++idleTimerGen;
                asio::error_code ec;
                idleTimer.expires_at(expiry, ec);
                if (ec) {
                    CloseAndDetach();
                    return;
                }
                auto self = shared_from_this();
                idleTimer.async_wait([self, gen](const asio::error_code &waitEc) {
                    if (!waitEc && !self->finished && self->idleTimerGen == gen) {
                        self->CloseAndDetach();
                    }
                });
            }

            void CloseAndDetach()
            {
                if (finished) {
                    return;
                }
                finished = true;
                asio::error_code ec;
                idleTimer.cancel(ec);
                if (socket.is_open()) {
                    socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
                    socket.close(ec);
                }
                if (owner != nullptr) {
                    owner->activeSessions.erase(shared_from_this());
                    owner = nullptr;
                }
            }

            void ReadMore()
            {
                auto self = shared_from_this();
                socket.async_read_some(asio::buffer(chunk, sizeof(chunk)),
                                       [self](const asio::error_code &ec, size_t n) {
                                           if (ec || self->finished || self->owner == nullptr || !self->owner->running) {
                                               self->CloseAndDetach();
                                               return;
                                           }
                                           self->ArmIdleTimer();
                                           if (self->requestBuf.size() + n > MAX_HTTP_REQUEST_BYTES) {
                                               self->SendErrorResponse(413, "Payload Too Large",
                                                                       "{\"error\":\"payload_too_large\"}\n");
                                               return;
                                           }
                                           self->requestBuf.append(self->chunk, n);

                                           if (!self->headersParsed) {
                                               const size_t headerEnd = self->requestBuf.find("\r\n\r\n");
                                               if (headerEnd != std::string::npos) {
                                                   http_detail::ParsedHttpHead       head;
                                                   const http_detail::HttpHeadStatus status =
                                                       http_detail::ParseHttpRequestHead(
                                                           std::string_view(self->requestBuf).substr(0, headerEnd), head);
                                                   if (status == http_detail::HttpHeadStatus::UnsupportedTransferEncoding) {
                                                       self->SendErrorResponse(
                                                           501, "Not Implemented",
                                                           "{\"error\":\"transfer_encoding_not_supported\"}\n");
                                                       return;
                                                   }
                                                   if (status == http_detail::HttpHeadStatus::InvalidContentLength) {
                                                       self->SendErrorResponse(400, "Bad Request",
                                                                               "{\"error\":\"invalid_content_length\"}\n");
                                                       return;
                                                   }
                                                   if (status != http_detail::HttpHeadStatus::Ok) {
                                                       self->SendErrorResponse(400, "Bad Request",
                                                                               "{\"error\":\"malformed_http\"}\n");
                                                       return;
                                                   }
                                                   const size_t headerBytes = headerEnd + 4u;
                                                   if (head.contentLength > MAX_HTTP_REQUEST_BYTES ||
                                                       headerBytes > MAX_HTTP_REQUEST_BYTES - head.contentLength) {
                                                       self->SendErrorResponse(413, "Payload Too Large",
                                                                               "{\"error\":\"payload_too_large\"}\n");
                                                       return;
                                                   }
                                                   self->headersParsed        = true;
                                                   self->expectedRequestBytes = headerBytes + head.contentLength;
                                               }
                                           }

                                           if (self->headersParsed &&
                                               self->requestBuf.size() >= self->expectedRequestBytes) {
                                               self->HandleAndRespond(self->expectedRequestBytes);
                                               return;
                                           }
                                           self->ReadMore();
                                       });
            }

            void SendErrorResponse(uint16_t code, const char *status, const char *body)
            {
                ControlHttpResponse res{code, status, "application/json; charset=utf-8", body};
                WriteAndClose(ControlPlaneService::FormatHttpResponse(res));
            }

            void HandleAndRespond(size_t exactRequestLength)
            {
                ControlHttpRequest     req;
                ControlHttpResponse    res;
                const std::string_view slice(requestBuf.data(), exactRequestLength);
                if (ControlPlaneService::ParseHttpRequest(slice, req)) {
                    res = owner->service.HandleRequest(req);
                } else {
                    res = ControlHttpResponse{400, "Bad Request", "application/json; charset=utf-8",
                                              "{\"error\":\"malformed_http\"}\n"};
                }
                WriteAndClose(ControlPlaneService::FormatHttpResponse(res));
            }

            void WriteAndClose(std::string wire)
            {
                responseBuf = std::move(wire);
                ArmIdleTimer();
                auto self = shared_from_this();
                asio::async_write(socket, asio::buffer(responseBuf.data(), responseBuf.size()),
                                  [self](const asio::error_code &, size_t) { self->CloseAndDetach(); });
            }
        };

        void StartAccept(const std::shared_ptr<asio::ip::tcp::acceptor> &activeAcc)
        {
            if (!activeAcc || !activeAcc->is_open() || !running) {
                return;
            }
            std::weak_ptr<asio::ip::tcp::acceptor> weakAcc = activeAcc;
            activeAcc->async_accept([this, weakAcc](const asio::error_code &ec, asio::ip::tcp::socket socket) {
                if (!running || ec == asio::error::operation_aborted) {
                    return;
                }
                auto acc = weakAcc.lock();
                if (!acc || acc != acceptor || !acc->is_open()) {
                    return;
                }
                if (ec) {
                    asio::error_code timerEc;
                    acceptBackoffTimer.expires_at(
                        asio::steady_timer::clock_type::now() + std::chrono::milliseconds(ACCEPT_BACKOFF_MS), timerEc);
                    if (!timerEc) {
                        acceptBackoffTimer.async_wait([this, weakAcc](const asio::error_code &waitEc) {
                            if (waitEc || !running) {
                                return;
                            }
                            if (auto cur = weakAcc.lock(); cur && cur == acceptor && cur->is_open()) {
                                StartAccept(cur);
                            }
                        });
                    }
                    return;
                }
                if (activeSessions.size() >= MAX_CONCURRENT_SESSIONS) {
                    asio::error_code closeEc;
                    socket.close(closeEc);
                } else {
                    auto session = std::make_shared<HttpSession>(this, std::move(socket));
                    activeSessions.insert(session);
                    session->Start();
                }
                if (running && acc->is_open()) {
                    StartAccept(acc);
                }
            });
        }
    };

    AsioControlServer::AsioControlServer(ControlPlaneService &service) : impl(std::make_unique<Impl>(service)) {}

    AsioControlServer::~AsioControlServer()
    {
        Stop();
    }

    bool AsioControlServer::Start(const NetworkAddress &bindAddress)
    {
        if (impl->running) {
            return false;
        }
        asio::ip::tcp::endpoint ep;
        if (!ParseEndpoint(bindAddress, ep)) {
            return false;
        }
        auto             acceptor = std::make_shared<asio::ip::tcp::acceptor>(impl->io);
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
        impl->boundAddress      = bindAddress;
        impl->boundAddress.port = boundEp.port();
        impl->acceptor          = acceptor;
        impl->running           = true;
        impl->StartAccept(acceptor);
        return true;
    }

    uint32_t AsioControlServer::Poll(uint32_t waitMs)
    {
        if (!impl->running) {
            return 0;
        }
        impl->io.restart();
        asio::error_code ec;
        size_t           ran = 0u;
        if (waitMs > 0u) {
            impl->pollTimer.expires_at(
                asio::steady_timer::clock_type::now() + std::chrono::milliseconds(waitMs), ec);
            if (!ec) {
                impl->pollTimer.async_wait([](const asio::error_code &) {});
                ran += impl->io.run_one(ec);
                asio::error_code cancelEc;
                impl->pollTimer.cancel(cancelEc);
            }
        }
        while (ran < MAX_POLL_HANDLERS) {
            const size_t n = impl->io.poll_one(ec);
            if (n == 0u || ec) {
                break;
            }
            ran += n;
        }
        return static_cast<uint32_t>(ran);
    }

    void AsioControlServer::Stop()
    {
        if (!impl) {
            return;
        }
        impl->running = false;
        asio::error_code ec;
        impl->pollTimer.cancel(ec);
        impl->acceptBackoffTimer.cancel(ec);
        if (impl->acceptor) {
            impl->acceptor->close(ec);
            impl->acceptor.reset();
        }
        auto sessions = impl->activeSessions;
        for (const auto &session : sessions) {
            session->CloseAndDetach();
        }
        impl->activeSessions.clear();
        impl->io.restart();
        impl->io.poll(ec);
        impl->io.stop();
    }

    bool AsioControlServer::HasActiveSessions() const
    {
        return impl && !impl->activeSessions.empty();
    }

    NetworkAddress AsioControlServer::GetBoundAddress() const
    {
        return impl->boundAddress;
    }

    bool AsioControlServer::SendHttpRequest(const NetworkAddress &target, const ControlHttpRequest &request,
                                            ControlHttpResponse &responseOut)
    {
        asio::ip::tcp::endpoint ep;
        if (!ParseEndpoint(target, ep)) {
            return false;
        }
        std::string targetPath = request.path;
        if (!request.query.empty()) {
            targetPath += "?" + request.query;
        }
        std::string wire = request.method + " " + targetPath + " HTTP/1.1\r\n" +
                           "Host: " + FormatHostHeader(target) + "\r\n";
        if (!request.authorization.empty()) {
            wire += "Authorization: " + request.authorization + "\r\n";
        }
        if (!request.body.empty()) {
            wire += "Content-Type: application/json\r\n";
        }
        if (!request.body.empty() || request.method == "POST" || request.method == "PUT") {
            wire += "Content-Length: " + std::to_string(request.body.size()) + "\r\n";
        }
        wire += "Connection: close\r\n\r\n" + request.body;

        struct HttpClientOp {
            asio::io_context      io;
            asio::ip::tcp::socket socket{io};
            asio::steady_timer    deadline{io};
            std::string           wire;
            std::string           rawResp;
            char                  buf[2048] = {};
            bool                  timedOut  = false;
            bool                  ioFailed  = false;
            bool                  done      = false;

            void Finish(bool failed)
            {
                ioFailed = ioFailed || failed;
                done     = true;
                asio::error_code ec;
                deadline.cancel(ec);
                if (socket.is_open()) {
                    socket.close(ec);
                }
            }

            void ReadNext()
            {
                socket.async_read_some(asio::buffer(buf, sizeof(buf)), [this](const asio::error_code &readEc, size_t n) {
                    if (n > 0u) {
                        if (rawResp.size() + n > MAX_HTTP_RESPONSE_BYTES) {
                            Finish(true);
                            return;
                        }
                        rawResp.append(buf, n);
                    }
                    if (readEc == asio::error::eof) {
                        Finish(false);
                        return;
                    }
                    if (readEc) {
                        Finish(true);
                        return;
                    }
                    ReadNext();
                });
            }
        } op;
        op.wire = std::move(wire);

        asio::error_code timerEc;
        op.deadline.expires_at(
            asio::steady_timer::clock_type::now() + std::chrono::milliseconds(HTTP_CLIENT_TIMEOUT_MS), timerEc);
        if (timerEc) {
            return false;
        }
        op.deadline.async_wait([&op](const asio::error_code &waitEc) {
            if (!waitEc && !op.done) {
                op.timedOut = true;
                asio::error_code closeEc;
                op.socket.close(closeEc);
            }
        });

        op.socket.async_connect(ep, [&op](const asio::error_code &connEc) {
            if (connEc) {
                op.Finish(true);
                return;
            }
            asio::async_write(op.socket, asio::buffer(op.wire.data(), op.wire.size()),
                              [&op](const asio::error_code &writeEc, size_t) {
                                  if (writeEc) {
                                      op.Finish(true);
                                      return;
                                  }
                                  op.ReadNext();
                              });
        });

        asio::error_code runEc;
        op.io.run(runEc);
        if (op.timedOut || op.ioFailed || !op.done) {
            return false;
        }

        const size_t lineEnd = op.rawResp.find("\r\n");
        const size_t bodySep = op.rawResp.find("\r\n\r\n");
        if (lineEnd == std::string::npos || bodySep == std::string::npos || lineEnd > bodySep) {
            return false;
        }
        const std::string_view statusLine = std::string_view(op.rawResp).substr(0, lineEnd);
        const size_t           sp1        = statusLine.find(' ');
        if (sp1 == std::string_view::npos) {
            return false;
        }
        const size_t           sp2     = statusLine.find(' ', sp1 + 1u);
        const std::string_view codeStr = sp2 == std::string_view::npos ? statusLine.substr(sp1 + 1u)
                                                                       : statusLine.substr(sp1 + 1u, sp2 - (sp1 + 1u));
        uint16_t               code    = 0;
        const auto             res     = std::from_chars(codeStr.data(), codeStr.data() + codeStr.size(), code);
        if (res.ec != std::errc{} || res.ptr != codeStr.data() + codeStr.size() || code < 100u || code > 599u) {
            return false;
        }

        responseOut.statusCode  = code;
        responseOut.statusText  = sp2 == std::string_view::npos ? "" : std::string(statusLine.substr(sp2 + 1u));
        responseOut.contentType = "application/json; charset=utf-8";
        size_t pos              = lineEnd + 2u;
        while (pos < bodySep) {
            const size_t           nl    = std::min(op.rawResp.find("\r\n", pos), bodySep);
            const std::string_view line  = std::string_view(op.rawResp).substr(pos, nl - pos);
            const size_t           colon = line.find(':');
            if (colon != std::string_view::npos &&
                http_detail::EqualsIgnoreCaseAscii(http_detail::TrimAscii(line.substr(0, colon)), "Content-Type")) {
                responseOut.contentType = std::string(http_detail::TrimAscii(line.substr(colon + 1u)));
            }
            pos = nl + 2u;
        }
        responseOut.body = op.rawResp.substr(bodySep + 4u);
        return true;
    }

} // namespace sky::net
