//
// Created on 2026/12/15.
//

#include <gtest/gtest.h>

#include <core/console/CVar.h>
#include <framework/serialization/SerializationContext.h>
#include <mcp/McpRegistry.h>
#include <mcp_ipc/McpIpc.h>
#include <mcp_server/McpServer.h>
#include <rapidjson/document.h>
#include <script/IScriptBackend.h>
#include <script/ScriptBackendRegistry.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace sky;
using namespace sky::mcp;
using namespace sky::script;

namespace {

    struct McpServerSampleStruct {
        int32_t     level = 7;
        std::string label = "alpha";
    };

    class DummyEvalRuntime final : public IScriptRuntime {
    public:
        explicit DummyEvalRuntime(ScriptBackendDesc inDesc) : desc(std::move(inDesc))
        {
        }

        const ScriptBackendDesc &GetDesc() const override
        {
            return desc;
        }

        bool IsInitialized() const override
        {
            return inited;
        }

        ScriptDiagnostic Init(const ScriptRuntimeConfig &) override
        {
            inited = true;
            return ScriptDiagnostic::Success();
        }

        void Shutdown() override
        {
            inited = false;
        }

        ScriptDiagnostic EvalString(std::string_view source, std::string_view) override
        {
            lastSource = std::string(source);
            if (source == "boom") {
                return ScriptDiagnostic::Error(ScriptErrorCode::RUNTIME_ERROR, "simulated script failure", "<mcp>", 1);
            }
            return ScriptDiagnostic::Success();
        }

        std::string lastSource;

    private:
        ScriptBackendDesc desc;
        bool              inited = false;
    };

    class DummyEvalBackend final : public IScriptBackend {
    public:
        DummyEvalBackend()
            : runtime(ScriptBackendDesc{"mocklang", "MockLang", ScriptExecutionModel::INTERPRETED, ScriptCapabilities::EVAL_STRING, {".ml"}})
        {
        }

        const ScriptBackendDesc &GetDesc() const override
        {
            return runtime.GetDesc();
        }

        IScriptRuntime *GetDefaultRuntime() override
        {
            return &runtime;
        }

        DummyEvalRuntime runtime;
    };

    bool ParseJson(const std::string &line, rapidjson::Document &doc)
    {
        doc.Parse(line.c_str(), line.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    std::string MakeAuthRequest(uint64_t id, const std::string &token)
    {
        return std::string(R"({"jsonrpc":"2.0","id":)") + std::to_string(id) +
               R"(,"method":"sky/auth","params":{"protocolVersion":1,"token":")" + token + R"(","clientName":"McpServerTest"}})";
    }

    class McpServerTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            ASSERT_NE(ctx, nullptr);
            ctx->Register<McpServerSampleStruct>("McpServerSampleStruct")
                .Member<&McpServerSampleStruct::level>("level")
                .Member<&McpServerSampleStruct::label>("label");
        }
    };

} // namespace

