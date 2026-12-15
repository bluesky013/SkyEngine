//
// Created on 2026/12/15.
//

#include <gtest/gtest.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <mcp/McpRegistry.h>
#include <mcp/McpSchemaBuilder.h>
#include <mcp/McpStatus.h>
#include <rapidjson/document.h>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::mcp;

namespace {

    enum class McpTestMode : int8_t {
        IDLE   = 0,
        ACTIVE = 1,
        PAUSED = 2
    };

    struct McpTestNested {
        float x = 0.0f;
        float y = 0.0f;
    };

    struct McpTestRecord {
        McpTestMode                mode       = McpTestMode::IDLE;
        float                      intensity  = 1.0f;
        std::string                assetRef;
        McpTestNested              origin;
        std::vector<int32_t>       counts;
        std::array<float, 3>       rgb        = {1.0f, 1.0f, 1.0f};
        std::optional<std::string> note;
        std::map<std::string, int> weights;
        std::set<std::string>      tags;

        float ComputeGain(float scale) const
        {
            return intensity * scale;
        }
    };

    struct McpTestRecursive {
        std::string                   name;
        std::vector<McpTestRecursive> children;
    };

    class McpTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            ASSERT_NE(ctx, nullptr);

            ctx->Register<McpTestMode>("McpTestMode")
                .Enum(McpTestMode::IDLE, "IDLE")
                .Enum(McpTestMode::ACTIVE, "ACTIVE")
                .Enum(McpTestMode::PAUSED, "PAUSED");

            ctx->Register<McpTestNested>("McpTestNested")
                .Member<&McpTestNested::x>("x")
                .Member<&McpTestNested::y>("y");

            ctx->Register<McpTestRecord>("McpTestRecord")
                .Member<&McpTestRecord::mode>("mode")
                .Member<&McpTestRecord::intensity>("intensity")
                .Property(CommonPropertyKey::LABEL, Any(std::string("Light Intensity")))
                .Property(CommonPropertyKey::TOOLTIP, Any(std::string("Intensity in lux")))
                .Property(CommonPropertyKey::RANGE_MIN, Any(0.0f))
                .Property(CommonPropertyKey::RANGE_MAX, Any(100.0f))
                .Property(CommonPropertyKey::RANGE_STEP, Any(0.5f))
                .Member<&McpTestRecord::assetRef>("assetRef")
                .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("Material")))
                .Member<&McpTestRecord::origin>("origin")
                .Member<&McpTestRecord::counts>("counts")
                .Member<&McpTestRecord::rgb>("rgb")
                .Member<&McpTestRecord::note>("note")
                .Member<&McpTestRecord::weights>("weights")
                .Member<&McpTestRecord::tags>("tags")
                .MemberFunction<&McpTestRecord::ComputeGain>("ComputeGain");

            ctx->Register<McpTestRecursive>("McpTestRecursive")
                .Member<&McpTestRecursive::name>("name")
                .Member<&McpTestRecursive::children>("children");
        }
    };

} // namespace

TEST(McpStatusTest, EnumBoundsRejectEndAndPreserveOutput)
{
    McpErrorCode code = McpErrorCode::NOT_FOUND;
    EXPECT_TRUE(ParseMcpErrorCode(static_cast<uint32_t>(McpErrorCode::UNSUPPORTED), code));
    EXPECT_EQ(code, McpErrorCode::UNSUPPORTED);

    EXPECT_FALSE(ParseMcpErrorCode(static_cast<uint32_t>(McpErrorCode::END), code));
    EXPECT_EQ(code, McpErrorCode::UNSUPPORTED);
    EXPECT_FALSE(ParseMcpErrorCode(999u, code));
    EXPECT_EQ(code, McpErrorCode::UNSUPPORTED);

    McpPermissionTier tier = McpPermissionTier::EDITOR_SAFE;
    EXPECT_TRUE(ParseMcpPermissionTier(static_cast<uint32_t>(McpPermissionTier::SCRIPT_EXEC), tier));
    EXPECT_EQ(tier, McpPermissionTier::SCRIPT_EXEC);

    EXPECT_FALSE(ParseMcpPermissionTier(static_cast<uint32_t>(McpPermissionTier::END), tier));
    EXPECT_EQ(tier, McpPermissionTier::SCRIPT_EXEC);
    EXPECT_FALSE(ParseMcpPermissionTier(42u, tier));
    EXPECT_EQ(tier, McpPermissionTier::SCRIPT_EXEC);

    EXPECT_TRUE(IsTierAllowed(McpPermissionTier::EDITOR_SAFE, McpPermissionTier::READ_ONLY));
    EXPECT_TRUE(IsTierAllowed(McpPermissionTier::EDITOR_SAFE, McpPermissionTier::EDITOR_SAFE));
    EXPECT_FALSE(IsTierAllowed(McpPermissionTier::EDITOR_SAFE, McpPermissionTier::SCRIPT_EXEC));
    EXPECT_FALSE(IsTierAllowed(McpPermissionTier::END, McpPermissionTier::READ_ONLY));
}

