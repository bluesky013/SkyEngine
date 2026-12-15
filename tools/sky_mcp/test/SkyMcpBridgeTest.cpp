//
// Created on 2026/12/15.
//

#include <gtest/gtest.h>

#include "SkyMcpBridge.h"

#include <mcp/McpRegistry.h>
#include <mcp_server/McpServer.h>
#include <rapidjson/document.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace sky::mcp;

namespace {

    bool ParseJson(const std::string &line, rapidjson::Document &doc)
    {
        doc.Parse(line.c_str(), line.size());
        return !doc.HasParseError() && doc.IsObject();
    }

} // namespace

TEST(SkyMcpBridgeTest, InitializeOfflineConnectReconnectAndNotifications)
{
    const auto      tempRoot = std::filesystem::temp_directory_path() / "sky_mcp_bridge_native_test";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    const auto epFile = tempRoot / ".sky" / "mcp-endpoint.json";

    std::mutex               notifMutex;
    std::vector<std::string> emitted;
    SkyMcpStdioBridge        bridge(epFile, [&](std::string_view line) {
        std::lock_guard<std::mutex> lock(notifMutex);
        emitted.emplace_back(line);
    });

    std::string         reply;
    rapidjson::Document doc;

    // 1. initialize & ping work locally even when no engine host is running.
    ASSERT_TRUE(bridge.HandleLine(
        R"({"jsonrpc":"2.0","id":"init-1","method":"initialize","params":{"protocolVersion":"2024-11-05"}})", reply));
    ASSERT_TRUE(ParseJson(reply, doc));
    EXPECT_STREQ(doc["id"].GetString(), "init-1");
    EXPECT_STREQ(doc["result"]["serverInfo"]["name"].GetString(), "sky-engine-mcp");

    ASSERT_TRUE(bridge.HandleLine(R"({"jsonrpc":"2.0","id":2,"method":"ping"})", reply));
    ASSERT_TRUE(ParseJson(reply, doc));
    EXPECT_EQ(doc["id"].GetUint64(), 2u);
    ASSERT_TRUE(doc.HasMember("result"));

    // Notifications produce no reply.
    EXPECT_FALSE(bridge.HandleLine(R"({"jsonrpc":"2.0","method":"notifications/initialized"})", reply));

    // 2. tools/list reports offline error (-32001) while host is stopped.
    ASSERT_TRUE(bridge.HandleLine(R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})", reply));
    ASSERT_TRUE(ParseJson(reply, doc));
    ASSERT_TRUE(doc.HasMember("error"));
    EXPECT_EQ(doc["error"]["code"].GetInt(), -32001);

    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);

    // 3. Start host #1 with a custom tool returning an image block.
    std::string activeTag = "host-1";
    McpToolDesc tagDesc;
    tagDesc.name         = "bridge_host_tag";
    tagDesc.description  = "Returns active host tag and sample image";
    tagDesc.requiredTier = McpPermissionTier::READ_ONLY;
    ASSERT_TRUE(reg->RegisterTool("test.bridge", tagDesc, [&](const McpToolInvocation &, McpContinuation done) {
        done(McpToolResult::OkImage("AAAA", "image/png", std::string(R"({"tag":")") + activeTag + R"("})"));
    }));

    {
        McpServerConfig cfg;
        cfg.projectRoot         = tempRoot.string();
        cfg.enableCoreProviders = false;
        cfg.maxPermissionTier   = McpPermissionTier::READ_ONLY;

        McpServer server1;
        ASSERT_TRUE(server1.Start(cfg));

        std::atomic<bool> stopPump{false};
        std::thread       pump([&]() {
            while (!stopPump.load(std::memory_order_acquire)) {
                server1.Pump(5.0);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        ASSERT_TRUE(bridge.HandleLine(R"({"jsonrpc":"2.0","id":"list-1","method":"tools/list"})", reply));
        ASSERT_TRUE(ParseJson(reply, doc));
        EXPECT_STREQ(doc["id"].GetString(), "list-1");
        ASSERT_TRUE(doc["result"]["tools"].IsArray());
        EXPECT_GE(doc["result"]["tools"].Size(), 1u);

        ASSERT_TRUE(bridge.HandleLine(
            R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"bridge_host_tag","arguments":{}}})", reply));
        ASSERT_TRUE(ParseJson(reply, doc));
        EXPECT_EQ(doc["id"].GetUint64(), 5u);
        ASSERT_FALSE(doc["result"]["isError"].GetBool());
        ASSERT_EQ(doc["result"]["content"].Size(), 2u);
        EXPECT_STREQ(doc["result"]["content"][0]["type"].GetString(), "image");
        EXPECT_STREQ(doc["result"]["content"][0]["data"].GetString(), "AAAA");
        EXPECT_STREQ(doc["result"]["structuredContent"]["tag"].GetString(), "host-1");

        // Verify engine notification push is forwarded through bridge.
        server1.NotifyResourceUpdated("sky://world/hierarchy");
        for (int i = 0; i < 50; ++i) {
            {
                std::lock_guard<std::mutex> lock(notifMutex);
                if (!emitted.empty()) {
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        {
            std::lock_guard<std::mutex> lock(notifMutex);
            ASSERT_FALSE(emitted.empty());
            ASSERT_TRUE(ParseJson(emitted.front(), doc));
            EXPECT_STREQ(doc["method"].GetString(), "notifications/resources/updated");
            EXPECT_STREQ(doc["params"]["uri"].GetString(), "sky://world/hierarchy");
        }

        stopPump.store(true, std::memory_order_release);
        pump.join();
        server1.Shutdown();
    }

    // 4. While host #1 is stopped, bridge stays alive and reports offline.
    ASSERT_TRUE(bridge.HandleLine(R"({"jsonrpc":"2.0","id":6,"method":"tools/list"})", reply));
    ASSERT_TRUE(ParseJson(reply, doc));
    ASSERT_TRUE(doc.HasMember("error"));
    EXPECT_EQ(doc["error"]["code"].GetInt(), -32001);

    // 5. Start host #2 on a fresh endpoint & token: bridge reconnects automatically without restarting session.
    activeTag = "host-2";
    {
        McpServerConfig cfg;
        cfg.projectRoot         = tempRoot.string();
        cfg.enableCoreProviders = false;
        cfg.maxPermissionTier   = McpPermissionTier::READ_ONLY;

        McpServer server2;
        ASSERT_TRUE(server2.Start(cfg));

        std::atomic<bool> stopPump{false};
        std::thread       pump([&]() {
            while (!stopPump.load(std::memory_order_acquire)) {
                server2.Pump(5.0);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        ASSERT_TRUE(bridge.HandleLine(
            R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"bridge_host_tag","arguments":{}}})", reply));
        ASSERT_TRUE(ParseJson(reply, doc));
        EXPECT_EQ(doc["id"].GetUint64(), 7u);
        ASSERT_FALSE(doc["result"]["isError"].GetBool());
        EXPECT_STREQ(doc["result"]["structuredContent"]["tag"].GetString(), "host-2");

        stopPump.store(true, std::memory_order_release);
        pump.join();
        server2.Shutdown();
    }

    reg->UnregisterByOwner("test.bridge");
    std::filesystem::remove_all(tempRoot, ec);
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