TEST(McpServerTest, EndpointAuthTierOversizeAndCoreProviderRoundTrips)
{
    CVar<int> testCvar("mcp.test_counter", 12, "Test counter for MCP");

    const auto      tempRoot  = std::filesystem::temp_directory_path() / "sky_mcp_test_ep";
    const auto      tempRoot2 = std::filesystem::temp_directory_path() / "sky_mcp_test_ep2";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::remove_all(tempRoot2, ec);

    McpServerConfig cfg;
    cfg.projectRoot       = tempRoot.string();
    cfg.hostAppName       = "McpServerTestHost";
    cfg.maxPermissionTier = McpPermissionTier::EDITOR_SAFE;
    cfg.maxPayloadBytes   = 2048;

    McpServer server;
    ASSERT_TRUE(server.Start(cfg));
    ASSERT_TRUE(std::filesystem::exists(server.GetEndpointFilePath()));

    // Verify endpoint discovery file round-trips through McpIpc loader.
    McpEndpointInfo epInfo;
    ASSERT_TRUE(LoadMcpEndpointFile(server.GetEndpointFilePath(), epInfo, true));
    EXPECT_EQ(epInfo.protocolVersion, MCP_IPC_PROTOCOL_VERSION);
    EXPECT_EQ(epInfo.endpoint, server.GetEndpointAddress());
    EXPECT_EQ(epInfo.token, server.GetBearerToken());
    EXPECT_EQ(epInfo.maxTier, "EDITOR_SAFE");

    // Switching project root via McpRegistry migrates endpoint discovery file atomically.
    const std::string firstEpFile = server.GetEndpointFilePath();
    ASSERT_TRUE(McpRegistry::Get()->NotifyProjectRootChanged(tempRoot2.string()));
    EXPECT_FALSE(std::filesystem::exists(firstEpFile));
    ASSERT_TRUE(std::filesystem::exists(server.GetEndpointFilePath()));
    ASSERT_TRUE(LoadMcpEndpointFile(server.GetEndpointFilePath(), epInfo, true));
    EXPECT_EQ(epInfo.endpoint, server.GetEndpointAddress());

    std::atomic<bool> stopPump{false};
    std::thread       pumpThread([&]() {
        while (!stopPump.load(std::memory_order_acquire)) {
            server.Pump(5.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    auto client = CreatePlatformMcpClient();
    ASSERT_NE(client, nullptr);
    ASSERT_TRUE(client->Connect(server.GetEndpointAddress(), 2000));

    std::string         respLine;
    rapidjson::Document resp;

    // 1. Pre-auth request rejected with UNAUTHORIZED.
    ASSERT_TRUE(client->SendLine(R"({"jsonrpc":"2.0","id":1,"method":"ping","params":{}})"));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("error"));
    EXPECT_STREQ(resp["error"]["data"]["code"].GetString(), "UNAUTHORIZED");

    // 2. Wrong bearer token rejected with UNAUTHORIZED.
    ASSERT_TRUE(client->SendLine(MakeAuthRequest(2, "deadbeef")));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("error"));
    EXPECT_STREQ(resp["error"]["data"]["code"].GetString(), "UNAUTHORIZED");

    // 3. Valid bearer token authenticates cleanly.
    ASSERT_TRUE(client->SendLine(MakeAuthRequest(3, server.GetBearerToken())));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("result"));
    EXPECT_STREQ(resp["result"]["maxTier"].GetString(), "EDITOR_SAFE");

    // 4. Oversized payload rejected on IO thread with INVALID_REQUEST.
    const std::string oversized(cfg.maxPayloadBytes + 64, 'a');
    ASSERT_TRUE(client->SendLine(oversized));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("error"));
    EXPECT_STREQ(resp["error"]["data"]["code"].GetString(), "INVALID_REQUEST");

    // 5. Tier 3 script_eval rejected at EDITOR_SAFE with FORBIDDEN_TIER.
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"script_eval","arguments":{"language":"mocklang","source":"x=1"}}})"));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("error"));
    EXPECT_STREQ(resp["error"]["data"]["code"].GetString(), "FORBIDDEN_TIER");

    // 6. Tier 0 reflection_describe succeeds with MCP content blocks + structuredContent.
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"reflection_describe","arguments":{"typeName":"McpServerSampleStruct"}}})"));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("result"));
    EXPECT_FALSE(resp["result"]["isError"].GetBool());
    ASSERT_TRUE(resp["result"].HasMember("structuredContent"));
    EXPECT_STREQ(resp["result"]["structuredContent"]["name"].GetString(), "McpServerSampleStruct");
    EXPECT_STREQ(resp["result"]["structuredContent"]["schema"]["properties"]["level"]["type"].GetString(), "integer");

    // 7. Tier 0 cvar_get and resources/read template succeed.
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"cvar_get","arguments":{"name":"mcp.test_counter"}}})"));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("result"));
    EXPECT_STREQ(resp["result"]["structuredContent"]["value"].GetString(), "12");

    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":7,"method":"resources/read","params":{"uri":"sky://reflection/type/McpServerSampleStruct"}})"));
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp.HasMember("result"));
    ASSERT_TRUE(resp["result"]["contents"].IsArray());
    ASSERT_EQ(resp["result"]["contents"].Size(), 1u);
    EXPECT_STREQ(resp["result"]["contents"][0]["uri"].GetString(), "sky://reflection/type/McpServerSampleStruct");

    // 8. Notification push via McpRegistry reaches authenticated client as MCP JSON-RPC notification.
    McpRegistry::Get()->NotifyResourceUpdated("sky://world/hierarchy");
    ASSERT_TRUE(client->ReadLine(respLine, 2000));
    ASSERT_TRUE(ParseJson(respLine, resp));
    EXPECT_STREQ(resp["method"].GetString(), "notifications/resources/updated");
    EXPECT_STREQ(resp["params"]["uri"].GetString(), "sky://world/hierarchy");

    stopPump.store(true, std::memory_order_release);
    pumpThread.join();
    client->Close();

    const std::string epPath = server.GetEndpointFilePath();
    server.Shutdown();
    EXPECT_FALSE(std::filesystem::exists(epPath));
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::remove_all(tempRoot2, ec);
}

