//
// Created on 2026/12/13.
//

#include <network/asio/AsioControlServer.h>

#include "AsioCommon.h"

#include <charconv>
#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace sky::net {

    namespace {

        constexpr size_t   MAX_HTTP_REQUEST_BYTES  = 65536;
        constexpr size_t   MAX_HTTP_RESPONSE_BYTES = 1024 * 1024;
        constexpr uint32_t HTTP_CLIENT_TIMEOUT_MS  = 5000;

        // Case-insensitive Content-Length parser. Returns false on invalid/overflowing numeric syntax.
        bool ParseContentLength(std::string_view headers, size_t &outLen)
        {
            outLen     = 0;
            size_t pos = 0;
            while (pos < headers.size()) {
                size_t nl = headers.find('\n', pos);
                if (nl == std::string_view::npos) {
                    nl = headers.size();
                }
                const std::string_view line  = headers.substr(pos, nl - pos);
                const size_t           colon = line.find(':');
                if (colon != std::string_view::npos &&
                    asio_detail::EqualsIgnoreCase(asio_detail::TrimAscii(line.substr(0, colon)), "Content-Length")) {
                    const std::string_view valStr = asio_detail::TrimAscii(line.substr(colon + 1u));
                    if (valStr.empty()) {
                        return false;
                    }
                    size_t value = 0;
                    const auto res = std::from_chars(valStr.data(), valStr.data() + valStr.size(), value);
                    if (res.ec != std::errc{} || res.ptr != valStr.data() + valStr.size()) {
                        return false;
                    }
                    outLen = value;
                    return true;
                }
                pos = nl + 1u;
            }
            return true;
        }

    } // namespace

    struct AsioControlServer::Impl {
        ControlPlaneService                     &service;
        asio::io_context                         io;
        asio::steady_timer                       pollTimer{io};
        std::unique_ptr<asio::ip::tcp::acceptor> acceptor;
        NetworkAddress                           boundAddress;
        bool                                     running = false;

        explicit Impl(ControlPlaneService &svc) : service(svc) {}

        struct HttpSession : public std::enable_shared_from_this<HttpSession> {
            Impl                 *owner = nullptr;
            asio::ip::tcp::socket socket;
            char                  chunk[2048] = {};
            std::string           requestBuf;
            std::string           responseBuf;

            HttpSession(Impl *o, asio::ip::tcp::socket sock) : owner(o), socket(std::move(sock)) {}

            void Start() { ReadMore(); }

            void ReadMore()
            {
                auto self = shared_from_this();
                socket.async_read_some(asio::buffer(chunk, sizeof(chunk)),
                                       [self](const asio::error_code &ec, size_t n) {
                                           if (ec || self->owner == nullptr || !self->owner->running) {
                                               return;
                                           }
                                           if (self->requestBuf.size() + n > MAX_HTTP_REQUEST_BYTES) {
                                               self->SendErrorResponse(413, "Payload Too Large",
                                                                       "{\"error\":\"payload_too_large\"}\n");
                                               return;
                                           }
                                           self->requestBuf.append(self->chunk, n);
                                           const size_t headerEnd = self->requestBuf.find("\r\n\r\n");
                                           if (headerEnd != std::string::npos) {
                                               size_t contentLen = 0;
                                               if (!ParseContentLength(
                                                       std::string_view(self->requestBuf).substr(0, headerEnd),
                                                       contentLen)) {
                                                   self->SendErrorResponse(400, "Bad Request",
                                                                           "{\"error\":\"invalid_content_length\"}\n");
                                                   return;
                                               }
                                               const size_t headerBytes = headerEnd + 4u;
                                               if (contentLen > MAX_HTTP_REQUEST_BYTES ||
                                                   headerBytes > MAX_HTTP_REQUEST_BYTES - contentLen) {
                                                   self->SendErrorResponse(413, "Payload Too Large",
                                                                           "{\"error\":\"payload_too_large\"}\n");
                                                   return;
                                               }
                                               if (self->requestBuf.size() >= headerBytes + contentLen) {
                                                   self->HandleAndRespond();
                                                   return;
                                               }
                                           }
                                           self->ReadMore();
                                       });
            }

            void SendErrorResponse(uint16_t code, const char *status, const char *body)
            {
                ControlHttpResponse res{code, status, "application/json; charset=utf-8", body};
                responseBuf = ControlPlaneService::FormatHttpResponse(res);
                auto self   = shared_from_this();
                asio::async_write(socket, asio::buffer(responseBuf.data(), responseBuf.size()),
                                  [self](const asio::error_code &, size_t) {
                                      asio::error_code closeEc;
                                      self->socket.shutdown(asio::ip::tcp::socket::shutdown_both, closeEc);
                                      self->socket.close(closeEc);
                                  });
            }

            void HandleAndRespond()
            {
                ControlHttpRequest req;
                ControlHttpResponse res;
                if (ControlPlaneService::ParseHttpRequest(requestBuf, req)) {
                    res = owner->service.HandleRequest(req);
                } else {
                    res = ControlHttpResponse{400, "Bad Request", "application/json; charset=utf-8",
                                              "{\"error\":\"malformed_http\"}\n"};
                }
                responseBuf = ControlPlaneService::FormatHttpResponse(res);
                auto self   = shared_from_this();
                asio::async_write(socket, asio::buffer(responseBuf.data(), responseBuf.size()),
                                  [self](const asio::error_code &, size_t) {
                                      asio::error_code closeEc;
                                      self->socket.shutdown(asio::ip::tcp::socket::shutdown_both, closeEc);
                                      self->socket.close(closeEc);
                                  });
            }
        };

        void StartAccept()
        {
            if (!acceptor || !acceptor->is_open() || !running) {
                return;
            }
            acceptor->async_accept([this](const asio::error_code &ec, asio::ip::tcp::socket socket) {
                if (!running) {
                    return;
                }
                if (!ec) {
                    std::make_shared<HttpSession>(this, std::move(socket))->Start();
                }
                if (acceptor && acceptor->is_open() && running) {
                    StartAccept();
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
        if (!asio_detail::BindTcpAcceptor(impl->io, bindAddress, impl->acceptor, impl->boundAddress)) {
            return false;
        }
        impl->running = true;
        impl->StartAccept();
        return true;
    }

    uint32_t AsioControlServer::Poll(uint32_t waitMs)
    {
        if (!impl->running) {
            return 0;
        }
        impl->io.restart();
        return static_cast<uint32_t>(asio_detail::RunIoWithTimeoutNoThrow(impl->io, impl->pollTimer, waitMs));
    }

    void AsioControlServer::Stop()
    {
        if (!impl) {
            return;
        }
        impl->running = false;
        if (impl->acceptor) {
            asio::error_code ec;
            impl->acceptor->close(ec);
            impl->acceptor.reset();
        }
        impl->io.stop();
    }

    NetworkAddress AsioControlServer::GetBoundAddress() const
    {
        return impl->boundAddress;
    }

    bool AsioControlServer::SendHttpRequest(const NetworkAddress &target, const ControlHttpRequest &request,
                                            ControlHttpResponse &responseOut)
    {
        asio::ip::address ip;
        if (!asio_detail::ParseIpAddress(target, ip)) {
            return false;
        }
        asio::io_context io;
        asio::ip::tcp::socket socket(io);
        asio::error_code ec;
        socket.connect(asio::ip::tcp::endpoint(ip, target.port), ec);
        if (ec) {
            return false;
        }

        std::string targetPath = request.path;
        if (!request.query.empty()) {
            targetPath += "?" + request.query;
        }
        std::string wire = request.method + " " + targetPath + " HTTP/1.1\r\n" + "Host: " + target.host + "\r\n";
        if (!request.authorization.empty()) {
            wire += "Authorization: " + request.authorization + "\r\n";
        }
        wire += "Content-Length: " + std::to_string(request.body.size()) + "\r\n" +
                "Connection: close\r\n\r\n" + request.body;

        bool        timedOut = false;
        bool        ioFailed = false;
        bool        done     = false;
        std::string rawResp;
        char        buf[2048] = {};

        asio::steady_timer deadline(io);
        deadline.expires_after(std::chrono::milliseconds(HTTP_CLIENT_TIMEOUT_MS));
        deadline.async_wait([&](const asio::error_code &waitEc) {
            if (!waitEc && !done) {
                timedOut = true;
                asio::error_code closeEc;
                socket.close(closeEc);
            }
        });

        std::function<void()> readNext = [&]() {
            socket.async_read_some(asio::buffer(buf, sizeof(buf)), [&](const asio::error_code &readEc, size_t n) {
                if (n > 0u) {
                    if (rawResp.size() + n > MAX_HTTP_RESPONSE_BYTES) {
                        ioFailed = true;
                        done     = true;
                        asio::error_code cEc;
                        deadline.cancel(cEc);
                        socket.close(cEc);
                        return;
                    }
                    rawResp.append(buf, n);
                }
                if (readEc == asio::error::eof) {
                    done = true;
                    asio::error_code cEc;
                    deadline.cancel(cEc);
                    return;
                }
                if (readEc) {
                    ioFailed = true;
                    done     = true;
                    asio::error_code cEc;
                    deadline.cancel(cEc);
                    return;
                }
                readNext();
            });
        };

        asio::async_write(socket, asio::buffer(wire.data(), wire.size()), [&](const asio::error_code &writeEc, size_t) {
            if (writeEc) {
                ioFailed = true;
                done     = true;
                asio::error_code cEc;
                deadline.cancel(cEc);
                return;
            }
            readNext();
        });

        io.run(ec);
        if (timedOut || ioFailed || !done) {
            return false;
        }

        const size_t lineEnd = rawResp.find("\r\n");
        const size_t bodySep = rawResp.find("\r\n\r\n");
        if (lineEnd == std::string::npos || bodySep == std::string::npos) {
            return false;
        }
        const std::string_view statusLine = std::string_view(rawResp).substr(0, lineEnd);
        const size_t sp1 = statusLine.find(' ');
        if (sp1 == std::string_view::npos) {
            return false;
        }
        const size_t sp2 = statusLine.find(' ', sp1 + 1);
        const std::string_view codeStr =
            sp2 == std::string_view::npos ? statusLine.substr(sp1 + 1) : statusLine.substr(sp1 + 1, sp2 - (sp1 + 1));
        uint16_t code = 0;
        const auto res = std::from_chars(codeStr.data(), codeStr.data() + codeStr.size(), code);
        if (res.ec != std::errc{}) {
            return false;
        }

        responseOut.statusCode = code;
        responseOut.statusText = sp2 == std::string_view::npos ? "" : std::string(statusLine.substr(sp2 + 1));
        responseOut.body       = rawResp.substr(bodySep + 4);
        return true;
    }

} // namespace sky::net
