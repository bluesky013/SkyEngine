//
// Created on 2026/12/15.
//

#include <mcp_server/McpServer.h>

#include "CoreMcpProvider.h"

#include <core/logger/Logger.h>
#include <mcp/McpRegistry.h>
#include <mcp_ipc/McpIpc.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

static const char *TAG = "McpServer";

namespace sky::mcp {
namespace {

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    constexpr int32_t JSONRPC_PARSE_ERROR      = -32700;
    constexpr int32_t JSONRPC_INVALID_REQUEST  = -32600;
    constexpr int32_t JSONRPC_METHOD_NOT_FOUND = -32601;
    constexpr int32_t JSONRPC_INVALID_PARAMS   = -32602;
    constexpr int32_t JSONRPC_INTERNAL_ERROR   = -32603;
    constexpr int32_t JSONRPC_UNAUTHORIZED     = -32002;
    constexpr int32_t JSONRPC_FORBIDDEN_TIER   = -32003;
    constexpr int32_t JSONRPC_OVERLOADED       = -32004;
    constexpr int32_t JSONRPC_TIMEOUT          = -32005;
    constexpr int32_t JSONRPC_CANCELLED        = -32006;
    constexpr int32_t JSONRPC_NOT_FOUND        = -32007;
    constexpr int32_t JSONRPC_CONFLICT_STATE   = -32008;

    std::atomic<uint64_t> g_endpointSequence{1};

