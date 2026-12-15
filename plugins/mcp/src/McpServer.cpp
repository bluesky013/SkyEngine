//
// Created on 2026/12/15.
//

#include <mcp_server/McpServer.h>

#include "CoreMcpProvider.h"
#include "IMcpTransport.h"

#include <core/logger/Logger.h>
#include <mcp/McpRegistry.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static const char *TAG = "McpServer";

namespace sky::mcp {
namespace {

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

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

    bool WriteTextFileAtomic(const std::filesystem::path &targetPath, std::string_view content)
    {
        std::error_code ec;
        if (targetPath.has_parent_path()) {
            std::filesystem::create_directories(targetPath.parent_path(), ec);
            if (ec) {
                return false;
            }
        }

        const auto tempPath = std::filesystem::path(targetPath.string() + ".tmp");
#ifndef _WIN32
        {
            const int fd = open(tempPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd < 0) {
                return false;
            }
            fchmod(fd, 0600);
            size_t written = 0;
            while (written < content.size()) {
                const ssize_t n = write(fd, content.data() + written, content.size() - written);
                if (n <= 0) {
                    close(fd);
                    std::filesystem::remove(tempPath, ec);
                    return false;
                }
                written += static_cast<size_t>(n);
            }
            close(fd);
        }
#else
        {
            std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                return false;
            }
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
            out.flush();
            if (!out.good()) {
                out.close();
                std::filesystem::remove(tempPath, ec);
                return false;
            }
        }
#endif

