//
// Created on 2026/12/15.
//

#include "SkyMcpBridge.h"

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <chrono>
#include <iostream>
#include <utility>
#include <vector>

namespace sky::mcp {
namespace {

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    constexpr const char *BRIDGE_NAME          = "sky-engine-mcp";
    constexpr const char *BRIDGE_VERSION       = "0.2.0";
    constexpr const char *MCP_PROTOCOL_VERSION = "2024-11-05";

    constexpr int32_t JSONRPC_PARSE_ERROR      = -32700;
    constexpr int32_t JSONRPC_INVALID_REQUEST  = -32600;
    constexpr int32_t JSONRPC_METHOD_NOT_FOUND = -32601;
    constexpr int32_t JSONRPC_INVALID_PARAMS   = -32602;
    constexpr int32_t JSONRPC_HOST_OFFLINE     = -32001;

    void AddStr(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue v;
        v.SetString(val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(rapidjson::StringRef(key), v, alloc);
    }

    std::string SerializeJson(const rapidjson::Document &doc)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        doc.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    std::string SerializeValue(const JsonValue &val)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        val.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    std::string MakeJsonRpcError(const JsonValue *clientId, int32_t code, std::string_view message)
    {
        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        AddStr(doc, "jsonrpc", "2.0", alloc);
        if (clientId != nullptr) {
            JsonValue copied;
            copied.CopyFrom(*clientId, alloc);
            doc.AddMember("id", copied, alloc);
        } else {
            JsonValue nullId(rapidjson::kNullType);
            doc.AddMember("id", nullId, alloc);
        }
        JsonValue err(rapidjson::kObjectType);
        err.AddMember("code", code, alloc);
        AddStr(err, "message", message, alloc);
        doc.AddMember("error", err, alloc);
        return SerializeJson(doc);
    }

    bool RewriteJsonRpcId(std::string_view rawResponse, const JsonValue &clientId, std::string &outRewritten)
    {
        rapidjson::Document doc;
        doc.Parse(rawResponse.data(), rawResponse.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return false;
        }
        auto     &alloc = doc.GetAllocator();
        JsonValue idCopy;
        idCopy.CopyFrom(clientId, alloc);
        if (doc.HasMember("id")) {
            doc["id"] = idCopy;
        } else {
            doc.AddMember("id", idCopy, alloc);
        }
        outRewritten = SerializeJson(doc);
        return true;
    }

} // namespace

    EngineIpcSession::EngineIpcSession(std::filesystem::path inEndpointFile, NotificationCallback inOnNotification)
        : endpointFile(std::move(inEndpointFile)), onNotification(std::move(inOnNotification))
    {
    }

    EngineIpcSession::~EngineIpcSession()
    {
        Disconnect();
    }

    bool EngineIpcSession::EnsureConnected(std::string &outError, uint32_t connectTimeoutMs)
    {
        McpEndpointInfo ep;
        if (!LoadMcpEndpointFile(endpointFile, ep, true)) {
            Disconnect();
            outError = "SkyEngine MCP endpoint not available at " + endpointFile.string();
            return false;
        }

        const EndpointKey key{ep.endpoint, ep.token, ep.pid};
        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            if (conn != nullptr && conn->IsOpen() && connectedKey == key) {
                return true;
            }
        }

        Disconnect();

        std::shared_ptr<IMcpClientConnection> newConn = CreatePlatformMcpClient();
        if (newConn == nullptr || !newConn->Connect(ep.endpoint, connectTimeoutMs)) {
            outError = "failed to connect to SkyEngine MCP endpoint: " + ep.endpoint;
            return false;
        }

        // Authenticate synchronously before spawning the background reader thread.
        const uint64_t      authId = AllocId();
        rapidjson::Document authReq(rapidjson::kObjectType);
        auto               &alloc = authReq.GetAllocator();
        AddStr(authReq, "jsonrpc", "2.0", alloc);
        authReq.AddMember("id", authId, alloc);
        AddStr(authReq, "method", "sky/auth", alloc);
        JsonValue params(rapidjson::kObjectType);
        params.AddMember("protocolVersion", MCP_IPC_PROTOCOL_VERSION, alloc);
        AddStr(params, "token", ep.token, alloc);
        AddStr(params, "clientName", BRIDGE_NAME, alloc);
        authReq.AddMember("params", params, alloc);

