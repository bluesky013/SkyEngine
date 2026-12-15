//
// Created on 2026/12/15.
//

#include <gtest/gtest.h>

#include <core/console/CVar.h>
#include <framework/serialization/SerializationContext.h>
#include <mcp/McpRegistry.h>
#include <mcp_server/McpServer.h>
#include <rapidjson/document.h>
#include <script/IScriptBackend.h>
#include <script/ScriptBackendRegistry.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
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
            : runtime(ScriptBackendDesc{"mockpy", "MockPy", ScriptExecutionModel::INTERPRETED, ScriptCapabilities::EVAL_STRING, {".mpy"}})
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

    class TestIpcClient {
    public:
        ~TestIpcClient()
        {
            Close();
        }

        bool Connect(const std::string &endpoint)
        {
#ifdef _WIN32
            for (int attempt = 0; attempt < 50; ++attempt) {
                pipe = CreateFileA(endpoint.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (pipe != INVALID_HANDLE_VALUE) {
                    return true;
                }
                if (GetLastError() == ERROR_PIPE_BUSY) {
                    WaitNamedPipeA(endpoint.c_str(), 100);
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
            return false;
#else
            sock = socket(AF_UNIX, SOCK_STREAM, 0);
            if (sock < 0) {
                return false;
            }
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::memcpy(addr.sun_path, endpoint.data(), endpoint.size() + 1);
            for (int attempt = 0; attempt < 50; ++attempt) {
                if (connect(sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            close(sock);
            sock = -1;
            return false;
#endif
        }

        void Close()
        {
#ifdef _WIN32
            if (pipe != INVALID_HANDLE_VALUE) {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
            }
#else
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
#endif
        }

        bool SendLine(std::string_view line)
        {
            std::string framed(line);
            framed.push_back('\n');
            size_t sent = 0;
            while (sent < framed.size()) {
#ifdef _WIN32
                DWORD written = 0;
                if (WriteFile(pipe, framed.data() + sent, static_cast<DWORD>(framed.size() - sent), &written, nullptr) == 0 ||
                    written == 0) {
                    return false;
                }
                sent += written;
#else
                const ssize_t n = write(sock, framed.data() + sent, framed.size() - sent);
                if (n <= 0) {
                    return false;
                }
                sent += static_cast<size_t>(n);
#endif
            }
            return true;
        }

        bool ReadLine(std::string &outLine)
        {
            outLine.clear();
            while (true) {
                const size_t nl = readBuf.find('\n');
                if (nl != std::string::npos) {
                    outLine = readBuf.substr(0, nl);
                    if (!outLine.empty() && outLine.back() == '\r') {
                        outLine.pop_back();
                    }
                    readBuf.erase(0, nl + 1);
                    return true;
                }
                char chunk[4096];
#ifdef _WIN32
                DWORD got = 0;
                if (ReadFile(pipe, chunk, sizeof(chunk), &got, nullptr) == 0 || got == 0) {
                    return false;
                }
                readBuf.append(chunk, got);
#else
                const ssize_t got = read(sock, chunk, sizeof(chunk));
                if (got <= 0) {
                    return false;
                }
                readBuf.append(chunk, static_cast<size_t>(got));
#endif
            }
        }

    private:
#ifdef _WIN32
        HANDLE pipe = INVALID_HANDLE_VALUE;
#else
        int sock = -1;
#endif
        std::string readBuf;
    };

    bool ParseJson(const std::string &line, rapidjson::Document &doc)
    {
        doc.Parse(line.c_str(), line.size());
        return !doc.HasParseError() && doc.IsObject();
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

    const auto tempRoot = std::filesystem::temp_directory_path() / "sky_mcp_test_ep";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);

    McpServerConfig cfg;
    cfg.projectRoot       = tempRoot.string();
    cfg.hostAppName       = "McpServerTestHost";
    cfg.maxPermissionTier = McpPermissionTier::EDITOR_SAFE;
    cfg.maxPayloadBytes   = 2048;

    McpServer server;
    ASSERT_TRUE(server.Start(cfg));
    ASSERT_TRUE(std::filesystem::exists(server.GetEndpointFilePath()));

    // Verify endpoint discovery file contents match active server state.
    {
        std::ifstream epFile(server.GetEndpointFilePath(), std::ios::binary);
        ASSERT_TRUE(epFile.is_open());
        const std::string   epText((std::istreambuf_iterator<char>(epFile)), std::istreambuf_iterator<char>());
        rapidjson::Document epDoc;
        ASSERT_TRUE(ParseJson(epText, epDoc));
        EXPECT_EQ(epDoc["protocolVersion"].GetUint(), 1u);
        EXPECT_STREQ(epDoc["endpoint"].GetString(), server.GetEndpointAddress().c_str());
        EXPECT_STREQ(epDoc["token"].GetString(), server.GetBearerToken().c_str());
        EXPECT_STREQ(epDoc["maxTier"].GetString(), "EDITOR_SAFE");
    }

    // Background main-thread pump simulator.
    std::atomic<bool> stopPump{false};
    std::thread       pumpThread([&]() {
        while (!stopPump.load(std::memory_order_acquire)) {
            server.Pump(5.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    TestIpcClient client;
    ASSERT_TRUE(client.Connect(server.GetEndpointAddress()));

    std::string         respLine;
    rapidjson::Document resp;

    // 1. Pre-auth request rejected with UNAUTHORIZED.
    ASSERT_TRUE(client.SendLine(R"({"id":1,"type":"ping"})"));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    EXPECT_FALSE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["error"]["code"].GetString(), "UNAUTHORIZED");

    // 2. Wrong bearer token rejected with UNAUTHORIZED.
    ASSERT_TRUE(client.SendLine(R"({"id":2,"type":"hello","protocolVersion":1,"token":"deadbeef"})"));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    EXPECT_FALSE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["error"]["code"].GetString(), "UNAUTHORIZED");

    // 3. Valid bearer token authenticates cleanly.
    const std::string helloValid =
        std::string("{\"id\":3,\"type\":\"hello\",\"protocolVersion\":1,\"token\":\"") + server.GetBearerToken() + "\"}";
    ASSERT_TRUE(client.SendLine(helloValid));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    EXPECT_TRUE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["type"].GetString(), "hello_ack");
    EXPECT_STREQ(resp["maxTier"].GetString(), "EDITOR_SAFE");

    // 4. Oversized payload rejected on IO thread with INVALID_REQUEST.
    const std::string oversized(cfg.maxPayloadBytes + 64, 'a');
    ASSERT_TRUE(client.SendLine(oversized));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    EXPECT_FALSE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["error"]["code"].GetString(), "INVALID_REQUEST");

    // 5. Tier 3 script_eval rejected at EDITOR_SAFE with FORBIDDEN_TIER.
    ASSERT_TRUE(client.SendLine(
        R"({"id":4,"type":"tools/call","name":"script_eval","arguments":{"language":"mockpy","source":"x=1"}})"));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    EXPECT_FALSE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["error"]["code"].GetString(), "FORBIDDEN_TIER");

    // 6. Tier 0 reflection_describe succeeds on main thread.
    ASSERT_TRUE(client.SendLine(
        R"({"id":5,"type":"tools/call","name":"reflection_describe","arguments":{"typeName":"McpServerSampleStruct"}})"));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["result"]["data"]["name"].GetString(), "McpServerSampleStruct");
    EXPECT_STREQ(resp["result"]["data"]["schema"]["properties"]["level"]["type"].GetString(), "integer");

    // 7. Tier 0 cvar_get and resources/read template succeed.
    ASSERT_TRUE(client.SendLine(R"({"id":6,"type":"tools/call","name":"cvar_get","arguments":{"name":"mcp.test_counter"}})"));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["result"]["data"]["value"].GetString(), "12");

    ASSERT_TRUE(client.SendLine(R"({"id":7,"type":"resources/read","uri":"sky://reflection/type/McpServerSampleStruct"})"));
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    ASSERT_TRUE(resp["ok"].GetBool());
    EXPECT_STREQ(resp["result"]["uri"].GetString(), "sky://reflection/type/McpServerSampleStruct");

    // 8. Notification push reaches authenticated client.
    server.NotifyResourceUpdated("sky://world/hierarchy");
    ASSERT_TRUE(client.ReadLine(respLine));
    ASSERT_TRUE(ParseJson(respLine, resp));
    EXPECT_STREQ(resp["type"].GetString(), "notification");
    EXPECT_STREQ(resp["method"].GetString(), "resources/updated");
    EXPECT_STREQ(resp["params"]["uri"].GetString(), "sky://world/hierarchy");

    stopPump.store(true, std::memory_order_release);
    pumpThread.join();
    client.Close();

    const std::string epPath = server.GetEndpointFilePath();
    server.Shutdown();
    EXPECT_FALSE(std::filesystem::exists(epPath));
    std::filesystem::remove_all(tempRoot, ec);
}

TEST(McpServerTest, Tier3ScriptEvalAndConsoleExecWorkWhenOptedIn)
{
    CVar<int>        execCvar("mcp.exec_value", 5, "Exec target CVar");
    DummyEvalBackend mockBackend;
    auto            &scriptReg = ScriptBackendRegistry::Get();
    scriptReg.Unregister("mockpy");
    ASSERT_TRUE(scriptReg.Register("mockpy", &mockBackend));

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

    TestIpcClient client;
    ASSERT_TRUE(client.Connect(server.GetEndpointAddress()));

    std::string         line;
    rapidjson::Document doc;
    const std::string   helloMsg =
        std::string("{\"id\":1,\"type\":\"hello\",\"protocolVersion\":1,\"token\":\"") + server.GetBearerToken() + "\"}";
    ASSERT_TRUE(client.SendLine(helloMsg));
    ASSERT_TRUE(client.ReadLine(line));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc["ok"].GetBool());

    // Console exec updates CVar.
    ASSERT_TRUE(client.SendLine(
        R"({"id":2,"type":"tools/call","name":"console_exec","arguments":{"command":"mcp.exec_value 42"}})"));
    ASSERT_TRUE(client.ReadLine(line));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc["ok"].GetBool());
    EXPECT_EQ(execCvar.Get(), 42);

    // Tier 3 script_eval routes through ScriptBackendRegistry without linking any script plugin.
    ASSERT_TRUE(client.SendLine(
        R"json({"id":3,"type":"tools/call","name":"script_eval","arguments":{"language":"mockpy","source":"print(42)"}})json"));
    ASSERT_TRUE(client.ReadLine(line));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc["ok"].GetBool());
    EXPECT_TRUE(doc["result"]["data"]["ok"].GetBool());
    EXPECT_EQ(mockBackend.runtime.lastSource, "print(42)");

    stopPump.store(true, std::memory_order_release);
    pumpThread.join();
    client.Close();
    server.Shutdown();
    scriptReg.Unregister("mockpy");
}

TEST(McpServerTest, BackpressureAndAsyncCancellationOnShutdown)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);

    std::atomic<int> asyncInvoked{0};
    McpToolDesc      asyncDesc;
    asyncDesc.name         = "test_async_hang";
    asyncDesc.description  = "Holds continuation until shutdown cancels it";
    asyncDesc.requiredTier = McpPermissionTier::READ_ONLY;
    asyncDesc.isAsync      = true;
    ASSERT_TRUE(reg->RegisterTool("test.async", asyncDesc, [&](const McpToolInvocation &, McpContinuation) {
        // Intentionally do not invoke continuation to verify Shutdown() cancellation.
        asyncInvoked.fetch_add(1, std::memory_order_acq_rel);
    }));

    McpServerConfig cfg;
    cfg.maxQueueDepth       = 1;
    cfg.enableCoreProviders = false;
    cfg.maxPermissionTier   = McpPermissionTier::READ_ONLY;

    McpServer server;
    ASSERT_TRUE(server.Start(cfg));

    TestIpcClient client;
    ASSERT_TRUE(client.Connect(server.GetEndpointAddress()));

    std::string         line;
    rapidjson::Document doc;
    const std::string   helloMsg =
        std::string("{\"id\":1,\"type\":\"hello\",\"protocolVersion\":1,\"token\":\"") + server.GetBearerToken() + "\"}";
    ASSERT_TRUE(client.SendLine(helloMsg));
    ASSERT_TRUE(client.ReadLine(line));
    ASSERT_TRUE(ParseJson(line, doc));
    ASSERT_TRUE(doc["ok"].GetBool());

    // Queue depth is 1; without pumping, the 2nd request must be rejected with OVERLOADED.
    ASSERT_TRUE(client.SendLine(R"({"id":10,"type":"tools/call","name":"test_async_hang","arguments":{}})"));
    // Wait briefly so IO thread enqueues #10 before #11 arrives.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    ASSERT_TRUE(client.SendLine(R"({"id":11,"type":"tools/call","name":"test_async_hang","arguments":{}})"));

    ASSERT_TRUE(client.ReadLine(line));
    ASSERT_TRUE(ParseJson(line, doc));
    EXPECT_EQ(doc["id"].GetUint64(), 11u);
    EXPECT_FALSE(doc["ok"].GetBool());
    EXPECT_STREQ(doc["error"]["code"].GetString(), "OVERLOADED");

    // Pump #10 onto main thread so it becomes an in-flight async continuation.
    EXPECT_EQ(server.Pump(10.0), 1u);
    EXPECT_EQ(asyncInvoked.load(std::memory_order_acquire), 1);

    // Shutdown must complete in-flight async request #10 with CANCELLED before closing transport.
    std::thread readerThread([&]() {
        ASSERT_TRUE(client.ReadLine(line));
    });
    server.Shutdown();
    readerThread.join();

    ASSERT_TRUE(ParseJson(line, doc));
    EXPECT_EQ(doc["id"].GetUint64(), 10u);
    EXPECT_FALSE(doc["ok"].GetBool());
    EXPECT_STREQ(doc["error"]["code"].GetString(), "CANCELLED");

    client.Close();
    reg->UnregisterByOwner("test.async");
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new McpServerTestEnvironment());
    return RUN_ALL_TESTS();
}
