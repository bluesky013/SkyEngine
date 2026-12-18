//
// Created on 2026/12/18.
//

#pragma once

#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace sky::net::http_detail {

    inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b)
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

    inline bool ParseU64(std::string_view text, uint64_t &out)
    {
        if (text.empty()) {
            return false;
        }
        uint64_t   value  = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
            return false;
        }
        out = value;
        return true;
    }

    inline bool IsTokenChar(unsigned char c)
    {
        if (std::isalnum(c) != 0) {
            return true;
        }
        switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
        case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
            return true;
        default:
            return false;
        }
    }

    enum class HttpHeadStatus : uint8_t {
        Ok = 0,
        Malformed,
        InvalidContentLength,
        UnsupportedTransferEncoding,
        Count
    };

    struct ParsedHttpHead {
        std::string_view method;
        std::string_view path;
        std::string_view query;
        std::string_view authorization;
        bool             hasContentLength = false;
        size_t           contentLength    = 0;
    };

    // Strict RFC 9112 request-line + header parser rejecting bare CR/LF, obs-fold, smuggling, and TE.
    inline HttpHeadStatus ParseHttpRequestHead(std::string_view headerBlock, ParsedHttpHead &out)
    {
        out = {};
        if (headerBlock.empty()) {
            return HttpHeadStatus::Malformed;
        }

        const size_t           lineEnd     = headerBlock.find("\r\n");
        const std::string_view requestLine = lineEnd == std::string_view::npos ? headerBlock : headerBlock.substr(0, lineEnd);
        if (requestLine.find('\r') != std::string_view::npos || requestLine.find('\n') != std::string_view::npos) {
            return HttpHeadStatus::Malformed;
        }

        const size_t sp1 = requestLine.find(' ');
        if (sp1 == std::string_view::npos || sp1 == 0u) {
            return HttpHeadStatus::Malformed;
        }
        const size_t sp2 = requestLine.find(' ', sp1 + 1u);
        if (sp2 == std::string_view::npos || sp2 <= sp1 + 1u) {
            return HttpHeadStatus::Malformed;
        }

        const std::string_view method  = requestLine.substr(0, sp1);
        const std::string_view target  = requestLine.substr(sp1 + 1u, sp2 - (sp1 + 1u));
        const std::string_view version = requestLine.substr(sp2 + 1u);
        if (version != "HTTP/1.1" && version != "HTTP/1.0") {
            return HttpHeadStatus::Malformed;
        }
        if (target.empty() || target.front() != '/') {
            return HttpHeadStatus::Malformed;
        }
        for (char c : method) {
            if (!IsTokenChar(static_cast<unsigned char>(c))) {
                return HttpHeadStatus::Malformed;
            }
        }

        out.method     = method;
        const size_t q = target.find('?');
        if (q == std::string_view::npos) {
            out.path = target;
        } else {
            out.path  = target.substr(0, q);
            out.query = target.substr(q + 1u);
        }

        if (lineEnd == std::string_view::npos) {
            return HttpHeadStatus::Ok;
        }

        bool   sawAuth = false;
        size_t pos     = lineEnd + 2u;
        while (pos < headerBlock.size()) {
            const size_t           next   = headerBlock.find("\r\n", pos);
            const std::string_view line   = next == std::string_view::npos ? headerBlock.substr(pos)
                                                                           : headerBlock.substr(pos, next - pos);
            if (line.find('\r') != std::string_view::npos || line.find('\n') != std::string_view::npos) {
                return HttpHeadStatus::Malformed;
            }
            const size_t colon = line.find(':');
            if (colon == std::string_view::npos || colon == 0u) {
                return HttpHeadStatus::Malformed;
            }
            const std::string_view name = line.substr(0, colon);
            // RFC 9112 Section 5.1: no whitespace allowed in field-name or before ':'.
            for (char c : name) {
                if (!IsTokenChar(static_cast<unsigned char>(c))) {
                    return HttpHeadStatus::Malformed;
                }
            }
            const std::string_view value = TrimAscii(line.substr(colon + 1u));

            if (EqualsIgnoreCaseAscii(name, "Transfer-Encoding")) {
                return HttpHeadStatus::UnsupportedTransferEncoding;
            }
            if (EqualsIgnoreCaseAscii(name, "Content-Length")) {
                uint64_t parsedLen = 0;
                if (!ParseU64(value, parsedLen) || parsedLen > static_cast<uint64_t>(SIZE_MAX)) {
                    return HttpHeadStatus::InvalidContentLength;
                }
                const size_t len = static_cast<size_t>(parsedLen);
                if (out.hasContentLength && out.contentLength != len) {
                    return HttpHeadStatus::InvalidContentLength;
                }
                out.hasContentLength = true;
                out.contentLength    = len;
            } else if (EqualsIgnoreCaseAscii(name, "Authorization")) {
                if (sawAuth) {
                    return HttpHeadStatus::Malformed;
                }
                sawAuth           = true;
                out.authorization = value;
            }

            if (next == std::string_view::npos) {
                break;
            }
            pos = next + 2u;
        }
        return HttpHeadStatus::Ok;
    }

} // namespace sky::net::http_detail