TEST(McpRegistryTest, RegistrationDuplicateRejectionTemplateMatchAndOwnerCleanup)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    McpToolDesc toolA;
    toolA.name         = "world_query";
    toolA.description  = "Query world actors";
    toolA.requiredTier = McpPermissionTier::READ_ONLY;

    EXPECT_TRUE(reg->RegisterTool("core", toolA, [](const McpToolInvocation &, McpContinuation done) {
        done(McpToolResult::OkJson("{}"));
    }));
    // Duplicate tool name rejected even from another owner.
    EXPECT_FALSE(reg->RegisterTool("editor", toolA, [](const McpToolInvocation &, McpContinuation done) {
        done(McpToolResult::OkJson("{}"));
    }));

    // Invalid tier rejected.
    McpToolDesc badTierTool = toolA;
    badTierTool.name         = "bad_tier";
    badTierTool.requiredTier = McpPermissionTier::END;
    EXPECT_FALSE(reg->RegisterTool("core", badTierTool, [](const McpToolInvocation &, McpContinuation done) {
        done(McpToolResult::OkJson("{}"));
    }));

    McpResourceDesc resExact;
    resExact.uri  = "sky://engine/info";
    resExact.name = "Engine Info";
    EXPECT_TRUE(reg->RegisterResource("core", resExact, [](const McpResourceReadRequest &req) {
        return McpResourceResult::Ok(req.uri, R"({"ok":true})");
    }));

    McpResourceDesc resTemplate;
    resTemplate.uri        = "sky://reflection/type/{name}";
    resTemplate.isTemplate = true;
    resTemplate.name       = "Reflection Type";
    EXPECT_TRUE(reg->RegisterResource("editor", resTemplate, [](const McpResourceReadRequest &req) {
        return McpResourceResult::Ok(req.uri, R"({"matched":true})");
    }));

    McpResourceDesc                              matchedDesc;
    McpResourceHandler                           matchedHandler;
    std::unordered_map<std::string, std::string> params;
    ASSERT_TRUE(reg->ResolveResource("sky://reflection/type/TransformComponent", matchedDesc, matchedHandler, params));
    EXPECT_EQ(matchedDesc.uri, "sky://reflection/type/{name}");
    ASSERT_EQ(params.size(), 1u);
    EXPECT_EQ(params["name"], "TransformComponent");

    // Multi-segment tail does not match single-segment template parameter.
    EXPECT_FALSE(reg->ResolveResource("sky://reflection/type/a/b", matchedDesc, matchedHandler, params));

    reg->UnregisterByOwner("editor");
    EXPECT_FALSE(reg->ResolveResource("sky://reflection/type/TransformComponent", matchedDesc, matchedHandler, params));
    EXPECT_TRUE(reg->ResolveResource("sky://engine/info", matchedDesc, matchedHandler, params));

    reg->UnregisterByOwner("core");
    EXPECT_TRUE(reg->ListTools().empty());
    EXPECT_TRUE(reg->ListResources().empty());
}