TEST(McpServerTest, Tier3ScriptEvalAutoSelectsBackendAndImageContentBlocksSerialize)
{
    CVar<int>        execCvar("mcp.exec_value", 5, "Exec target CVar");
    DummyEvalBackend mockBackend;
    auto            &scriptReg = ScriptBackendRegistry::Get();
    scriptReg.Unregister("mocklang");
    ASSERT_TRUE(scriptReg.Register("mocklang", &mockBackend));

    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    McpToolDesc imgDesc;
    imgDesc.name         = "test_image_tool";
    imgDesc.description  = "Returns an image content block";
    imgDesc.requiredTier = McpPermissionTier::READ_ONLY;
    ASSERT_TRUE(reg->RegisterTool("test.image", imgDesc, [](const McpToolInvocation &, McpContinuation done) {
        done(McpToolResult::OkImage("iVBORw0KGgo=", "image/png", R"({"width":16,"height":16})"));
    }));

    McpServerConfig cfg;
    cfg.maxPermissionTier = McpPermissionTier::SCRIPT_EXEC;

    McpServer server;
    ASSERT_TRUE(server.Start(cfg));

    std::atomic<bool> stopPump{false};
    std::thread       pumpThread([&]() {
        while (!stopPump.load(std::memory_order_acquire)) {
            server.Pump(5.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    auto client = CreatePlatformMcpClient();
    ASSERT_TRUE(client->Connect(server.GetEndpointAddress(), 2000));

    std::string         line;
    rapidjson::Document doc;
    ASSERT_TRUE(client->SendLine(MakeAuthRequest(1, server.GetBearerToken())));
    ASSERT_TRUE(client->ReadLine(line, 2000));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc.HasMember("result"));

    // Console exec updates CVar.
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"console_exec","arguments":{"command":"mcp.exec_value 42"}}})"));
    ASSERT_TRUE(client->ReadLine(line, 2000));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc.HasMember("result"));
    EXPECT_EQ(execCvar.Get(), 42);

    // Tier 3 script_eval without explicit language auto-selects the sole EVAL_STRING backend (no Python hardcode).
    ASSERT_TRUE(client->SendLine(
        R"json({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"script_eval","arguments":{"source":"print(42)"}}})json"));
    ASSERT_TRUE(client->ReadLine(line, 2000));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc.HasMember("result"));
    EXPECT_FALSE(doc["result"]["isError"].GetBool());
    EXPECT_STREQ(doc["result"]["structuredContent"]["language"].GetString(), "mocklang");
    EXPECT_EQ(mockBackend.runtime.lastSource, "print(42)");

    // Image content block serializes as standard MCP image block + metadata text block.
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"test_image_tool","arguments":{}}})"));
    ASSERT_TRUE(client->ReadLine(line, 2000));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc.HasMember("result"));
    ASSERT_EQ(doc["result"]["content"].Size(), 2u);
    EXPECT_STREQ(doc["result"]["content"][0]["type"].GetString(), "image");
    EXPECT_STREQ(doc["result"]["content"][0]["mimeType"].GetString(), "image/png");
    EXPECT_STREQ(doc["result"]["content"][0]["data"].GetString(), "iVBORw0KGgo=");
    EXPECT_STREQ(doc["result"]["content"][1]["type"].GetString(), "text");

    stopPump.store(true, std::memory_order_release);
    pumpThread.join();
    client->Close();
    server.Shutdown();
    reg->UnregisterByOwner("test.image");
    scriptReg.Unregister("mocklang");
}