    bool ConstantTimeEquals(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size() || a.empty()) {
            return false;
        }
        unsigned char diff = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
        }
        return diff == 0;
    }

    int32_t MapErrorCodeToJsonRpc(McpErrorCode code)
    {
        switch (code) {
        case McpErrorCode::INVALID_REQUEST:
            return JSONRPC_INVALID_PARAMS;
        case McpErrorCode::UNAUTHORIZED:
            return JSONRPC_UNAUTHORIZED;
        case McpErrorCode::FORBIDDEN_TIER:
            return JSONRPC_FORBIDDEN_TIER;
        case McpErrorCode::NOT_FOUND:
            return JSONRPC_NOT_FOUND;
        case McpErrorCode::CONFLICT_STATE:
            return JSONRPC_CONFLICT_STATE;
        case McpErrorCode::OVERLOADED:
            return JSONRPC_OVERLOADED;
        case McpErrorCode::TIMEOUT:
            return JSONRPC_TIMEOUT;
        case McpErrorCode::CANCELLED:
            return JSONRPC_CANCELLED;
        case McpErrorCode::UNSUPPORTED:
            return JSONRPC_METHOD_NOT_FOUND;
        case McpErrorCode::INTERNAL_ERROR:
        case McpErrorCode::OK:
        case McpErrorCode::END:
        default:
            return JSONRPC_INTERNAL_ERROR;
        }
    }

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

    void AddRequestId(rapidjson::Document &doc, uint64_t requestId, bool hasId)
    {
        auto &alloc = doc.GetAllocator();
        if (hasId) {
            doc.AddMember("id", requestId, alloc);
        } else {
            JsonValue nullId(rapidjson::kNullType);
            doc.AddMember("id", nullId, alloc);
        }
    }

} // namespace

    struct McpServer::QueuedRequest {
        enum class Kind : uint8_t {
            TOOL_CALL,
            RESOURCE_READ,
            END
        };

        Kind        kind      = Kind::TOOL_CALL;
        uint64_t    clientId  = 0;
        uint64_t    requestId = 0;
        std::string nameOrUri;
        std::string argumentsJson;
        uint32_t    timeoutMs = 0;
    };

    struct McpServer::AsyncPendingEntry {
        uint64_t                              token     = 0;
        uint64_t                              clientId  = 0;
        uint64_t                              requestId = 0;
        std::chrono::steady_clock::time_point deadline;
        std::atomic<bool>                     completed{false};
    };

    McpServer::McpServer() = default;

    McpServer::~McpServer()
    {
        Shutdown();
    }

    McpStatus McpServer::Start(const McpServerConfig &inConfig)
    {
        if (running.load(std::memory_order_acquire)) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "McpServer is already running");
        }
        if (!IsValidMcpPermissionTier(static_cast<uint32_t>(inConfig.maxPermissionTier))) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid maxPermissionTier");
        }
        if (inConfig.maxPayloadBytes == 0 || inConfig.maxQueueDepth == 0) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "maxPayloadBytes and maxQueueDepth must be non-zero");
        }

        config = inConfig;
        if (config.defaultRequestTimeoutMs == 0) {
            config.defaultRequestTimeoutMs = 10000u;
        }
        if (config.maxRequestTimeoutMs < config.defaultRequestTimeoutMs) {
            config.maxRequestTimeoutMs = config.defaultRequestTimeoutMs;
        }

        std::string newToken;
        if (!GenerateCryptoRandomTokenHex(newToken)) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to generate CSPRNG bearer token");
        }

        std::string newAddress = config.endpointAddress.empty()
                                     ? MakeDefaultEndpointAddress(g_endpointSequence.fetch_add(1, std::memory_order_acq_rel))
                                     : config.endpointAddress;

        std::string newEndpointFile;
        if (!config.endpointFilePath.empty()) {
            newEndpointFile = config.endpointFilePath;
        } else if (!config.projectRoot.empty()) {
            const std::filesystem::path ep = std::filesystem::path(config.projectRoot) / ".sky" / "mcp-endpoint.json";
            newEndpointFile                = ep.string();
        }

        {
            std::lock_guard<std::mutex> lock(endpointMutex);
            bearerToken             = std::move(newToken);
            resolvedEndpointAddress = std::move(newAddress);
            resolvedEndpointFile    = std::move(newEndpointFile);
        }

        auto *reg = McpRegistry::Get();
        if (config.enableCoreProviders && reg != nullptr) {
            coreProvider = std::make_unique<CoreMcpProvider>(config.hostAppName, config.maxPermissionTier);
            coreProvider->Register(*reg);
        }

        transport = CreatePlatformMcpTransport();
        if (transport == nullptr) {
            Shutdown();
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to create platform MCP transport");
        }

        McpTransportCallbacks cbs;
        cbs.onLine       = [this](uint64_t cid, std::string_view line) { HandleIncomingLine(cid, line); };
        cbs.onOversized  = [this](uint64_t cid) { HandleOversizedLine(cid); };
        cbs.onDisconnect = [this](uint64_t cid) { HandleClientDisconnected(cid); };

        // Mark running before starting the accept thread so fast clients never hit a startup race.
        running.store(true, std::memory_order_release);

        const std::string listenAddress = GetEndpointAddress();
        const auto        status        = transport->Start(listenAddress, config.maxPayloadBytes, std::move(cbs));
        if (!status) {
            running.store(false, std::memory_order_release);
            transport.reset();
            if (coreProvider != nullptr) {
                if (reg != nullptr) {
                    coreProvider->Unregister(*reg);
                }
                coreProvider.reset();
            }
            return status;
        }

        bool published = true;
        std::string failedEndpointPath;
        {
            std::lock_guard<std::mutex> lock(endpointMutex);
            if (!resolvedEndpointFile.empty() && !PublishEndpointFileLocked()) {
                published          = false;
                failedEndpointPath = resolvedEndpointFile;
            }
        }
        if (!published) {
            LOG_E(TAG, "failed to publish MCP endpoint discovery file: %s", failedEndpointPath.c_str());
            Shutdown();
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to publish MCP endpoint discovery file");
        }

        if (reg != nullptr) {
            reg->SetResourceNotifier([this](std::string_view uri) { NotifyResourceUpdated(uri); });
            reg->SetProjectRootHandler([this](std::string_view root) { return UpdateProjectRoot(root); });
        }

        LOG_I(TAG, "MCP server listening on %s (maxTier=%s)",
              listenAddress.c_str(),
              std::string(McpPermissionTierToString(config.maxPermissionTier)).c_str());
        return McpStatus::Success();
    }

    void McpServer::Shutdown()
    {
        const bool wasRunning = running.exchange(false, std::memory_order_acq_rel);

        if (auto *reg = McpRegistry::Get(); reg != nullptr) {
            reg->SetResourceNotifier({});
            reg->SetProjectRootHandler({});
        }

        {
            std::lock_guard<std::mutex> lock(endpointMutex);
            RemoveEndpointFileLocked();
        }

        if (wasRunning) {
            CancelAllPendingRequests();
        }

        if (transport != nullptr) {
            transport->Stop();
        }

        // Sweep any item enqueued between running=false and transport->Stop() completion.
        if (wasRunning) {
            CancelAllPendingRequests();
        }

        transport.reset();

        {
            std::lock_guard<std::mutex> lock(authMutex);
            authenticatedClients.clear();
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            requestQueue.clear();
        }
        {
            std::lock_guard<std::mutex> lock(pendingMutex);
            pendingAsync.clear();
        }

        if (coreProvider != nullptr) {
            if (auto *reg = McpRegistry::Get(); reg != nullptr) {
                coreProvider->Unregister(*reg);
            }
            coreProvider.reset();
        }

        {
            std::lock_guard<std::mutex> lock(endpointMutex);
            bearerToken.clear();
            resolvedEndpointAddress.clear();
            resolvedEndpointFile.clear();
        }
    }

    bool McpServer::IsRunning() const
    {
        return running.load(std::memory_order_acquire);
    }

    size_t McpServer::Pump(double budgetMs)
    {
        if (!running.load(std::memory_order_acquire)) {
            return 0;
        }

        SweepTimedOutPendingRequests();

        const double effectiveBudget = budgetMs >= 0.0 ? budgetMs : config.defaultFrameBudgetMs;
        const auto   startTime       = std::chrono::steady_clock::now();
        size_t       processed       = 0;

        auto *reg = McpRegistry::Get();
        while (running.load(std::memory_order_acquire)) {
            std::unique_ptr<QueuedRequest> req;
            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (requestQueue.empty()) {
                    break;
                }
                req = std::move(requestQueue.front());
                requestQueue.pop_front();
            }
            if (req == nullptr) {
                continue;
            }

            if (reg == nullptr) {
                SendJsonRpcError(req->clientId, req->requestId, true,
                                 McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "McpRegistry unavailable"));
                continue;
            }

            if (req->kind == QueuedRequest::Kind::TOOL_CALL) {
                // Re-resolve handler on the main thread so unregistered providers are never invoked after teardown.
                McpToolDesc    desc;
                McpToolHandler handler;
                if (!reg->FindTool(req->nameOrUri, desc, handler)) {
                    SendJsonRpcError(req->clientId, req->requestId, true,
                                     McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown tool: " + req->nameOrUri));
                } else if (!IsTierAllowed(config.maxPermissionTier, desc.requiredTier)) {
                    SendJsonRpcError(req->clientId, req->requestId, true,
                                     McpStatus::Error(McpErrorCode::FORBIDDEN_TIER,
                                                      "tool '" + desc.name + "' requires tier " +
                                                          std::string(McpPermissionTierToString(desc.requiredTier))));
                } else {
                    const uint32_t requestedMs = req->timeoutMs > 0
                                                     ? req->timeoutMs
                                                     : (desc.timeoutMs > 0 ? desc.timeoutMs : config.defaultRequestTimeoutMs);
                    const uint32_t clampedMs   = std::min<uint32_t>(requestedMs, config.maxRequestTimeoutMs);

                    auto entry       = std::make_shared<AsyncPendingEntry>();
                    entry->token     = nextPendingToken.fetch_add(1, std::memory_order_acq_rel);
                    entry->clientId  = req->clientId;
                    entry->requestId = req->requestId;
                    entry->deadline  = std::chrono::steady_clock::now() + std::chrono::milliseconds(clampedMs);

                    {
                        std::lock_guard<std::mutex> lock(pendingMutex);
                        pendingAsync.emplace(entry->token, entry);
                    }

                    McpToolInvocation inv;
                    inv.requestId     = req->requestId;
                    inv.toolName      = req->nameOrUri;
                    inv.argumentsJson = req->argumentsJson;
                    inv.activeTier    = config.maxPermissionTier;

                    auto continuation = [this, entry](McpToolResult result) {
                        if (entry->completed.exchange(true, std::memory_order_acq_rel)) {
                            return;
                        }
                        {
                            std::lock_guard<std::mutex> lock(pendingMutex);
                            pendingAsync.erase(entry->token);
                        }
                        SendToolResult(entry->clientId, entry->requestId, result);
                    };

                    handler(inv, std::move(continuation));
                }
            } else if (req->kind == QueuedRequest::Kind::RESOURCE_READ) {
                McpResourceDesc                              desc;
                McpResourceHandler                           handler;
                std::unordered_map<std::string, std::string> params;
                if (!reg->ResolveResource(req->nameOrUri, desc, handler, params)) {
                    SendJsonRpcError(req->clientId, req->requestId, true,
                                     McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown resource: " + req->nameOrUri));
                } else if (!IsTierAllowed(config.maxPermissionTier, desc.requiredTier)) {
                    SendJsonRpcError(req->clientId, req->requestId, true,
                                     McpStatus::Error(McpErrorCode::FORBIDDEN_TIER,
                                                      "resource requires tier " +
                                                          std::string(McpPermissionTierToString(desc.requiredTier))));
                } else {
                    McpResourceReadRequest readReq;
                    readReq.requestId  = req->requestId;
                    readReq.uri        = req->nameOrUri;
                    readReq.pathParams = std::move(params);
                    readReq.activeTier = config.maxPermissionTier;

                    const auto res = handler(readReq);
                    SendResourceResult(req->clientId, req->requestId, res);
                }
            }

            ++processed;
            if (effectiveBudget > 0.0) {
                const auto   now     = std::chrono::steady_clock::now();
                const double elapsed = std::chrono::duration<double, std::milli>(now - startTime).count();
                if (elapsed >= effectiveBudget) {
                    break;
                }
            }
        }

        return processed;
    }

    void McpServer::NotifyResourceUpdated(std::string_view uri)
    {
        if (!running.load(std::memory_order_acquire) || transport == nullptr || uri.empty()) {
            return;
        }
        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        AddStr(doc, "jsonrpc", "2.0", alloc);
        AddStr(doc, "method", "notifications/resources/updated", alloc);
        JsonValue params(rapidjson::kObjectType);
        AddStr(params, "uri", uri, alloc);
        doc.AddMember("params", params, alloc);

        const std::string     payload = SerializeJson(doc);
        std::vector<uint64_t> authed;
        {
            std::lock_guard<std::mutex> lock(authMutex);
            authed.assign(authenticatedClients.begin(), authenticatedClients.end());
        }
        for (const uint64_t cid : authed) {
            transport->SendLine(cid, payload);
        }
    }

    bool McpServer::UpdateProjectRoot(std::string_view projectRoot)
    {
        if (!running.load(std::memory_order_acquire)) {
            return false;
        }
        std::lock_guard<std::mutex> lock(endpointMutex);
        RemoveEndpointFileLocked();
        if (projectRoot.empty()) {
            resolvedEndpointFile.clear();
            return true;
        }
        const std::filesystem::path ep = std::filesystem::path(projectRoot) / ".sky" / "mcp-endpoint.json";
        resolvedEndpointFile           = ep.string();
        return PublishEndpointFileLocked();
    }

    std::string McpServer::GetEndpointAddress() const
    {
        std::lock_guard<std::mutex> lock(endpointMutex);
        return resolvedEndpointAddress;
    }

    std::string McpServer::GetEndpointFilePath() const
    {
        std::lock_guard<std::mutex> lock(endpointMutex);
        return resolvedEndpointFile;
    }

    std::string McpServer::GetBearerToken() const
    {
        std::lock_guard<std::mutex> lock(endpointMutex);
        return bearerToken;
    }

    McpPermissionTier McpServer::GetMaxPermissionTier() const
    {
        return config.maxPermissionTier;
    }

    void McpServer::HandleOversizedLine(uint64_t clientId)
    {
        SendJsonRpcError(clientId, 0, false,
                         McpStatus::Error(McpErrorCode::INVALID_REQUEST, "payload exceeds maxPayloadBytes"),
                         JSONRPC_INVALID_REQUEST);
    }

    void McpServer::HandleClientDisconnected(uint64_t clientId)
    {
        std::lock_guard<std::mutex> lock(authMutex);
        authenticatedClients.erase(clientId);
    }

    void McpServer::HandleIncomingLine(uint64_t clientId, std::string_view line)
    {
        if (!running.load(std::memory_order_acquire) || transport == nullptr) {
            return;
        }

        rapidjson::Document doc;
        doc.Parse(line.data(), line.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            SendJsonRpcError(clientId, 0, false,
                             McpStatus::Error(McpErrorCode::INVALID_REQUEST, "malformed JSON request"),
                             JSONRPC_PARSE_ERROR);
            return;
        }

        const bool hasId     = doc.HasMember("id") && doc["id"].IsUint64();
        const uint64_t reqId = hasId ? doc["id"].GetUint64() : 0u;

        if (!doc.HasMember("jsonrpc") || !doc["jsonrpc"].IsString() ||
            std::string_view(doc["jsonrpc"].GetString(), doc["jsonrpc"].GetStringLength()) != "2.0") {
            SendJsonRpcError(clientId, reqId, hasId,
                             McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected jsonrpc '2.0'"),
                             JSONRPC_INVALID_REQUEST);
            return;
        }
        if (!doc.HasMember("method") || !doc["method"].IsString()) {
            SendJsonRpcError(clientId, reqId, hasId,
                             McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing string 'method'"),
                             JSONRPC_INVALID_REQUEST);
            return;
        }
        const std::string_view method(doc["method"].GetString(), doc["method"].GetStringLength());

        // JSON-RPC notifications have no id and require no reply.
        if (!hasId) {
            return;
        }

        const JsonValue *paramsObj = nullptr;
        if (doc.HasMember("params")) {
            if (!doc["params"].IsObject()) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'params' must be a JSON object"),
                                 JSONRPC_INVALID_PARAMS);
                return;
            }
            paramsObj = &doc["params"];
        }

        if (method == "sky/auth") {
            const uint32_t protoVer = (paramsObj != nullptr && paramsObj->HasMember("protocolVersion") &&
                                       (*paramsObj)["protocolVersion"].IsUint())
                                          ? (*paramsObj)["protocolVersion"].GetUint()
                                          : 0u;
            if (protoVer != MCP_IPC_PROTOCOL_VERSION) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::UNSUPPORTED, "unsupported IPC protocolVersion"));
                return;
            }
            const std::string_view suppliedToken =
                (paramsObj != nullptr && paramsObj->HasMember("token") && (*paramsObj)["token"].IsString())
                    ? std::string_view((*paramsObj)["token"].GetString(), (*paramsObj)["token"].GetStringLength())
                    : std::string_view{};
            const std::string expectedToken = GetBearerToken();
            if (!ConstantTimeEquals(suppliedToken, expectedToken)) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::UNAUTHORIZED, "invalid bearer token"));
                return;
            }
            {
                std::lock_guard<std::mutex> lock(authMutex);
                authenticatedClients.insert(clientId);
            }

            rapidjson::Document ack(rapidjson::kObjectType);
            auto               &alloc = ack.GetAllocator();
            AddStr(ack, "jsonrpc", "2.0", alloc);
            ack.AddMember("id", reqId, alloc);
            JsonValue result(rapidjson::kObjectType);
            result.AddMember("protocolVersion", MCP_IPC_PROTOCOL_VERSION, alloc);
            AddStr(result, "engine", "SkyEngine2", alloc);
            AddStr(result, "hostApp", config.hostAppName, alloc);
            result.AddMember("pid", GetCurrentProcessIdPortable(), alloc);
            AddStr(result, "maxTier", McpPermissionTierToString(config.maxPermissionTier), alloc);
            ack.AddMember("result", result, alloc);
            transport->SendLine(clientId, SerializeJson(ack));
            return;
        }

        bool isAuthed = false;
        {
            std::lock_guard<std::mutex> lock(authMutex);
            isAuthed = authenticatedClients.find(clientId) != authenticatedClients.end();
        }
        if (!isAuthed) {
            SendJsonRpcError(clientId, reqId, true,
                             McpStatus::Error(McpErrorCode::UNAUTHORIZED, "authenticate with 'sky/auth' before issuing requests"));
            return;
        }

        if (method == "ping") {
            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            AddStr(resp, "jsonrpc", "2.0", alloc);
            resp.AddMember("id", reqId, alloc);
            JsonValue result(rapidjson::kObjectType);
            resp.AddMember("result", result, alloc);
            transport->SendLine(clientId, SerializeJson(resp));
            return;
        }

        auto *reg = McpRegistry::Get();
        if (reg == nullptr) {
            SendJsonRpcError(clientId, reqId, true,
                             McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "McpRegistry unavailable"));
            return;
        }

        if (method == "tools/list") {
            const auto          list = reg->ListTools();
            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            AddStr(resp, "jsonrpc", "2.0", alloc);
            resp.AddMember("id", reqId, alloc);
            JsonValue result(rapidjson::kObjectType);
            JsonValue arr(rapidjson::kArrayType);
            for (const auto &tool : list) {
                JsonValue item(rapidjson::kObjectType);
                AddStr(item, "name", tool.name, alloc);
                AddStr(item, "description", tool.description, alloc);

                rapidjson::Document schemaDoc;
                schemaDoc.Parse(tool.inputSchemaJson.c_str(), tool.inputSchemaJson.size());
                if (!schemaDoc.HasParseError() && schemaDoc.IsObject()) {
                    JsonValue copied;
                    copied.CopyFrom(schemaDoc, alloc);
                    item.AddMember("inputSchema", copied, alloc);
                } else {
                    JsonValue fallback(rapidjson::kObjectType);
                    AddStr(fallback, "type", "object", alloc);
                    item.AddMember("inputSchema", fallback, alloc);
                }

                JsonValue annotations(rapidjson::kObjectType);
                annotations.AddMember("readOnlyHint", tool.readOnlyHint, alloc);
                annotations.AddMember("destructiveHint", tool.destructiveHint, alloc);
                annotations.AddMember("idempotentHint", tool.idempotentHint, alloc);
                item.AddMember("annotations", annotations, alloc);
                AddStr(item, "x-sky-requiredTier", McpPermissionTierToString(tool.requiredTier), alloc);
                item.AddMember("x-sky-allowed", IsTierAllowed(config.maxPermissionTier, tool.requiredTier), alloc);
                arr.PushBack(item, alloc);
            }
            result.AddMember("tools", arr, alloc);
            resp.AddMember("result", result, alloc);
            transport->SendLine(clientId, SerializeJson(resp));
            return;
        }

        if (method == "resources/list" || method == "resources/templates/list") {
            const bool          wantTemplates = (method == "resources/templates/list");
            const auto          list          = reg->ListResources();
            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            AddStr(resp, "jsonrpc", "2.0", alloc);
            resp.AddMember("id", reqId, alloc);
            JsonValue result(rapidjson::kObjectType);
            JsonValue arr(rapidjson::kArrayType);
            for (const auto &res : list) {
                if (res.isTemplate != wantTemplates) {
                    continue;
                }
                JsonValue item(rapidjson::kObjectType);
                if (res.isTemplate) {
                    AddStr(item, "uriTemplate", res.uri, alloc);
                } else {
                    AddStr(item, "uri", res.uri, alloc);
                }
                AddStr(item, "name", res.name, alloc);
                AddStr(item, "description", res.description, alloc);
                AddStr(item, "mimeType", res.mimeType, alloc);
                arr.PushBack(item, alloc);
            }
            result.AddMember(rapidjson::StringRef(wantTemplates ? "resourceTemplates" : "resources"), arr, alloc);
            resp.AddMember("result", result, alloc);
            transport->SendLine(clientId, SerializeJson(resp));
            return;
        }

        if (method == "tools/call") {
            if (paramsObj == nullptr || !paramsObj->HasMember("name") || !(*paramsObj)["name"].IsString()) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing string 'params.name'"),
                                 JSONRPC_INVALID_PARAMS);
                return;
            }
            const std::string_view toolName((*paramsObj)["name"].GetString(), (*paramsObj)["name"].GetStringLength());

            McpToolDesc    desc;
            McpToolHandler unusedHandler;
            if (!reg->FindTool(toolName, desc, unusedHandler)) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown tool: " + std::string(toolName)));
                return;
            }
            if (!IsTierAllowed(config.maxPermissionTier, desc.requiredTier)) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::FORBIDDEN_TIER,
                                                  "tool '" + desc.name + "' requires tier " +
                                                      std::string(McpPermissionTierToString(desc.requiredTier)) +
                                                      " (active: " +
                                                      std::string(McpPermissionTierToString(config.maxPermissionTier)) + ")"));
                return;
            }

            std::string argsJson = "{}";
            if (paramsObj->HasMember("arguments")) {
                if (!(*paramsObj)["arguments"].IsObject()) {
                    SendJsonRpcError(clientId, reqId, true,
                                     McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'params.arguments' must be a JSON object"),
                                     JSONRPC_INVALID_PARAMS);
                    return;
                }
                argsJson = SerializeValue((*paramsObj)["arguments"]);
            }

            uint32_t timeoutMs = 0;
            if (paramsObj->HasMember("timeoutMs") && (*paramsObj)["timeoutMs"].IsUint()) {
                timeoutMs = (*paramsObj)["timeoutMs"].GetUint();
            }

            auto q           = std::make_unique<QueuedRequest>();
            q->kind          = QueuedRequest::Kind::TOOL_CALL;
            q->clientId      = clientId;
            q->requestId     = reqId;
            q->nameOrUri     = std::string(toolName);
            q->argumentsJson = std::move(argsJson);
            q->timeoutMs     = timeoutMs;

            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (requestQueue.size() >= config.maxQueueDepth) {
                    SendJsonRpcError(clientId, reqId, true,
                                     McpStatus::Error(McpErrorCode::OVERLOADED, "MCP main-thread request queue is full"));
                    return;
                }
                requestQueue.push_back(std::move(q));
            }
            return;
        }

        if (method == "resources/read") {
            if (paramsObj == nullptr || !paramsObj->HasMember("uri") || !(*paramsObj)["uri"].IsString()) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing string 'params.uri'"),
                                 JSONRPC_INVALID_PARAMS);
                return;
            }
            const std::string_view uri((*paramsObj)["uri"].GetString(), (*paramsObj)["uri"].GetStringLength());

            McpResourceDesc                              desc;
            McpResourceHandler                           unusedHandler;
            std::unordered_map<std::string, std::string> unusedParams;
            if (!reg->ResolveResource(uri, desc, unusedHandler, unusedParams)) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown resource: " + std::string(uri)));
                return;
            }
            if (!IsTierAllowed(config.maxPermissionTier, desc.requiredTier)) {
                SendJsonRpcError(clientId, reqId, true,
                                 McpStatus::Error(McpErrorCode::FORBIDDEN_TIER,
                                                  "resource requires tier " +
                                                      std::string(McpPermissionTierToString(desc.requiredTier))));
                return;
            }

            auto q       = std::make_unique<QueuedRequest>();
            q->kind      = QueuedRequest::Kind::RESOURCE_READ;
            q->clientId  = clientId;
            q->requestId = reqId;
            q->nameOrUri = std::string(uri);

            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (requestQueue.size() >= config.maxQueueDepth) {
                    SendJsonRpcError(clientId, reqId, true,
                                     McpStatus::Error(McpErrorCode::OVERLOADED, "MCP main-thread request queue is full"));
                    return;
                }
                requestQueue.push_back(std::move(q));
            }
            return;
        }

        SendJsonRpcError(clientId, reqId, true,
                         McpStatus::Error(McpErrorCode::UNSUPPORTED, "unsupported MCP method: " + std::string(method)),
                         JSONRPC_METHOD_NOT_FOUND);
    }

    void McpServer::SendJsonRpcError(uint64_t         clientId,
                                     uint64_t         requestId,
                                     bool             hasId,
                                     const McpStatus &status,
                                     int32_t          jsonRpcCodeOverride)
    {
        if (transport == nullptr) {
            return;
        }
        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        AddStr(doc, "jsonrpc", "2.0", alloc);
        AddRequestId(doc, requestId, hasId);

        JsonValue err(rapidjson::kObjectType);
        err.AddMember("code", jsonRpcCodeOverride != 0 ? jsonRpcCodeOverride : MapErrorCodeToJsonRpc(status.code), alloc);
        AddStr(err, "message", status.message, alloc);

        JsonValue data(rapidjson::kObjectType);
        AddStr(data, "code", McpErrorCodeToString(status.code), alloc);
        if (!status.detailJson.empty()) {
            rapidjson::Document detailDoc;
            detailDoc.Parse(status.detailJson.c_str(), status.detailJson.size());
            if (!detailDoc.HasParseError()) {
                JsonValue copied;
                copied.CopyFrom(detailDoc, alloc);
                data.AddMember("detail", copied, alloc);
            }
        }
        err.AddMember("data", data, alloc);
        doc.AddMember("error", err, alloc);
        transport->SendLine(clientId, SerializeJson(doc));
    }

    void McpServer::SendToolResult(uint64_t clientId, uint64_t requestId, const McpToolResult &result)
    {
        if (transport == nullptr) {
            return;
        }

        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        AddStr(doc, "jsonrpc", "2.0", alloc);
        doc.AddMember("id", requestId, alloc);

        JsonValue resObj(rapidjson::kObjectType);
        JsonValue contentArr(rapidjson::kArrayType);

        if (!result.status.Ok()) {
            rapidjson::Document errDoc(rapidjson::kObjectType);
            auto               &errAlloc = errDoc.GetAllocator();
            JsonValue           errBody(rapidjson::kObjectType);
            AddStr(errBody, "code", McpErrorCodeToString(result.status.code), errAlloc);
            AddStr(errBody, "message", result.status.message, errAlloc);
            errDoc.AddMember("error", errBody, errAlloc);

            JsonValue block(rapidjson::kObjectType);
            AddStr(block, "type", "text", alloc);
            AddStr(block, "text", SerializeJson(errDoc), alloc);
            contentArr.PushBack(block, alloc);

            resObj.AddMember("content", contentArr, alloc);
            resObj.AddMember("isError", true, alloc);
            doc.AddMember("result", resObj, alloc);
            transport->SendLine(clientId, SerializeJson(doc));
            return;
        }

        if (!result.content.empty()) {
            for (const auto &blk : result.content) {
                JsonValue item(rapidjson::kObjectType);
                if (blk.kind == McpContentKind::IMAGE) {
                    AddStr(item, "type", "image", alloc);
                    AddStr(item, "data", blk.textOrBase64, alloc);
                    AddStr(item, "mimeType", blk.mimeType.empty() ? "image/png" : blk.mimeType, alloc);
                } else if (blk.kind == McpContentKind::RESOURCE_LINK) {
                    AddStr(item, "type", "resource_link", alloc);
                    AddStr(item, "uri", blk.uri, alloc);
                    AddStr(item, "name", blk.textOrBase64.empty() ? blk.uri : blk.textOrBase64, alloc);
                    if (!blk.mimeType.empty()) {
                        AddStr(item, "mimeType", blk.mimeType, alloc);
                    }
                } else {
                    AddStr(item, "type", "text", alloc);
                    AddStr(item, "text", blk.textOrBase64, alloc);
                }
                contentArr.PushBack(item, alloc);
            }
        } else {
            JsonValue item(rapidjson::kObjectType);
            AddStr(item, "type", "text", alloc);
            AddStr(item, "text", !result.contentJson.empty() ? result.contentJson : result.textContent, alloc);
            contentArr.PushBack(item, alloc);
        }

        resObj.AddMember("content", contentArr, alloc);
        if (!result.contentJson.empty()) {
            rapidjson::Document parsed;
            parsed.Parse(result.contentJson.c_str(), result.contentJson.size());
            if (!parsed.HasParseError() && parsed.IsObject()) {
                JsonValue copied;
                copied.CopyFrom(parsed, alloc);
                resObj.AddMember("structuredContent", copied, alloc);
            }
        }
        resObj.AddMember("isError", false, alloc);
        doc.AddMember("result", resObj, alloc);
        transport->SendLine(clientId, SerializeJson(doc));
    }

    void McpServer::SendResourceResult(uint64_t clientId, uint64_t requestId, const McpResourceResult &result)
    {
        if (transport == nullptr) {
            return;
        }
        if (!result.status.Ok()) {
            SendJsonRpcError(clientId, requestId, true, result.status);
            return;
        }

        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        AddStr(doc, "jsonrpc", "2.0", alloc);
        doc.AddMember("id", requestId, alloc);

        JsonValue resObj(rapidjson::kObjectType);
        JsonValue contents(rapidjson::kArrayType);
        JsonValue entry(rapidjson::kObjectType);
        AddStr(entry, "uri", result.uri, alloc);
        AddStr(entry, "mimeType", result.mimeType, alloc);
        if (result.isBinaryBase64) {
            AddStr(entry, "blob", result.content, alloc);
        } else {
            AddStr(entry, "text", result.content, alloc);
        }
        contents.PushBack(entry, alloc);
        resObj.AddMember("contents", contents, alloc);
        doc.AddMember("result", resObj, alloc);
        transport->SendLine(clientId, SerializeJson(doc));
    }

    void McpServer::SweepTimedOutPendingRequests()
    {
        const auto                                      now = std::chrono::steady_clock::now();
        std::vector<std::shared_ptr<AsyncPendingEntry>> expired;
        {
            std::lock_guard<std::mutex> lock(pendingMutex);
            for (auto it = pendingAsync.begin(); it != pendingAsync.end();) {
                if (now >= it->second->deadline) {
                    expired.push_back(it->second);
                    it = pendingAsync.erase(it);
                } else {
                    ++it;
                }
            }
        }
        const auto timeoutResult =
            McpToolResult::FromError(McpStatus::Error(McpErrorCode::TIMEOUT, "MCP tool invocation timed out"));
        for (const auto &entry : expired) {
            if (!entry->completed.exchange(true, std::memory_order_acq_rel)) {
                SendToolResult(entry->clientId, entry->requestId, timeoutResult);
            }
        }
    }

    void McpServer::CancelAllPendingRequests()
    {
        const auto cancelledStatus = McpStatus::Error(McpErrorCode::CANCELLED, "MCP server shutting down");
        const auto cancelledTool   = McpToolResult::FromError(cancelledStatus);

        std::deque<std::unique_ptr<QueuedRequest>> pendingQueued;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            pendingQueued.swap(requestQueue);
        }
        for (const auto &q : pendingQueued) {
            if (q == nullptr) {
                continue;
            }
            if (q->kind == QueuedRequest::Kind::TOOL_CALL) {
                SendToolResult(q->clientId, q->requestId, cancelledTool);
            } else {
                SendJsonRpcError(q->clientId, q->requestId, true, cancelledStatus);
            }
        }

        std::vector<std::shared_ptr<AsyncPendingEntry>> activeEntries;
        {
            std::lock_guard<std::mutex> lock(pendingMutex);
            activeEntries.reserve(pendingAsync.size());
            for (const auto &kv : pendingAsync) {
                activeEntries.push_back(kv.second);
            }
            pendingAsync.clear();
        }
        for (const auto &entry : activeEntries) {
            if (!entry->completed.exchange(true, std::memory_order_acq_rel)) {
                SendToolResult(entry->clientId, entry->requestId, cancelledTool);
            }
        }
    }

    bool McpServer::PublishEndpointFileLocked()
    {
        McpEndpointInfo info;
        info.protocolVersion = MCP_IPC_PROTOCOL_VERSION;
#ifdef _WIN32
        info.transport = "named_pipe";
#else
        info.transport = "unix_socket";
#endif
        info.endpoint = resolvedEndpointAddress;
        info.token    = bearerToken;
        info.pid      = GetCurrentProcessIdPortable();
        info.hostApp  = config.hostAppName;
        info.maxTier  = std::string(McpPermissionTierToString(config.maxPermissionTier));
        return SaveMcpEndpointFile(std::filesystem::path(resolvedEndpointFile), info);
    }

    void McpServer::RemoveEndpointFileLocked()
    {
        if (resolvedEndpointFile.empty()) {
            return;
        }
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(resolvedEndpointFile), ec);
    }

} // namespace sky::mcp