        // std::filesystem::rename replaces existing files atomically on POSIX and Windows (MoveFileExW).
        std::filesystem::rename(tempPath, targetPath, ec);
        if (ec) {
            std::filesystem::remove(targetPath, ec);
            ec.clear();
            std::filesystem::rename(tempPath, targetPath, ec);
            if (ec) {
                std::filesystem::remove(tempPath, ec);
                return false;
            }
        }
        return true;
    }

} // namespace

    struct McpServer::QueuedRequest {
        enum class Kind : uint8_t {
            TOOL_CALL,
            RESOURCE_READ,
            END
        };

        Kind                                         kind      = Kind::TOOL_CALL;
        uint64_t                                     clientId  = 0;
        uint64_t                                     requestId = 0;
        std::string                                  nameOrUri;
        std::string                                  argumentsJson;
        std::unordered_map<std::string, std::string> pathParams;
        McpToolHandler                               toolHandler;
        McpResourceHandler                           resourceHandler;
    };

    struct McpServer::AsyncPendingEntry {
        uint64_t          token     = 0;
        uint64_t          clientId  = 0;
        uint64_t          requestId = 0;
        std::atomic<bool> completed{false};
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
        if (!GenerateCryptoRandomTokenHex(bearerToken)) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to generate CSPRNG bearer token");
        }

        resolvedEndpointAddress = config.endpointAddress.empty()
                                      ? MakeDefaultEndpointAddress(g_endpointSequence.fetch_add(1, std::memory_order_acq_rel))
                                      : config.endpointAddress;

        if (!config.endpointFilePath.empty()) {
            resolvedEndpointFile = config.endpointFilePath;
        } else if (!config.projectRoot.empty()) {
            const std::filesystem::path ep = std::filesystem::path(config.projectRoot) / ".sky" / "mcp-endpoint.json";
            resolvedEndpointFile           = ep.string();
        } else {
            resolvedEndpointFile.clear();
        }

        if (config.enableCoreProviders) {
            auto *reg = McpRegistry::Get();
            if (reg != nullptr) {
                coreProvider = std::make_unique<CoreMcpProvider>(config.hostAppName, config.maxPermissionTier);
                coreProvider->Register(*reg);
            }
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

        const auto status = transport->Start(resolvedEndpointAddress, config.maxPayloadBytes, std::move(cbs));
        if (!status) {
            running.store(false, std::memory_order_release);
            transport.reset();
            if (coreProvider != nullptr) {
                if (auto *reg = McpRegistry::Get(); reg != nullptr) {
                    coreProvider->Unregister(*reg);
                }
                coreProvider.reset();
            }
            return status;
        }

        if (!resolvedEndpointFile.empty() && !PublishEndpointFile()) {
            LOG_E(TAG, "failed to publish MCP endpoint discovery file: %s", resolvedEndpointFile.c_str());
            Shutdown();
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to publish MCP endpoint discovery file");
        }

        LOG_I(TAG, "MCP server listening on %s (maxTier=%s)",
              resolvedEndpointAddress.c_str(),
              std::string(McpPermissionTierToString(config.maxPermissionTier)).c_str());
        return McpStatus::Success();
    }

    void McpServer::Shutdown()
    {
        const bool wasRunning = running.exchange(false, std::memory_order_acq_rel);
        RemoveEndpointFile();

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

        bearerToken.clear();
        resolvedEndpointAddress.clear();
        resolvedEndpointFile.clear();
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
        const double effectiveBudget = budgetMs >= 0.0 ? budgetMs : config.defaultFrameBudgetMs;
        const auto   startTime       = std::chrono::steady_clock::now();
        size_t       processed       = 0;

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

            if (req->kind == QueuedRequest::Kind::TOOL_CALL) {
                auto entry       = std::make_shared<AsyncPendingEntry>();
                entry->token     = nextPendingToken.fetch_add(1, std::memory_order_acq_rel);
                entry->clientId  = req->clientId;
                entry->requestId = req->requestId;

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

                req->toolHandler(inv, std::move(continuation));
            } else if (req->kind == QueuedRequest::Kind::RESOURCE_READ) {
                McpResourceReadRequest readReq;
                readReq.requestId  = req->requestId;
                readReq.uri        = req->nameOrUri;
                readReq.pathParams = std::move(req->pathParams);
                readReq.activeTier = config.maxPermissionTier;

                const auto res = req->resourceHandler(readReq);
                SendResourceResult(req->clientId, req->requestId, res);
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
        AddStr(doc, "type", "notification", alloc);
        AddStr(doc, "method", "resources/updated", alloc);
        JsonValue params(rapidjson::kObjectType);
        AddStr(params, "uri", uri, alloc);
        doc.AddMember("params", params, alloc);

        const std::string payload = SerializeJson(doc);
        std::vector<uint64_t> authed;
        {
            std::lock_guard<std::mutex> lock(authMutex);
            authed.assign(authenticatedClients.begin(), authenticatedClients.end());
        }
        for (const uint64_t cid : authed) {
            transport->SendLine(cid, payload);
        }
    }

    std::string McpServer::GetEndpointAddress() const
    {
        return resolvedEndpointAddress;
    }

    std::string McpServer::GetEndpointFilePath() const
    {
        return resolvedEndpointFile;
    }

    std::string McpServer::GetBearerToken() const
    {
        return bearerToken;
    }

    McpPermissionTier McpServer::GetMaxPermissionTier() const
    {
        return config.maxPermissionTier;
    }

    void McpServer::HandleOversizedLine(uint64_t clientId)
    {
        SendErrorResponse(clientId, 0, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "payload exceeds maxPayloadBytes"));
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
            SendErrorResponse(clientId, 0, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "malformed JSON request"));
            return;
        }

        uint64_t requestId = 0;
        if (doc.HasMember("id") && doc["id"].IsUint64()) {
            requestId = doc["id"].GetUint64();
        }

        if (!doc.HasMember("type") || !doc["type"].IsString()) {
            SendErrorResponse(clientId, requestId, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing string 'type'"));
            return;
        }
        const std::string_view msgType(doc["type"].GetString(), doc["type"].GetStringLength());

        if (msgType == "hello") {
            const uint32_t protoVer = (doc.HasMember("protocolVersion") && doc["protocolVersion"].IsUint())
                                          ? doc["protocolVersion"].GetUint()
                                          : 0u;
            if (protoVer != 1u) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::UNSUPPORTED, "unsupported IPC protocolVersion"));
                return;
            }
            const std::string_view suppliedToken =
                (doc.HasMember("token") && doc["token"].IsString())
                    ? std::string_view(doc["token"].GetString(), doc["token"].GetStringLength())
                    : std::string_view{};
            if (!ConstantTimeEquals(suppliedToken, bearerToken)) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::UNAUTHORIZED, "invalid bearer token"));
                return;
            }
            {
                std::lock_guard<std::mutex> lock(authMutex);
                authenticatedClients.insert(clientId);
            }

            rapidjson::Document ack(rapidjson::kObjectType);
            auto               &alloc = ack.GetAllocator();
            ack.AddMember("id", requestId, alloc);
            AddStr(ack, "type", "hello_ack", alloc);
            ack.AddMember("ok", true, alloc);
            ack.AddMember("protocolVersion", 1u, alloc);
            AddStr(ack, "engine", "SkyEngine2", alloc);
            AddStr(ack, "hostApp", config.hostAppName, alloc);
            ack.AddMember("pid", GetCurrentProcessIdPortable(), alloc);
            AddStr(ack, "maxTier", McpPermissionTierToString(config.maxPermissionTier), alloc);
            transport->SendLine(clientId, SerializeJson(ack));
            return;
        }

        bool isAuthed = false;
        {
            std::lock_guard<std::mutex> lock(authMutex);
            isAuthed = authenticatedClients.find(clientId) != authenticatedClients.end();
        }
        if (!isAuthed) {
            SendErrorResponse(clientId, requestId,
                              McpStatus::Error(McpErrorCode::UNAUTHORIZED, "authenticate with 'hello' before issuing requests"));
            return;
        }

        if (msgType == "ping") {
            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            resp.AddMember("id", requestId, alloc);
            resp.AddMember("ok", true, alloc);
            JsonValue result(rapidjson::kObjectType);
            result.AddMember("pong", true, alloc);
            resp.AddMember("result", result, alloc);
            transport->SendLine(clientId, SerializeJson(resp));
            return;
        }

        auto *reg = McpRegistry::Get();
        if (reg == nullptr) {
            SendErrorResponse(clientId, requestId,
                              McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "McpRegistry unavailable"));
            return;
        }

        if (msgType == "tools/list") {
            const auto          list = reg->ListTools();
            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            resp.AddMember("id", requestId, alloc);
            resp.AddMember("ok", true, alloc);
            JsonValue result(rapidjson::kObjectType);
            JsonValue arr(rapidjson::kArrayType);
            for (const auto &tool : list) {
                JsonValue item(rapidjson::kObjectType);
                AddStr(item, "name", tool.name, alloc);
                AddStr(item, "description", tool.description, alloc);
                AddStr(item, "requiredTier", McpPermissionTierToString(tool.requiredTier), alloc);
                item.AddMember("allowed", IsTierAllowed(config.maxPermissionTier, tool.requiredTier), alloc);
                item.AddMember("readOnlyHint", tool.readOnlyHint, alloc);
                item.AddMember("destructiveHint", tool.destructiveHint, alloc);
                item.AddMember("idempotentHint", tool.idempotentHint, alloc);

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
                arr.PushBack(item, alloc);
            }
            result.AddMember("tools", arr, alloc);
            resp.AddMember("result", result, alloc);
            transport->SendLine(clientId, SerializeJson(resp));
            return;
        }

        if (msgType == "resources/list") {
            const auto          list = reg->ListResources();
            rapidjson::Document resp(rapidjson::kObjectType);
            auto               &alloc = resp.GetAllocator();
            resp.AddMember("id", requestId, alloc);
            resp.AddMember("ok", true, alloc);
            JsonValue result(rapidjson::kObjectType);
            JsonValue resourcesArr(rapidjson::kArrayType);
            JsonValue templatesArr(rapidjson::kArrayType);
            for (const auto &res : list) {
                JsonValue item(rapidjson::kObjectType);
                if (res.isTemplate) {
                    AddStr(item, "uriTemplate", res.uri, alloc);
                } else {
                    AddStr(item, "uri", res.uri, alloc);
                }
                AddStr(item, "name", res.name, alloc);
                AddStr(item, "description", res.description, alloc);
                AddStr(item, "mimeType", res.mimeType, alloc);
                AddStr(item, "requiredTier", McpPermissionTierToString(res.requiredTier), alloc);
                if (res.isTemplate) {
                    templatesArr.PushBack(item, alloc);
                } else {
                    resourcesArr.PushBack(item, alloc);
                }
            }
            result.AddMember("resources", resourcesArr, alloc);
            result.AddMember("resourceTemplates", templatesArr, alloc);
            resp.AddMember("result", result, alloc);
            transport->SendLine(clientId, SerializeJson(resp));
            return;
        }

        if (msgType == "tools/call") {
            if (!doc.HasMember("name") || !doc["name"].IsString()) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing string 'name'"));
                return;
            }
            const std::string_view toolName(doc["name"].GetString(), doc["name"].GetStringLength());

            McpToolDesc    desc;
            McpToolHandler handler;
            if (!reg->FindTool(toolName, desc, handler)) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown tool: " + std::string(toolName)));
                return;
            }
            if (!IsTierAllowed(config.maxPermissionTier, desc.requiredTier)) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::FORBIDDEN_TIER,
                                                   "tool '" + desc.name + "' requires tier " +
                                                       std::string(McpPermissionTierToString(desc.requiredTier)) +
                                                       " (active: " +
                                                       std::string(McpPermissionTierToString(config.maxPermissionTier)) + ")"));
                return;
            }

            std::string argsJson = "{}";
            if (doc.HasMember("arguments")) {
                if (!doc["arguments"].IsObject()) {
                    SendErrorResponse(clientId, requestId,
                                      McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'arguments' must be a JSON object"));
                    return;
                }
                argsJson = SerializeValue(doc["arguments"]);
            }

            auto q           = std::make_unique<QueuedRequest>();
            q->kind          = QueuedRequest::Kind::TOOL_CALL;
            q->clientId      = clientId;
            q->requestId     = requestId;
            q->nameOrUri     = std::string(toolName);
            q->argumentsJson = std::move(argsJson);
            q->toolHandler   = std::move(handler);

            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (requestQueue.size() >= config.maxQueueDepth) {
                    SendErrorResponse(clientId, requestId,
                                      McpStatus::Error(McpErrorCode::OVERLOADED, "MCP main-thread request queue is full"));
                    return;
                }
                requestQueue.push_back(std::move(q));
            }
            return;
        }

        if (msgType == "resources/read") {
            if (!doc.HasMember("uri") || !doc["uri"].IsString()) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing string 'uri'"));
                return;
            }
            const std::string_view uri(doc["uri"].GetString(), doc["uri"].GetStringLength());

            McpResourceDesc                              desc;
            McpResourceHandler                           handler;
            std::unordered_map<std::string, std::string> params;
            if (!reg->ResolveResource(uri, desc, handler, params)) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown resource: " + std::string(uri)));
                return;
            }
            if (!IsTierAllowed(config.maxPermissionTier, desc.requiredTier)) {
                SendErrorResponse(clientId, requestId,
                                  McpStatus::Error(McpErrorCode::FORBIDDEN_TIER,
                                                   "resource requires tier " +
                                                       std::string(McpPermissionTierToString(desc.requiredTier))));
                return;
            }

            auto q             = std::make_unique<QueuedRequest>();
            q->kind            = QueuedRequest::Kind::RESOURCE_READ;
            q->clientId        = clientId;
            q->requestId       = requestId;
            q->nameOrUri       = std::string(uri);
            q->pathParams      = std::move(params);
            q->resourceHandler = std::move(handler);

            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (requestQueue.size() >= config.maxQueueDepth) {
                    SendErrorResponse(clientId, requestId,
                                      McpStatus::Error(McpErrorCode::OVERLOADED, "MCP main-thread request queue is full"));
                    return;
                }
                requestQueue.push_back(std::move(q));
            }
            return;
        }

        SendErrorResponse(clientId, requestId,
                          McpStatus::Error(McpErrorCode::UNSUPPORTED, "unsupported message type: " + std::string(msgType)));
    }

    void McpServer::SendErrorResponse(uint64_t clientId, uint64_t requestId, const McpStatus &status)
    {
        if (transport == nullptr) {
            return;
        }
        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        doc.AddMember("id", requestId, alloc);
        doc.AddMember("ok", false, alloc);
        JsonValue err(rapidjson::kObjectType);
        AddStr(err, "code", McpErrorCodeToString(status.code), alloc);
        AddStr(err, "message", status.message, alloc);
        if (!status.detailJson.empty()) {
            rapidjson::Document detailDoc;
            detailDoc.Parse(status.detailJson.c_str(), status.detailJson.size());
            if (!detailDoc.HasParseError()) {
                JsonValue copied;
                copied.CopyFrom(detailDoc, alloc);
                err.AddMember("detail", copied, alloc);
            }
        }
        doc.AddMember("error", err, alloc);
        transport->SendLine(clientId, SerializeJson(doc));
    }

    void McpServer::SendToolResult(uint64_t clientId, uint64_t requestId, const McpToolResult &result)
    {
        if (transport == nullptr) {
            return;
        }
        if (!result.status.Ok()) {
            SendErrorResponse(clientId, requestId, result.status);
            return;
        }

        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        doc.AddMember("id", requestId, alloc);
        doc.AddMember("ok", true, alloc);

        JsonValue resObj(rapidjson::kObjectType);
        AddStr(resObj, "mimeType", result.mimeType, alloc);
        if (!result.contentJson.empty()) {
            rapidjson::Document parsed;
            parsed.Parse(result.contentJson.c_str(), result.contentJson.size());
            if (!parsed.HasParseError()) {
                JsonValue copied;
                copied.CopyFrom(parsed, alloc);
                resObj.AddMember("data", copied, alloc);
            } else {
                AddStr(resObj, "text", result.contentJson, alloc);
            }
        } else {
            AddStr(resObj, "text", result.textContent, alloc);
        }
        doc.AddMember("result", resObj, alloc);
        transport->SendLine(clientId, SerializeJson(doc));
    }

    void McpServer::SendResourceResult(uint64_t clientId, uint64_t requestId, const McpResourceResult &result)
    {
        if (transport == nullptr) {
            return;
        }
        if (!result.status.Ok()) {
            SendErrorResponse(clientId, requestId, result.status);
            return;
        }

        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        doc.AddMember("id", requestId, alloc);
        doc.AddMember("ok", true, alloc);

        JsonValue resObj(rapidjson::kObjectType);
        AddStr(resObj, "uri", result.uri, alloc);
        AddStr(resObj, "mimeType", result.mimeType, alloc);
        if (result.isBinaryBase64) {
            AddStr(resObj, "blob", result.content, alloc);
        } else {
            AddStr(resObj, "text", result.content, alloc);
        }
        doc.AddMember("result", resObj, alloc);
        transport->SendLine(clientId, SerializeJson(doc));
    }

    void McpServer::CancelAllPendingRequests()
    {
        const auto cancelledStatus = McpStatus::Error(McpErrorCode::CANCELLED, "MCP server shutting down");

        std::deque<std::unique_ptr<QueuedRequest>> pendingQueued;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            pendingQueued.swap(requestQueue);
        }
        for (const auto &q : pendingQueued) {
            if (q != nullptr) {
                SendErrorResponse(q->clientId, q->requestId, cancelledStatus);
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
                SendErrorResponse(entry->clientId, entry->requestId, cancelledStatus);
            }
        }
    }

    bool McpServer::PublishEndpointFile()
    {
        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        doc.AddMember("protocolVersion", 1u, alloc);
#ifdef _WIN32
        AddStr(doc, "transport", "named_pipe", alloc);
#else
        AddStr(doc, "transport", "unix_socket", alloc);
#endif
        AddStr(doc, "endpoint", resolvedEndpointAddress, alloc);
        AddStr(doc, "token", bearerToken, alloc);
        doc.AddMember("pid", GetCurrentProcessIdPortable(), alloc);
        AddStr(doc, "hostApp", config.hostAppName, alloc);
        AddStr(doc, "maxTier", McpPermissionTierToString(config.maxPermissionTier), alloc);

        return WriteTextFileAtomic(std::filesystem::path(resolvedEndpointFile), SerializeJson(doc));
    }

    void McpServer::RemoveEndpointFile()
    {
        if (resolvedEndpointFile.empty()) {
            return;
        }
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(resolvedEndpointFile), ec);
    }

} // namespace sky::mcp