TEST(McpServerTest, BackpressureTimeoutAndAsyncCancellationOnShutdown)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);

    std::atomic<int> asyncInvoked{0};
    McpToolDesc      asyncDesc;
    asyncDesc.name         = "test_async_hang";
    asyncDesc.description  = "Holds continuation until timeout or shutdown cancels it";
    asyncDesc.requiredTier = McpPermissionTier::READ_ONLY;
    asyncDesc.isAsync      = true;
    asyncDesc.timeoutMs    = 5000;
    ASSERT_TRUE(reg->RegisterTool("test.async", asyncDesc, [&](const McpToolInvocation &, McpContinuation) {
        asyncInvoked.fetch_add(1, std::memory_order_acq_rel);
    }));

    McpServerConfig cfg;
    cfg.maxQueueDepth       = 1;
    cfg.enableCoreProviders = false;
    cfg.maxPermissionTier   = McpPermissionTier::READ_ONLY;

    McpServer server;
    ASSERT_TRUE(server.Start(cfg));

    auto client = CreatePlatformMcpClient();
    ASSERT_TRUE(client->Connect(server.GetEndpointAddress(), 2000));

    std::string         line;
    rapidjson::Document doc;
    ASSERT_TRUE(client->SendLine(MakeAuthRequest(1, server.GetBearerToken())));
    ASSERT_TRUE(client->ReadLine(line, 2000));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc.HasMember("result"));

    // 1. Timeout sweep completes hanging async request when timeoutMs expires.
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"test_async_hang","arguments":{},"timeoutMs":40}})"));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(server.Pump(10.0), 1u);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    server.Pump(10.0);
    ASSERT_TRUE(client->ReadLine(line, 2000));
    ASSERT_TRUE(ParseJson(line, doc));
    EXPECT_EQ(doc["id"].GetUint64(), 9u);
    ASSERT_TRUE(doc["result"]["isError"].GetBool());
    EXPECT_NE(std::string(doc["result"]["content"][0]["text"].GetString()).find("TIMEOUT"), std::string::npos);

    // 2. Queue depth is 1; without pumping, the 2nd request must be rejected with OVERLOADED.
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"test_async_hang","arguments":{}}})"));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    ASSERT_TRUE(client->SendLine(
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"test_async_hang","arguments":{}}})"));

    ASSERT_TRUE(client->ReadLine(line, 2000));
    ASSERT_TRUE(ParseJson(line, doc));
    EXPECT_EQ(doc["id"].GetUint64(), 11u);
    ASSERT_TRUE(doc.HasMember("error"));
    EXPECT_STREQ(doc["error"]["data"]["code"].GetString(), "OVERLOADED");

    // Pump #10 onto main thread so it becomes an in-flight async continuation.
    EXPECT_EQ(server.Pump(10.0), 1u);
    EXPECT_EQ(asyncInvoked.load(std::memory_order_acquire), 2);

    // 3. Shutdown must complete in-flight async request #10 with CANCELLED before closing transport.
    std::thread readerThread([&]() {
        ASSERT_TRUE(client->ReadLine(line, 2000));
    });
    server.Shutdown();
    readerThread.join();

    ASSERT_TRUE(ParseJson(line, doc));
    EXPECT_EQ(doc["id"].GetUint64(), 10u);
    ASSERT_TRUE(doc["result"]["isError"].GetBool());
    EXPECT_NE(std::string(doc["result"]["content"][0]["text"].GetString()).find("CANCELLED"), std::string::npos);

    client->Close();
    reg->UnregisterByOwner("test.async");
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new McpServerTestEnvironment());
    return RUN_ALL_TESTS();
}