        if (!newConn->SendLine(SerializeJson(authReq))) {
            newConn->Close();
            outError = "failed to send sky/auth handshake";
            return false;
        }

        std::string ackLine;
        if (!newConn->ReadLine(ackLine, connectTimeoutMs)) {
            newConn->Close();
            outError = "SkyEngine MCP handshake failed: EOF or timeout";
            return false;
        }

        rapidjson::Document ackDoc;
        ackDoc.Parse(ackLine.c_str(), ackLine.size());
        if (ackDoc.HasParseError() || !ackDoc.IsObject() || !ackDoc.HasMember("result")) {
            newConn->Close();
            if (!ackDoc.HasParseError() && ackDoc.IsObject() && ackDoc.HasMember("error") &&
                ackDoc["error"].IsObject() && ackDoc["error"].HasMember("message") &&
                ackDoc["error"]["message"].IsString()) {
                outError = std::string("SkyEngine MCP handshake rejected: ") + ackDoc["error"]["message"].GetString();
            } else {
                outError = "SkyEngine MCP handshake rejected";
            }
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            conn         = newConn;
            connectedKey = key;
            readerThread = std::thread([this, newConn]() { ReaderLoop(newConn); });
        }
        return true;
    }

    void EngineIpcSession::Disconnect()
    {
        std::shared_ptr<IMcpClientConnection> oldConn;
        std::thread                           oldReader;
        std::vector<std::shared_ptr<Waiter>>  waiters;
        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            oldConn   = std::move(conn);
            oldReader = std::move(readerThread);
            connectedKey = {};
            waiters.reserve(pending.size());
            for (const auto &kv : pending) {
                waiters.push_back(kv.second);
            }
            pending.clear();
        }

        if (oldConn != nullptr) {
            oldConn->Cancel();
        }
        if (oldReader.joinable() && oldReader.get_id() != std::this_thread::get_id()) {
            oldReader.join();
        } else if (oldReader.joinable()) {
            oldReader.detach();
        }
        if (oldConn != nullptr) {
            oldConn->Close();
        }

