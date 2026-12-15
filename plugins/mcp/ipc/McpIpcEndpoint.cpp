//
// Created on 2026/12/15.
//

#include <mcp_ipc/McpIpc.h>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <fstream>
#include <sstream>

namespace sky::mcp {
namespace {

    void AddStr(rapidjson::Value &obj, const char *key, std::string_view val, rapidjson::Document::AllocatorType &alloc)
    {
        rapidjson::Value v;
        v.SetString(val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(rapidjson::StringRef(key), v, alloc);
    }

} // namespace

    bool SaveMcpEndpointFile(const std::filesystem::path &targetPath, const McpEndpointInfo &info)
    {
        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        doc.AddMember("protocolVersion", info.protocolVersion, alloc);
        AddStr(doc, "transport", info.transport, alloc);
        AddStr(doc, "endpoint", info.endpoint, alloc);
        AddStr(doc, "token", info.token, alloc);
        doc.AddMember("pid", info.pid, alloc);
        AddStr(doc, "hostApp", info.hostApp, alloc);
        AddStr(doc, "maxTier", info.maxTier, alloc);

        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        doc.Accept(writer);
        return WritePrivateFileAtomic(targetPath, std::string_view(buf.GetString(), buf.GetSize()));
    }

    bool LoadMcpEndpointFile(const std::filesystem::path &targetPath, McpEndpointInfo &outInfo, bool requireAlivePid)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(targetPath, ec) || ec) {
            return false;
        }
        std::ifstream in(targetPath, std::ios::binary);
        if (!in.is_open()) {
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string text = ss.str();

        rapidjson::Document doc;
        doc.Parse(text.c_str(), text.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return false;
        }
        if (!doc.HasMember("protocolVersion") || !doc["protocolVersion"].IsUint() ||
            doc["protocolVersion"].GetUint() != MCP_IPC_PROTOCOL_VERSION) {
            return false;
        }
        if (!doc.HasMember("endpoint") || !doc["endpoint"].IsString() || !doc.HasMember("token") || !doc["token"].IsString()) {
            return false;
        }

        McpEndpointInfo parsed;
        parsed.protocolVersion = doc["protocolVersion"].GetUint();
        parsed.endpoint        = doc["endpoint"].GetString();
        parsed.token           = doc["token"].GetString();
        if (doc.HasMember("transport") && doc["transport"].IsString()) {
            parsed.transport = doc["transport"].GetString();
        }
        if (doc.HasMember("pid") && doc["pid"].IsUint64()) {
            parsed.pid = doc["pid"].GetUint64();
        }
        if (doc.HasMember("hostApp") && doc["hostApp"].IsString()) {
            parsed.hostApp = doc["hostApp"].GetString();
        }
        if (doc.HasMember("maxTier") && doc["maxTier"].IsString()) {
            parsed.maxTier = doc["maxTier"].GetString();
        }
        if (parsed.endpoint.empty() || parsed.token.empty()) {
            return false;
        }
        if (requireAlivePid && parsed.pid > 0 && !IsProcessAlivePortable(parsed.pid)) {
            return false;
        }

        outInfo = std::move(parsed);
        return true;
    }

} // namespace sky::mcp