TEST(McpSchemaBuilderTest, GeneratesAccurateSchemaForReflectedStructAndHandlesCycles)
{
    std::string schemaJson;
    ASSERT_TRUE(McpSchemaBuilder::BuildTypeSchemaJson("McpTestRecord", schemaJson));

    rapidjson::Document doc;
    doc.Parse(schemaJson.c_str(), schemaJson.size());
    ASSERT_FALSE(doc.HasParseError());
    ASSERT_TRUE(doc.IsObject());
    EXPECT_STREQ(doc["type"].GetString(), "object");
    ASSERT_TRUE(doc.HasMember("properties"));
    const auto &props = doc["properties"];

    // Enum field
    ASSERT_TRUE(props.HasMember("mode"));
    EXPECT_STREQ(props["mode"]["type"].GetString(), "string");
    ASSERT_TRUE(props["mode"]["enum"].IsArray());
    EXPECT_EQ(props["mode"]["enum"].Size(), 3u);
    EXPECT_EQ(props["mode"]["x-enumValues"]["ACTIVE"].GetInt64(), 1);

    // Numeric range + UI annotations
    ASSERT_TRUE(props.HasMember("intensity"));
    EXPECT_STREQ(props["intensity"]["type"].GetString(), "number");
    EXPECT_STREQ(props["intensity"]["title"].GetString(), "Light Intensity");
    EXPECT_STREQ(props["intensity"]["description"].GetString(), "Intensity in lux");
    EXPECT_DOUBLE_EQ(props["intensity"]["minimum"].GetDouble(), 0.0);
    EXPECT_DOUBLE_EQ(props["intensity"]["maximum"].GetDouble(), 100.0);
    EXPECT_DOUBLE_EQ(props["intensity"]["multipleOf"].GetDouble(), 0.5);

    // Asset type hint
    ASSERT_TRUE(props.HasMember("assetRef"));
    EXPECT_STREQ(props["assetRef"]["x-assetType"].GetString(), "Material");

    // Nested struct + containers
    EXPECT_STREQ(props["origin"]["type"].GetString(), "object");
    EXPECT_STREQ(props["origin"]["properties"]["x"]["type"].GetString(), "number");
    EXPECT_STREQ(props["counts"]["type"].GetString(), "array");
    EXPECT_STREQ(props["counts"]["items"]["type"].GetString(), "integer");
    EXPECT_EQ(props["rgb"]["minItems"].GetUint64(), 3u);
    EXPECT_EQ(props["rgb"]["maxItems"].GetUint64(), 3u);
    ASSERT_TRUE(props["note"]["anyOf"].IsArray());
    EXPECT_STREQ(props["weights"]["type"].GetString(), "object");
    EXPECT_STREQ(props["weights"]["additionalProperties"]["type"].GetString(), "integer");
    EXPECT_TRUE(props["tags"]["uniqueItems"].GetBool());

    // DescribeTypeJson includes member functions
    std::string descJson;
    ASSERT_TRUE(McpSchemaBuilder::DescribeTypeJson("McpTestRecord", descJson));
    rapidjson::Document descDoc;
    descDoc.Parse(descJson.c_str(), descJson.size());
    ASSERT_FALSE(descDoc.HasParseError());
    ASSERT_TRUE(descDoc["functions"].IsArray());
    ASSERT_EQ(descDoc["functions"].Size(), 1u);
    EXPECT_STREQ(descDoc["functions"][0]["name"].GetString(), "ComputeGain");

    // Recursive struct terminates cleanly with x-recursiveRef
    std::string recJson;
    ASSERT_TRUE(McpSchemaBuilder::BuildTypeSchemaJson("McpTestRecursive", recJson));
    rapidjson::Document recDoc;
    recDoc.Parse(recJson.c_str(), recJson.size());
    ASSERT_FALSE(recDoc.HasParseError());
    EXPECT_STREQ(recDoc["properties"]["children"]["items"]["x-recursiveRef"].GetString(), "McpTestRecursive");

    // Unknown type returns NOT_FOUND
    std::string ignored = "keep";
    const auto  missing = McpSchemaBuilder::BuildTypeSchemaJson("NoSuchMcpType", ignored);
    EXPECT_EQ(missing.code, McpErrorCode::NOT_FOUND);
    EXPECT_EQ(ignored, "keep");
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new McpTestEnvironment());
    return RUN_ALL_TESTS();
}