        for (const auto &w : waiters) {
            std::lock_guard<std::mutex> wLock(w->mutex);
            w->done = true;
            w->ok   = false;
            w->cv.notify_all();
        }
    }

    bool EngineIpcSession::ForwardRequest(std::string_view method,
                                          std::string_view paramsJson,
                                          std::string     &outResponseLine,
                                          std::string     &outError,
                                          uint32_t         timeoutMs)
    {
        outResponseLine.clear();
        const bool canRetryAfterSend = (method != "tools/call");

        for (int attempt = 0; attempt < 2; ++attempt) {
            bool sent = false;
            if (!EnsureConnected(outError, 2000)) {
                return false;
            }

            const uint64_t reqId = AllocId();
            rapidjson::Document req(rapidjson::kObjectType);
            auto               &alloc = req.GetAllocator();
            AddStr(req, "jsonrpc", "2.0", alloc);
            req.AddMember("id", reqId, alloc);
            AddStr(req, "method", method, alloc);
            if (!paramsJson.empty()) {
                rapidjson::Document pDoc;
                pDoc.Parse(paramsJson.data(), paramsJson.size());
                if (!pDoc.HasParseError() && pDoc.IsObject()) {
                    JsonValue copied;
                    copied.CopyFrom(pDoc, alloc);
                    req.AddMember("params", copied, alloc);
                }
            }

            auto                                  waiter = std::make_shared<Waiter>();
            std::shared_ptr<IMcpClientConnection> activeConn;
            {
                std::lock_guard<std::mutex> lock(sessionMutex);
                activeConn = conn;
                if (activeConn == nullptr) {
                    outError = "IPC connection dropped";
                    if (attempt == 0) {
                        continue;
                    }
                    return false;
                }
                pending.emplace(reqId, waiter);
            }

            const std::string wireLine = SerializeJson(req);
            if (!activeConn->SendLine(wireLine)) {
                {
                    std::lock_guard<std::mutex> lock(sessionMutex);
                    pending.erase(reqId);
                }
                Disconnect();
                outError = "failed to write request to SkyEngine MCP host";
                if (attempt == 0) {
                    continue;
                }
                return false;
            }
            sent = true;

            bool timedOut = false;
            {
                std::unique_lock<std::mutex> wLock(waiter->mutex);
                const bool ready = waiter->cv.wait_for(wLock, std::chrono::milliseconds(timeoutMs),
                                                       [&]() { return waiter->done; });
                timedOut         = !ready;
            }
            {
                std::lock_guard<std::mutex> lock(sessionMutex);
                pending.erase(reqId);
            }

            if (timedOut) {
                Disconnect();
                outError = "timed out waiting for SkyEngine MCP host response";
                return false;
            }
            if (!waiter->ok) {
                Disconnect();
                outError = "SkyEngine MCP host disconnected while handling request";
                if (attempt == 0 && (!sent || canRetryAfterSend)) {
                    continue;
                }
                return false;
            }

            outResponseLine = std::move(waiter->responseLine);
            return true;
        }
        return false;
    }

    uint64_t EngineIpcSession::AllocId()
    {
        std::lock_guard<std::mutex> lock(sessionMutex);
        return nextId++;
    }

    void EngineIpcSession::ReaderLoop(const std::shared_ptr<IMcpClientConnection> &activeConn)
    {
        std::string line;
        while (activeConn->ReadLine(line, 0)) {
            rapidjson::Document doc;
            doc.Parse(line.c_str(), line.size());
            if (doc.HasParseError() || !doc.IsObject()) {
                continue;
            }

            // Server-initiated notification (no id, has method).
            if (!doc.HasMember("id") && doc.HasMember("method") && doc["method"].IsString()) {
                if (onNotification) {
                    onNotification(line);
                }
                continue;
            }

            if (doc.HasMember("id") && doc["id"].IsUint64()) {
                const uint64_t          reqId = doc["id"].GetUint64();
                std::shared_ptr<Waiter> waiter;
                {
                    std::lock_guard<std::mutex> lock(sessionMutex);
                    const auto                  it = pending.find(reqId);
                    if (it != pending.end()) {
                        waiter = it->second;
                    }
                }
                if (waiter != nullptr) {
                    std::lock_guard<std::mutex> wLock(waiter->mutex);
                    waiter->responseLine = std::move(line);
                    waiter->ok           = true;
                    waiter->done         = true;
                    waiter->cv.notify_all();
                }
            }
        }

        std::vector<std::shared_ptr<Waiter>> remaining;
        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            if (conn == activeConn) {
                conn.reset();
                connectedKey = {};
            }
            remaining.reserve(pending.size());
            for (const auto &kv : pending) {
                remaining.push_back(kv.second);
            }
            pending.clear();
        }
        for (const auto &w : remaining) {
            std::lock_guard<std::mutex> wLock(w->mutex);
            w->done = true;
            w->ok   = false;
            w->cv.notify_all();
        }
    }

    SkyMcpStdioBridge::SkyMcpStdioBridge(std::filesystem::path inEndpointFile, WriteLineCallback inWriteLine)
        : writeLine(std::move(inWriteLine)),
          session(std::move(inEndpointFile), [this](std::string_view notif) { EmitLine(notif); })
    {
        if (!writeLine) {
            writeLine = [](std::string_view line) {
                std::cout.write(line.data(), static_cast<std::streamsize>(line.size()));
                std::cout.put('\n');
                std::cout.flush();
            };
        }
    }

    SkyMcpStdioBridge::~SkyMcpStdioBridge()
    {
        session.Disconnect();
    }

    void SkyMcpStdioBridge::EmitLine(std::string_view line)
    {
        std::lock_guard<std::mutex> lock(writeMutex);
        if (writeLine) {
            writeLine(line);
        }
    }

    bool SkyMcpStdioBridge::HandleLine(std::string_view line, std::string &outReply)
    {
        outReply.clear();
        rapidjson::Document doc;
        doc.Parse(line.data(), line.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            outReply = MakeJsonRpcError(nullptr, JSONRPC_PARSE_ERROR, "parse error");
            return true;
        }
        if (!doc.HasMember("jsonrpc") || !doc["jsonrpc"].IsString() ||
            std::string_view(doc["jsonrpc"].GetString(), doc["jsonrpc"].GetStringLength()) != "2.0") {
            outReply = MakeJsonRpcError(doc.HasMember("id") ? &doc["id"] : nullptr, JSONRPC_INVALID_REQUEST,
                                        "invalid JSON-RPC 2.0 message");
            return true;
        }
        if (!doc.HasMember("method") || !doc["method"].IsString()) {
            outReply = MakeJsonRpcError(doc.HasMember("id") ? &doc["id"] : nullptr, JSONRPC_INVALID_REQUEST,
                                        "missing method");
            return true;
        }

        // Notifications have no id and expect no reply.
        if (!doc.HasMember("id") || doc["id"].IsNull()) {
            return false;
        }

        const JsonValue       &clientId = doc["id"];
        const std::string_view method(doc["method"].GetString(), doc["method"].GetStringLength());

        const JsonValue *paramsObj = nullptr;
        if (doc.HasMember("params")) {
            if (!doc["params"].IsObject()) {
                outReply = MakeJsonRpcError(&clientId, JSONRPC_INVALID_PARAMS, "'params' must be an object");
                return true;
            }
            paramsObj = &doc["params"];
        }

        if (method == "initialize") {
            std::string chosenProto = MCP_PROTOCOL_VERSION;
            if (paramsObj != nullptr && paramsObj->HasMember("protocolVersion") &&
                (*paramsObj)["protocolVersion"].IsString() && (*paramsObj)["protocolVersion"].GetStringLength() > 0) {
                chosenProto.assign((*paramsObj)["protocolVersion"].GetString(),
                                   (*paramsObj)["protocolVersion"].GetStringLength());
            }

            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            AddStr(resp, "jsonrpc", "2.0", alloc);
            JsonValue idCopy;
            idCopy.CopyFrom(clientId, alloc);
            resp.AddMember("id", idCopy, alloc);

            JsonValue result(rapidjson::kObjectType);
            AddStr(result, "protocolVersion", chosenProto, alloc);

            JsonValue caps(rapidjson::kObjectType);
            JsonValue toolsCap(rapidjson::kObjectType);
            toolsCap.AddMember("listChanged", false, alloc);
            caps.AddMember("tools", toolsCap, alloc);
            JsonValue resCap(rapidjson::kObjectType);
            resCap.AddMember("subscribe", false, alloc);
            resCap.AddMember("listChanged", false, alloc);
            caps.AddMember("resources", resCap, alloc);
            result.AddMember("capabilities", caps, alloc);

            JsonValue info(rapidjson::kObjectType);
            AddStr(info, "name", BRIDGE_NAME, alloc);
            AddStr(info, "version", BRIDGE_VERSION, alloc);
            result.AddMember("serverInfo", info, alloc);

            resp.AddMember("result", result, alloc);
            outReply = SerializeJson(resp);
            return true;
        }

        if (method == "ping") {
            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            AddStr(resp, "jsonrpc", "2.0", alloc);
            JsonValue idCopy;
            idCopy.CopyFrom(clientId, alloc);
            resp.AddMember("id", idCopy, alloc);
            JsonValue result(rapidjson::kObjectType);
            resp.AddMember("result", result, alloc);
            outReply = SerializeJson(resp);
            return true;
        }

        if (method == "tools/list" || method == "tools/call" || method == "resources/list" ||
            method == "resources/templates/list" || method == "resources/read") {
            const std::string paramsJson = paramsObj != nullptr ? SerializeValue(*paramsObj) : std::string("{}");
            std::string       rawResp;
            std::string       err;
            if (!session.ForwardRequest(method, paramsJson, rawResp, err)) {
                outReply = MakeJsonRpcError(&clientId, JSONRPC_HOST_OFFLINE, err);
                return true;
            }
            if (!RewriteJsonRpcId(rawResp, clientId, outReply)) {
                outReply = MakeJsonRpcError(&clientId, JSONRPC_HOST_OFFLINE, "malformed response from SkyEngine MCP host");
                return true;
            }
            return true;
        }

        outReply = MakeJsonRpcError(&clientId, JSONRPC_METHOD_NOT_FOUND, "unsupported MCP method: " + std::string(method));
        return true;
    }

    int SkyMcpStdioBridge::RunStdio(std::istream &in)
    {
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }
            std::string reply;
            if (HandleLine(line, reply)) {
                EmitLine(reply);
            }
        }
        session.Disconnect();
        return 0;
    }

    std::filesystem::path ResolveMcpEndpointFile(std::string_view projectDir, std::string_view endpointFile)
    {
        if (!endpointFile.empty()) {
            return std::filesystem::weakly_canonical(std::filesystem::path(endpointFile));
        }
        const std::filesystem::path base =
            !projectDir.empty() ? std::filesystem::path(projectDir) : std::filesystem::current_path();
        return std::filesystem::weakly_canonical(base / ".sky" / "mcp-endpoint.json");
    }

} // namespace sky::mcp
