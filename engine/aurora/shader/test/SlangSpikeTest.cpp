//
// Slang spike: compile a mini shader with ParameterBlocks to SPIRV + MSL.
//

#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderFileSystem.h>

#include "SpirvArtifact.h"

#include <core/platform/Platform.h>

#include <gtest/gtest.h>
#include <slang-com-ptr.h>
#include <slang.h>

#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <string>

using namespace sky;
using namespace sky::aurora;

namespace {

    const char *kIdentity = R"(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraFieldAttribute { string path; };
)";

    const std::string kSpikeShader = std::string(kIdentity) + R"(
struct GlobalParams { [AuroraField("viewProj")] float4x4 viewProj; [AuroraField("cameraPos")] float4 cameraPos; };
struct PassParams { [AuroraField("params")] float4 params; };

[AuroraResource(1,0,"fixture/global")] [[vk::binding(0,1)]] ConstantBuffer<GlobalParams> gGlobal;
[AuroraResource(2,0,"fixture/pass")] [[vk::binding(0,2)]] ConstantBuffer<PassParams> gPass;
[AuroraResource(0,0,"fixture/texture")] [[vk::binding(0,0)]] Texture2D<float4> gTex;
[AuroraResource(0,1,"fixture/sampler")] [[vk::binding(1,0)]] SamplerState gSmp;

struct FSOutput { float4 color : SV_Target; };

[shader("fragment")]
FSOutput mainFS(float2 uv : TEXCOORD0)
{
    FSOutput o;
    o.color = gTex.Sample(gSmp, uv) * gPass.params + gGlobal.cameraPos;
    return o;
}
)";

    std::string WordsToText(const std::vector<uint8_t> &data)
    {
        std::string out(data.size(), '\0');
        std::memcpy(out.data(), data.data(), out.size());
        out.erase(out.find_last_not_of('\0') + 1);
        return out;
    }

    std::vector<uint8_t> SpirvBytes(std::initializer_list<uint32_t> words)
    {
        std::vector<uint8_t> bytes;
        for (const auto word : words)
            for (uint32_t i = 0; i < 4; ++i)
                bytes.push_back(static_cast<uint8_t>(word >> (i * 8)));
        return bytes;
    }

    std::vector<uint8_t> SpirvComputeFixture()
    {
        return SpirvBytes({0x07230203,
                           0x00010500,
                           0,
                           6,
                           0,
                           (2u << 16) | 17,
                           1,
                           (3u << 16) | 14,
                           0,
                           1,
                           (5u << 16) | 15,
                           5,
                           4,
                           0x6e69616d,
                           0,
                           (6u << 16) | 16,
                           4,
                           17,
                           1,
                           1,
                           1,
                           (4u << 16) | 5,
                           4,
                           0x6e69616d,
                           0,
                           (2u << 16) | 19,
                           1,
                           (3u << 16) | 33,
                           2,
                           1,
                           (5u << 16) | 54,
                           1,
                           4,
                           0,
                           2,
                           (2u << 16) | 248,
                           5,
                           (1u << 16) | 253,
                           (1u << 16) | 56});
    }

    void ExpectNoSpirvSourceMetadata(const std::vector<uint8_t> &code)
    {
        ASSERT_GE(code.size(), 20u);
        ASSERT_EQ(code.size() % 4, 0u);
        for (size_t offset = 20; offset < code.size();) {
            uint32_t instruction = 0;
            for (uint32_t i = 0; i < 4; ++i)
                instruction |= uint32_t(code[offset + i]) << (i * 8);
            const auto words = instruction >> 16;
            ASSERT_NE(words, 0u);
            ASSERT_LE(words, (code.size() - offset) / 4);
            EXPECT_NE(instruction & 0xffffu, 2u);
            EXPECT_NE(instruction & 0xffffu, 3u);
            offset += words * 4;
        }
    }

} // namespace

TEST(SlangSpikeTest, SpirvFinalizationPreservesEveryNonSourceInstructionAndIsIdempotent)
{
    const auto expected = SpirvComputeFixture();
    auto       code     = expected;
    const auto source   = SpirvBytes({(3u << 16) | 3, 11, 1, (2u << 16) | 2, 0x00637273});
    code.insert(code.begin() + 21 * 4, source.begin(), source.end());
    std::string entry = "previous";
    std::string error;
    ASSERT_TRUE(FinalizeSpirvArtifact(code, ShaderStageFlagBit::CS, entry, error)) << error;
    EXPECT_EQ(code, expected);
    EXPECT_EQ(entry, "main");
    EXPECT_TRUE(error.empty());
    ASSERT_TRUE(FinalizeSpirvArtifact(code, ShaderStageFlagBit::CS, entry, error)) << error;
    EXPECT_EQ(code, expected);
    EXPECT_EQ(entry, "main");
}

TEST(SlangSpikeTest, SpirvFinalizationRejectsMalformedInstructionsWithoutPublishingPartialCode)
{
    const auto valid  = SpirvComputeFixture();
    const auto reject = [](std::vector<uint8_t> code, ShaderStageFlagBit stage = ShaderStageFlagBit::CS) {
        const auto  original = code;
        std::string entry    = "preserved";
        std::string error;
        EXPECT_FALSE(FinalizeSpirvArtifact(code, stage, entry, error));
        EXPECT_EQ(code, original);
        EXPECT_EQ(entry, "preserved");
        EXPECT_FALSE(error.empty());
    };
    reject({valid.begin(), valid.begin() + 19});
    reject({valid.begin(), valid.end() - 1});
    auto badHeader = valid;
    badHeader[0]   = 0;
    reject(badHeader);
    badHeader     = valid;
    badHeader[16] = 1;
    reject(badHeader);
    reject({valid.begin(), valid.begin() + 20});
    reject(valid, ShaderStageFlagBit::VS);
    reject(valid, ShaderStageFlagBit::GFX);
    for (const auto &tail : {
             SpirvBytes({0}),
             SpirvBytes({(4u << 16) | 17, 1}),
             SpirvBytes({(2u << 16) | 3, 11}),
             SpirvBytes({(1u << 16) | 2}),
             SpirvBytes({(2u << 16) | 2, 0x61616161}),
             SpirvBytes({(5u << 16) | 3, 11, 1, 5, 0x61616161}),
             SpirvBytes({(3u << 16) | 15, 5, 4}),
             SpirvBytes({(4u << 16) | 15, 5, 4, 0x61616161}),
             SpirvBytes({(4u << 16) | 15, 5, 4, 0}),
             SpirvBytes({(5u << 16) | 15, 5, 4, 0x6e69616d, 0}),
         }) {
        auto code = valid;
        code.insert(code.end(), tail.begin(), tail.end());
        reject(std::move(code));
    }
}

TEST(SlangSpikeTest, SpirvSourceOmissionHasATargetSpecificProducerPolicy)
{
    ShaderCompilerSlang compiler;
    const auto          spirv = compiler.GetProducerIdentity(ShaderTarget::SPIRV);
    const auto          metal = compiler.GetProducerIdentity(ShaderTarget::MSL);
    EXPECT_FALSE(spirv.version.empty());
    EXPECT_EQ(spirv.compiler, metal.compiler);
    EXPECT_EQ(spirv.version, metal.version);
    EXPECT_EQ(spirv.adapterVersion, metal.adapterVersion);
    EXPECT_NE(spirv.configuration, metal.configuration);
}

TEST(SlangSpikeTest, MetalKeepsLogicalBindingsAndReflectsActualArgumentSlots)
{
    ShaderCompilerSlang compiler;
    ShaderCompileDesc   desc{};
    desc.source = std::string(kIdentity) + R"(
        struct Params { [AuroraField("value")] float4 value; };
        [AuroraResource(1,0,"fixture/slots")] [[vk::binding(0, 1)]] ConstantBuffer<Params> first;
        [AuroraResource(2,0,"fixture/slots")] [[vk::binding(0, 2)]] ConstantBuffer<Params> second;
        [AuroraResource(1,3,"fixture/slots")] [[vk::binding(3, 1)]] ConstantBuffer<Params> unused;
        [AuroraResource(1,4,"fixture/slots")] [[vk::binding(4, 1)]] Texture2D<float4> sampled;
        [AuroraResource(1,5,"fixture/slots")] [[vk::binding(5, 1)]] RWTexture2D<float4> outputImage;
        [AuroraResource(1,7,"fixture/slots")] [[vk::binding(7, 1)]] SamplerState sampler : register(s7, space1);
        [numthreads(1, 1, 1)] void Fill(uint3 id : SV_DispatchThreadID) {
            outputImage[id.xy] = sampled.SampleLevel(sampler, float2(0.5), 0) + first.value + second.value;
        }
    )";
    desc.entry  = "Fill";
    desc.stage  = ShaderStageFlagBit::CS;
    desc.target = ShaderTarget::MSL;
    ShaderCompileResult result;
    ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
    ASSERT_EQ(result.reflection.resources.size(), 5u);
    ASSERT_EQ(result.reflection.nativeBindings.size(), 5u);
    auto slot = [&](uint32_t set, uint32_t binding) {
        for (const auto &native : result.reflection.nativeBindings)
            if (native.set == set && native.binding == binding) {
                EXPECT_EQ(native.stage, ShaderStageFlagBit::CS);
                EXPECT_EQ(native.space, 0u);
                return native.index;
            }
        ADD_FAILURE() << "Missing native slot " << set << ":" << binding;
        return UINT32_MAX;
    };
    const auto source = WordsToText(result.data);
    EXPECT_NE(slot(1, 0), slot(2, 0));
    EXPECT_NE(source.find("[[buffer(" + std::to_string(slot(1, 0)) + ")]]"), std::string::npos);
    EXPECT_NE(source.find("[[buffer(" + std::to_string(slot(2, 0)) + ")]]"), std::string::npos);
    EXPECT_NE(source.find("[[texture(" + std::to_string(slot(1, 5)) + ")]]"), std::string::npos);
    EXPECT_EQ(slot(1, 7), 7u);
    EXPECT_NE(source.find("[[sampler(7)]]"), std::string::npos);
}

TEST(SlangSpikeTest, MetalRejectsNativeRegisterSpaceCollisionsAndAcceptsTargetAllocatedSlots)
{
    const std::string   body = R"(
struct Params { [AuroraField("value")] float4 value; };
[AuroraResource(0,0,"fixture/registers")] [[vk::binding(0,0)]] ConstantBuffer<Params> first FIRST_REGISTER;
[AuroraResource(2,0,"fixture/registers")] [[vk::binding(0,2)]] ConstantBuffer<Params> second SECOND_REGISTER;
float4 VSMain(float2 position : POSITION) : SV_Position { return float4(position, 0, 1) + first.value + second.value; }
)";
    ShaderCompilerSlang compiler;
    ShaderCompileDesc   desc{};
    desc.source = std::string(kIdentity) + "#define FIRST_REGISTER : register(b0, space0)\n#define SECOND_REGISTER : register(b0, space2)\n" + body;
    desc.entry  = "VSMain";
    desc.stage  = ShaderStageFlagBit::VS;
    desc.target = ShaderTarget::SPIRV;
    ShaderCompileResult result;
    ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
    ASSERT_EQ(result.reflection.resources.size(), 2u);
    desc.target = ShaderTarget::MSL;
    EXPECT_FALSE(compiler.Compile(desc, result));
    EXPECT_NE(result.errorInfo.find("Unsupported Metal direct bindings"), std::string::npos) << result.errorInfo;
    EXPECT_TRUE(result.data.empty());
    EXPECT_EQ(result.artifactId, 0u);

    desc.source = std::string(kIdentity) + R"(
#if AURORA_TARGET_DXIL
#define FIRST_REGISTER : register(b0, space0)
#define SECOND_REGISTER : register(b0, space2)
#else
#define FIRST_REGISTER
#define SECOND_REGISTER
#endif
)" + body;
    ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
    ASSERT_EQ(result.reflection.resources.size(), 2u);
    ASSERT_EQ(result.reflection.nativeBindings.size(), 2u);
    const auto &first  = result.reflection.nativeBindings[0];
    const auto &second = result.reflection.nativeBindings[1];
    EXPECT_EQ(first.set, 0u);
    EXPECT_EQ(second.set, 2u);
    EXPECT_EQ(first.space, 0u);
    EXPECT_EQ(second.space, 0u);
    EXPECT_NE(first.index, second.index);
    const auto source = WordsToText(result.data);
    EXPECT_NE(source.find("[[buffer(" + std::to_string(first.index) + ")]]"), std::string::npos);
    EXPECT_NE(source.find("[[buffer(" + std::to_string(second.index) + ")]]"), std::string::npos);
}

TEST(SlangSpikeTest, ResourceShapesArraysAndSamplerKinds)
{
    const std::string   source = std::string(kIdentity) + R"(
        [AuroraResource(0,0,"fixture/shapes")] [[vk::binding(0,0)]] Texture2D<float4> color;
        [AuroraResource(0,1,"fixture/shapes")] [[vk::binding(1,0)]] Texture2DArray<float4> layers;
        [AuroraResource(0,2,"fixture/shapes")] [[vk::binding(2,0)]] Texture2D<uint4> integers;
        [AuroraResource(0,3,"fixture/shapes")] [[vk::binding(3,0)]] Texture2D<float3> rgb;
        [AuroraResource(0,4,"fixture/shapes")] [[vk::binding(4,0)]] Texture2DMS<float4> multisample;
        [AuroraResource(0,5,"fixture/shapes")] [[vk::binding(5,0)]] Texture3D<float4> volume;
        [AuroraResource(0,6,"fixture/shapes")] [[vk::binding(6,0)]] TextureCube<float4> cube;
        [AuroraResource(0,7,"fixture/shapes")] [[vk::binding(7,0)]] Texture2D<float4> descriptors[2];
        [AuroraResource(0,8,"fixture/shapes")] [[vk::binding(8,0)]] Texture2D<float4> oneDescriptor[1];
        [AuroraResource(0,9,"fixture/shapes")] [[vk::binding(9,0)]] Texture2D<float4> unbounded[];
        [AuroraResource(0,10,"fixture/shapes")] [[vk::binding(10,0)]] RWTexture2D<float4> storage;
        [AuroraResource(0,11,"fixture/shapes")] [[vk::binding(11,0)]] StructuredBuffer<float4> buffer;
        [AuroraResource(0,12,"fixture/shapes")] [[vk::binding(12,0)]] SamplerState regular;
        [AuroraResource(0,13,"fixture/shapes")] [[vk::binding(13,0)]] SamplerComparisonState comparison;
    )";
    ShaderCompilerSlang compiler;
    for (auto target : {ShaderTarget::SPIRV, ShaderTarget::DXIL, ShaderTarget::MSL}) {
        ShaderReflection reflection;
        std::string      error;
        ASSERT_TRUE(compiler.ReflectBlocks(source, target, reflection, error)) << error;
        ASSERT_EQ(reflection.declarations.size(), 14u);
        auto resource = [&](const char *name) -> ShaderResource {
            for (const auto &value : reflection.declarations)
                if (value.name == name)
                    return value;
            ADD_FAILURE() << name;
            return {};
        };
        EXPECT_EQ(resource("color").texture.dimension, ShaderTextureDimension::D2);
        EXPECT_EQ(resource("color").texture.scalarType, ShaderScalarType::FLOAT);
        EXPECT_EQ(resource("color").texture.components, 4u);
        EXPECT_FALSE(resource("color").texture.arrayed);
        EXPECT_TRUE(resource("layers").texture.arrayed);
        EXPECT_EQ(resource("integers").texture.scalarType, ShaderScalarType::UINT);
        EXPECT_EQ(resource("rgb").texture.components, 3u);
        EXPECT_TRUE(resource("multisample").texture.multisampled);
        EXPECT_EQ(resource("volume").texture.dimension, ShaderTextureDimension::D3);
        EXPECT_EQ(resource("cube").texture.dimension, ShaderTextureDimension::CUBE);
        EXPECT_EQ(resource("descriptors").count, 2u);
        EXPECT_TRUE(resource("descriptors").descriptorArray);
        EXPECT_EQ(resource("oneDescriptor").count, 1u);
        EXPECT_TRUE(resource("oneDescriptor").descriptorArray);
        EXPECT_EQ(resource("unbounded").count, 0u);
        EXPECT_TRUE(resource("unbounded").descriptorArray);
        EXPECT_EQ(resource("storage").type, ShaderResourceType::STORAGE_IMAGE);
        EXPECT_EQ(resource("buffer").type, ShaderResourceType::STORAGE_BUFFER);
        EXPECT_EQ(resource("regular").sampler, ShaderSamplerType::REGULAR);
        EXPECT_EQ(resource("comparison").sampler, ShaderSamplerType::COMPARISON);
    }
}

TEST(SlangSpikeTest, ResourceContainersFailWithoutPublishingPartialReflection)
{
    ShaderCompilerSlang compiler;
    for (auto target : {ShaderTarget::SPIRV, ShaderTarget::DXIL, ShaderTarget::MSL}) {
        ShaderReflection reflection;
        reflection.complete = true;
        std::string error;
        EXPECT_FALSE(compiler.ReflectBlocks(std::string(kIdentity) + R"(
            struct Nested { [AuroraField("value")] float4 value; Texture2D<float4> image; };
            [AuroraResource(1,0,"fixture/nested")] ParameterBlock<Nested> nested;
        )",
                                            target, reflection, error));
        EXPECT_FALSE(error.empty());
        EXPECT_FALSE(reflection.complete);
        EXPECT_TRUE(reflection.declarations.empty());
    }
}

TEST(SlangSpikeTest, AndroidSpirv13CompilesGraphicsAndCompute)
{
    ShaderCompilerSlang compiler;
    for (const auto stage : {ShaderStageFlagBit::VS, ShaderStageFlagBit::FS, ShaderStageFlagBit::CS}) {
        SCOPED_TRACE(static_cast<uint32_t>(stage));
        ShaderCompileDesc desc{};
        desc.source = kSpikeShader;
        desc.entry  = "mainFS";
        if (stage == ShaderStageFlagBit::VS) {
            desc.source = "float4 VertexMain(uint id : SV_VertexID) : SV_Position { return float4(float(id), 0, 0, 1); }";
            desc.entry  = "VertexMain";
        } else if (stage == ShaderStageFlagBit::CS) {
            desc.source = "[numthreads(1,1,1)] void ComputeMain() {}";
            desc.entry  = "ComputeMain";
        }
        desc.stage       = stage;
        desc.target      = ShaderTarget::SPIRV;
        desc.environment = DefaultShaderEnvironment(desc.target, ShaderPlatform::ANDROID_OS);
        ASSERT_EQ(desc.environment.profile, "spirv_1_3");
        ASSERT_EQ(desc.environment.minimumVersion, 10300u);
        ShaderCompileResult result;
        ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
        ASSERT_GE(result.data.size(), 20u);
        uint32_t version = 0;
        std::memcpy(&version, result.data.data() + 4, sizeof(version));
        EXPECT_EQ(version, 0x00010300u);
        EXPECT_EQ(result.identity.environment, desc.environment);
        std::string error;
        EXPECT_TRUE(ValidateShaderArtifact(result, error)) << error;
    }
}

TEST(SlangSpikeTest, AndroidSpirv15IsRejectedBeforePublishingCode)
{
    ShaderCompilerSlang compiler;
    ShaderCompileDesc   desc{};
    desc.source                     = "[numthreads(1,1,1)] void ComputeMain() {}";
    desc.entry                      = "ComputeMain";
    desc.stage                      = ShaderStageFlagBit::CS;
    desc.target                     = ShaderTarget::SPIRV;
    desc.environment                = DefaultShaderEnvironment(desc.target, ShaderPlatform::ANDROID_OS);
    desc.environment.profile        = "spirv_1_5";
    desc.environment.minimumVersion = 10500;
    ShaderCompileResult result;
    EXPECT_FALSE(compiler.Compile(desc, result));
    EXPECT_TRUE(result.data.empty());
    EXPECT_EQ(result.artifactId, 0u);
    EXPECT_NE(result.errorInfo.find("Unsupported"), std::string::npos);
}

TEST(SlangSpikeTest, CompileSpirvWithParameterBlocks)
{
    ShaderCompilerSlang compiler;

    ShaderCompileDesc desc{};
    desc.source = kSpikeShader;
    desc.entry  = "mainFS";
    desc.stage  = ShaderStageFlagBit::FS;
    desc.target = ShaderTarget::SPIRV;

    ShaderCompileResult result{};
    ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
    EXPECT_FALSE(result.data.empty());

    // slang natural layout: ordinary resources -> set 0; each ParameterBlock gets
    // its own descriptor set in declaration order (global=1, pass=2)
    bool foundGlobal = false, foundPass = false, foundTex = false;
    for (const auto &res : result.reflection.resources) {
        if (res.set == 1 && res.binding == 0 && res.type == ShaderResourceType::UNIFORM_BUFFER) {
            foundGlobal = true;
        }
        if (res.set == 2 && res.binding == 0 && res.type == ShaderResourceType::UNIFORM_BUFFER) {
            foundPass = true;
        }
        if (res.set == 0 && res.binding == 0 && res.type == ShaderResourceType::SAMPLED_IMAGE) {
            foundTex = true;
        }
    }
    EXPECT_TRUE(foundGlobal);
    EXPECT_TRUE(foundPass);
    EXPECT_TRUE(foundTex);

    // UBO member reflection: blocks carry field name/offset/size
    const ShaderBlockLayout *globalBlock = nullptr;
    for (const auto &block : result.reflection.blocks) {
        if (block.name == "gGlobal") {
            globalBlock = &block;
        }
    }
    ASSERT_NE(globalBlock, nullptr);
    ASSERT_EQ(globalBlock->members.size(), 2u);
    EXPECT_STREQ(globalBlock->members[0].name.c_str(), "viewProj");
    EXPECT_EQ(globalBlock->members[0].offset, 0u);
    EXPECT_EQ(globalBlock->members[0].size, 64u);
    EXPECT_STREQ(globalBlock->members[1].name.c_str(), "cameraPos");
    EXPECT_EQ(globalBlock->members[1].offset, 64u); // after mat4
    EXPECT_EQ(globalBlock->members[1].size, 16u);
}

// DX12 backend: DXIL via slang's runtime DXC loader (repo's dxcompiler package)
// DXIL requires the dxcompiler package (Win32-only in thirdparty.json)
#if defined(SKY_PLATFORM_WINDOWS)
TEST(SlangSpikeTest, CompileDxilForDx12)
{
    ShaderCompilerSlang compiler;

    ShaderCompileDesc desc{};
    desc.source = kSpikeShader;
    desc.entry  = "mainFS";
    desc.stage  = ShaderStageFlagBit::FS;
    desc.target = ShaderTarget::DXIL;

    ShaderCompileResult result{};
    ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
    EXPECT_FALSE(result.data.empty());

    // DXIL binary starts with the DXBC magic "DXBC"
    const auto &words = result.data;
    ASSERT_GE(words.size(), 1u);
    const uint8_t *bytes = reinterpret_cast<const uint8_t *>(words.data());
    EXPECT_EQ(bytes[0], 'D');
    EXPECT_EQ(bytes[1], 'X');
    EXPECT_EQ(bytes[2], 'B');
    EXPECT_EQ(bytes[3], 'C');

    // slang reflection on DXIL path: ParameterBlocks still visible
    EXPECT_FALSE(result.reflection.resources.empty());
}
#endif // SKY_PLATFORM_WINDOWS

TEST(SlangSpikeTest, CompileMslDirectNoSpirvCross)
{
    ShaderCompilerSlang compiler;

    ShaderCompileDesc desc{};
    desc.source = kSpikeShader;
    desc.entry  = "mainFS";
    desc.stage  = ShaderStageFlagBit::FS;
    desc.target = ShaderTarget::MSL;

    ShaderCompileResult result{};
    ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
    EXPECT_FALSE(result.data.empty());

    const std::string msl = WordsToText(result.data);
    // ParameterBlock -> argument buffer style: constant pointer at [[buffer(N)]]
    EXPECT_NE(msl.find("[[buffer("), std::string::npos);
    EXPECT_NE(msl.find("constant"), std::string::npos);
    EXPECT_NE(msl.find("[[fragment]]"), std::string::npos);
    EXPECT_NE(msl.find("metal_stdlib"), std::string::npos);
    // #line directives are disabled (SLANG_LINE_DIRECTIVE_MODE_NONE)
    EXPECT_EQ(msl.find("#line"), std::string::npos);
}

namespace {
    const char *kIdentityLayoutShader = R"AURORA_GATE(
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };
[__AttributeUsage(_AttributeTargets.Var)]
struct AuroraFieldAttribute { string path; };
struct Params {
    [AuroraField( "weight")] float weight;
    [AuroraField( "uv")] float2 uv;
    [AuroraField( "rowTransform")] row_major float4x4 rowTransform;
    [AuroraField( "columnTransform")] column_major float4x4 columnTransform;
    [AuroraField( "taps")] float4 taps[3];
};
namespace First {
    [AuroraResource(1, 0, "first")]
    [[vk::binding(0, 1)]] ConstantBuffer<Params> gShared;
}
namespace Second {
    [AuroraResource(2, 0, "second")]
    [[vk::binding(0, 2)]] ConstantBuffer<Params> gShared;
}
[AuroraResource(0, 0, "global")]
[[vk::binding(0, 0)]] Texture2D<float4> gTexture;
[AuroraResource(0, 1, "global")]
[[vk::binding(1, 0)]] SamplerState gSampler;
[AuroraResource(1, 2, "compute")]
[[vk::binding(2, 1)]] RWTexture2D<float4> gOutput;
[AuroraResource(1, 3, "compute")]
[[vk::binding(3, 1)]] StructuredBuffer<float4> gRead;
[AuroraResource(1, 4, "compute")]
[[vk::binding(4, 1)]] RWStructuredBuffer<float4> gWrite;
float4 ReadFirst() { return mul(First::gShared.rowTransform, float4(1,2,3,1)) + mul(First::gShared.columnTransform, float4(3,2,1,1)) + First::gShared.taps[2] + float4(First::gShared.uv, First::gShared.weight, 1); }
float4 ReadSecond() { return mul(Second::gShared.rowTransform, float4(1,2,3,1)) + mul(Second::gShared.columnTransform, float4(3,2,1,1)) + Second::gShared.taps[2] + float4(Second::gShared.uv, Second::gShared.weight, 1); }
float4 VSMain(uint id : SV_VertexID) : SV_Position { return ReadFirst() + gRead[id]; }
float4 FSMain(float4 position : SV_Position) : SV_Target {
#if USE_FIRST
    return ReadFirst() + gTexture.SampleLevel(gSampler, float2(.5,.5), 0);
#else
    return ReadSecond() + gTexture.SampleLevel(gSampler, float2(.5,.5), 0);
#endif
}
[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) { float4 value = ReadFirst() + ReadSecond() + gRead[id.x]; gOutput[id.xy] = value; gWrite[id.x] = value; }
)AURORA_GATE";
}

TEST(SlangSpikeTest, DeclarationIdentityAndNativeBlockAbiComeFromEachRequestedTarget)
{
    ShaderCompilerSlang compiler;
    for (const auto target : {ShaderTarget::SPIRV, ShaderTarget::MSL, ShaderTarget::DXIL}) {
        SCOPED_TRACE(static_cast<uint32_t>(target));
        ShaderReflection reflection;
        std::string      error;
        ASSERT_TRUE(compiler.ReflectBlocks(kIdentityLayoutShader, target, reflection, error)) << error;
        EXPECT_TRUE(reflection.complete);
        EXPECT_EQ(reflection.kind, ShaderReflectionKind::DECLARATION);
        EXPECT_FALSE(reflection.stages);
        EXPECT_TRUE(reflection.resources.empty());
        EXPECT_TRUE(reflection.nativeBindings.empty());
        ASSERT_EQ(reflection.declarations.size(), 7u);
        ASSERT_EQ(reflection.declaredBlocks.size(), 2u);
        for (const auto &block : reflection.declaredBlocks) {
            ASSERT_EQ(block.members.size(), 5u);
            EXPECT_EQ(block.size, 192u);
            EXPECT_EQ(block.members[1].offset, target == ShaderTarget::DXIL ? 4u : 8u);
            EXPECT_EQ(block.members[2].matrixStride, 16u);
            EXPECT_EQ(block.members[2].matrixLayout, ShaderMatrixLayout::ROW_MAJOR);
            EXPECT_EQ(block.members[3].matrixStride, 16u);
            EXPECT_EQ(block.members[3].matrixLayout, ShaderMatrixLayout::COLUMN_MAJOR);
            EXPECT_EQ(block.members[4].arrayCount, 3u);
            EXPECT_EQ(block.members[4].arrayStride, 16u);
        }
        size_t sameShortName = 0;
        for (const auto &declaration : reflection.declarations)
            if (declaration.name == "gShared") {
                ++sameShortName;
                EXPECT_EQ(declaration.binding, 0u);
                EXPECT_EQ(declaration.declarationOwner, declaration.set == 1 ? "first" : "second");
            }
        EXPECT_EQ(sameShortName, 2u);
    }
}

TEST(SlangSpikeTest, CompleteStageArtifactsPreserveIdentityThroughStageMacroAndOptimization)
{
    ShaderCompilerSlang       compiler;
    std::vector<ShaderTarget> targets{ShaderTarget::SPIRV, ShaderTarget::MSL};
#if defined(SKY_PLATFORM_WINDOWS)
    targets.push_back(ShaderTarget::DXIL);
#endif
    for (const auto target : targets)
        for (const uint32_t first : {0u, 1u})
            for (const uint32_t optimization : {0u, 3u}) {
                if (first == 1u && optimization == 3u)
                    continue;
                for (const auto stage : {ShaderStageFlagBit::VS, ShaderStageFlagBit::FS, ShaderStageFlagBit::CS}) {
                    if (first == 1u && stage != ShaderStageFlagBit::FS)
                        continue;
                    SCOPED_TRACE(std::to_string(static_cast<uint32_t>(target)) + ":" + std::to_string(static_cast<uint32_t>(stage)) + ":" +
                                 std::to_string(first) + ":" + std::to_string(optimization));
                    ShaderVariant variant;
                    variant.entries.push_back({Name("USE_FIRST"), first});
                    ShaderCompileDesc desc{};
                    desc.source      = kIdentityLayoutShader;
                    desc.sourcePath  = "fixture/IdentityLayout.slang";
                    desc.entry       = stage == ShaderStageFlagBit::VS ? "VSMain" : stage == ShaderStageFlagBit::FS ? "FSMain" : "CSMain";
                    desc.stage       = stage;
                    desc.target      = target;
                    desc.variant     = &variant;
                    desc.environment = DefaultShaderEnvironment(target);
                    desc.environment.options.push_back("optimization=" + std::to_string(optimization));
                    ShaderCompileResult result;
                    ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
                    std::string error;
                    ASSERT_TRUE(ValidateShaderArtifact(result, error)) << error;
                    EXPECT_EQ(result.identity.sourceEntry, desc.entry);
                    EXPECT_EQ(result.identity.nativeEntry, target == ShaderTarget::SPIRV ? "main" : desc.entry);
                    EXPECT_EQ(result.identity.producer, compiler.GetProducerIdentity(target));
                    if (target == ShaderTarget::SPIRV)
                        ExpectNoSpirvSourceMetadata(result.data);
                    EXPECT_NE(result.identity.producer.configuration, 0u);
                    EXPECT_FALSE(result.identity.producer.version.empty());
                    EXPECT_EQ(result.reflection.kind, ShaderReflectionKind::STAGE);
                    EXPECT_EQ(result.reflection.stages, ShaderStageFlags(stage));
                    ASSERT_EQ(result.reflection.declarations.size(), 7u);
                    ASSERT_EQ(result.reflection.declaredBlocks.size(), 2u);
                    EXPECT_EQ(result.reflection.nativeBindings.size(), result.reflection.resources.size());
                    auto active = [&](uint32_t set, uint32_t binding) {
                        for (const auto &resource : result.reflection.resources)
                            if (resource.set == set && resource.binding == binding)
                                return true;
                        return false;
                    };
                    EXPECT_EQ(active(1, 0), stage != ShaderStageFlagBit::FS || first != 0);
                    EXPECT_EQ(active(2, 0), stage == ShaderStageFlagBit::CS || (stage == ShaderStageFlagBit::FS && first == 0));
                    EXPECT_EQ(active(1, 2), stage == ShaderStageFlagBit::CS);
                    for (const auto &native : result.reflection.nativeBindings) {
                        EXPECT_EQ(native.stage, stage);
                        EXPECT_NE(native.category, ShaderNativeCategory::UNKNOWN);
                        EXPECT_EQ(native.count, 1u);
                        // DXIL and Metal use their own native address spaces; Vulkan keeps the logical set.
                        EXPECT_EQ(native.space, target == ShaderTarget::DXIL || target == ShaderTarget::MSL ? 0u : native.set);
                    }
                    auto corrupted = result;
                    corrupted.data.back() ^= 1;
                    EXPECT_FALSE(ValidateShaderArtifact(corrupted, error));
                }
            }
}

TEST(SlangSpikeTest, StableFieldIdentityDoesNotDependOnAuthoredPhysicalMemberName)
{
    ShaderCompilerSlang compiler;
    ShaderReflection    reflection;
    std::string         error;
    ASSERT_TRUE(compiler.ReflectBlocks(std::string(kIdentity) + R"(
        struct Params { [AuroraField("canonical")] float4 differentPhysicalName; };
        [AuroraResource(1,0,"fixture/identity")] ConstantBuffer<Params> params;
    )",
                                       ShaderTarget::MSL, reflection, error))
        << error;
    ASSERT_EQ(reflection.declaredBlocks.size(), 1u);
    ASSERT_EQ(reflection.declaredBlocks.front().members.size(), 1u);
    EXPECT_EQ(reflection.declaredBlocks.front().members.front().name, "canonical");
}

TEST(SlangSpikeTest, MissingOrDuplicateIdentityAndUnsupportedMetalArrayPublishNoArtifact)
{
    const char *cases[] = {
        R"(RWTexture2D<float4> image; [numthreads(1,1,1)]void Fill(uint3 id:SV_DispatchThreadID){image[id.xy]=float4(1);})",
        R"(struct Params{float4 value;};[AuroraResource(1,0,"fixture")]ConstantBuffer<Params> params;
           [AuroraResource(1,1,"fixture")]RWTexture2D<float4> image;
           [numthreads(1,1,1)]void Fill(uint3 id:SV_DispatchThreadID){image[id.xy]=params.value;})",
        R"([AuroraResource(1,0,"fixture/a")]RWTexture2D<float4> a;[AuroraResource(1,0,"fixture/b")]RWTexture2D<float4> b;
           [numthreads(1,1,1)]void Fill(uint3 id:SV_DispatchThreadID){a[id.xy]=float4(1);b[id.xy]=float4(2);})",
        R"([AuroraResource(1,0,"fixture")]RWTexture2D<float4> image[1];
           [numthreads(1,1,1)]void Fill(uint3 id:SV_DispatchThreadID){image[0][id.xy]=float4(1);})",
    };
    ShaderCompilerSlang compiler;
    for (const auto *source : cases) {
        SCOPED_TRACE(source);
        ShaderCompileDesc desc{};
        desc.source = std::string(kIdentity) + source;
        desc.entry  = "Fill";
        desc.stage  = ShaderStageFlagBit::CS;
        desc.target = ShaderTarget::MSL;
        ShaderCompileResult result;
        result.data.push_back(1);
        result.artifactId          = 42;
        result.reflection.complete = true;
        EXPECT_FALSE(compiler.Compile(desc, result));
        EXPECT_FALSE(result.errorInfo.empty());
        EXPECT_TRUE(result.data.empty());
        EXPECT_EQ(result.artifactId, 0u);
        EXPECT_FALSE(result.reflection.complete);
    }
}

TEST(SlangSpikeTest, ReadOnlyAndReadWriteBufferSemanticsKeepNativeClasses)
{
    ShaderCompilerSlang compiler;
    const std::string   source = std::string(kIdentity) + R"(
        [AuroraResource(1,0,"fixture/buffers")] [[vk::binding(0,1)]] StructuredBuffer<float4> inputData;
        [AuroraResource(1,1,"fixture/buffers")] [[vk::binding(1,1)]] RWStructuredBuffer<float4> outputData;
        [AuroraResource(1,2,"fixture/buffers")] [[vk::binding(2,1)]] ByteAddressBuffer rawInput;
        [AuroraResource(1,3,"fixture/buffers")] [[vk::binding(3,1)]] RWByteAddressBuffer rawOutput;
    )";
    for (const auto target : {ShaderTarget::SPIRV, ShaderTarget::MSL, ShaderTarget::DXIL}) {
        ShaderReflection reflection;
        std::string      error;
        ASSERT_TRUE(compiler.ReflectBlocks(source, target, reflection, error)) << error;
        ASSERT_EQ(reflection.declarations.size(), 4u);
        for (const auto &resource : reflection.declarations) {
            EXPECT_EQ(resource.type, ShaderResourceType::STORAGE_BUFFER);
            EXPECT_EQ(resource.access, resource.binding % 2 ? ShaderResourceAccess::READ_WRITE : ShaderResourceAccess::READ_ONLY);
            EXPECT_EQ(resource.bufferKind, resource.binding < 2 ? ShaderBufferKind::STRUCTURED : ShaderBufferKind::RAW);
            EXPECT_EQ(resource.elementStride, resource.binding < 2 ? 16u : 0u);
        }
    }
}

TEST(SlangSpikeTest, UnsupportedEnvironmentIsRejectedBeforePublishingCode)
{
    ShaderCompilerSlang compiler;
    ShaderCompileDesc   desc{};
    desc.source              = "[numthreads(1,1,1)] void Empty() {}";
    desc.entry               = "Empty";
    desc.stage               = ShaderStageFlagBit::CS;
    desc.target              = ShaderTarget::MSL;
    desc.environment         = DefaultShaderEnvironment(desc.target);
    desc.environment.options = {"unimplemented-native-option"};
    ShaderCompileResult result;
    EXPECT_FALSE(compiler.Compile(desc, result));
    EXPECT_TRUE(result.data.empty());
    EXPECT_NE(result.errorInfo.find("Unsupported"), std::string::npos);
}

int main(int argc, char *argv[])
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

TEST(SlangSpikeTest, VariantDeclarationReflectionGate)
{
    Slang::ComPtr<slang::IGlobalSession> global;
    ASSERT_TRUE(SLANG_SUCCEEDED(slang::createGlobalSession(global.writeRef())));
    EXPECT_STREQ(global->getBuildTagString(), "2026.19");
    const char *source = R"(
#ifndef NUM_LIGHTS
#define NUM_LIGHTS 4
#endif
#if AURORA_TARGET_DXIL
static const int kNumLights = NUM_LIGHTS;
static const bool kEnabled = true;
static const uint kUnused = 9u;
#else
[SpecializationConstant] [[vk::constant_id(7)]] const int kNumLights = NUM_LIGHTS;
[SpecializationConstant] [[vk::constant_id(2)]] const bool kEnabled = true;
[SpecializationConstant] [[vk::constant_id(31)]] const uint kUnused = 9u;
#endif
[shader("fragment")] float4 Main() : SV_Target { return kEnabled ? float4(kNumLights, 0, 0, 1) : 0; }
)";
    for (auto target : {SLANG_SPIRV, SLANG_METAL, SLANG_DXIL}) {
        SCOPED_TRACE(static_cast<int>(target));
        slang::TargetDesc targetDesc{};
        targetDesc.format                           = target;
        targetDesc.profile                          = global->findProfile(target == SLANG_METAL ? "metallib_2_3" : "sm_6_0");
        const slang::PreprocessorMacroDesc macros[] = {
            {"AURORA_TARGET_DXIL", target == SLANG_DXIL ? "1" : "0"},
            {"NUM_LIGHTS", target == SLANG_DXIL ? "8" : "4"},
        };
        slang::SessionDesc sessionDesc{};
        sessionDesc.targets                = &targetDesc;
        sessionDesc.targetCount            = 1;
        sessionDesc.preprocessorMacros     = macros;
        sessionDesc.preprocessorMacroCount = 2;
        Slang::ComPtr<slang::ISession> session;
        ASSERT_TRUE(SLANG_SUCCEEDED(global->createSession(sessionDesc, session.writeRef())));
        Slang::ComPtr<slang::IBlob> diagnostics;
        auto *module = session->loadModuleFromSourceString("variant_gate", "variant_gate.slang", source, diagnostics.writeRef());
        ASSERT_NE(module, nullptr) << (diagnostics ? static_cast<const char *>(diagnostics->getBufferPointer()) : "");
        std::map<std::string, slang::VariableReflection *> declarations;
        for (auto *child : module->getModuleReflection()->getChildren())
            if (auto *variable = child->asVariable())
                declarations.emplace(variable->getName(), variable);
        const struct {
            const char                       *name;
            slang::TypeReflection::ScalarType type;
            uint32_t                          bits;
            uint32_t                          id;
        } expected[] = {
            {"kNumLights", slang::TypeReflection::ScalarType::Int32, target == SLANG_DXIL ? 8u : 4u, 7},
            {"kEnabled", slang::TypeReflection::ScalarType::Bool, 1, 2},
            {"kUnused", slang::TypeReflection::ScalarType::UInt32, 9, 31},
        };
        auto *layout = module->getLayout();
        ASSERT_NE(layout, nullptr);
        std::map<std::string, slang::VariableLayoutReflection *> parameters;
        for (unsigned i = 0; i < layout->getParameterCount(); ++i) {
            auto *parameter = layout->getParameterByIndex(i);
            parameters.emplace(parameter->getName(), parameter);
        }
        for (const auto &item : expected) {
            SCOPED_TRACE(item.name);
            ASSERT_NE(declarations.find(item.name), declarations.end());
            auto *variable = declarations.at(item.name);
            EXPECT_EQ(variable->getType()->getKind(), slang::TypeReflection::Kind::Scalar);
            EXPECT_EQ(variable->getType()->getScalarType(), item.type);
            Slang::ComPtr<slang::IBlob> value;
            ASSERT_TRUE(SLANG_SUCCEEDED(variable->getDefaultValueBlob(value.writeRef())));
            ASSERT_NE(value.get(), nullptr);
            ASSERT_EQ(value->getBufferSize(), sizeof(uint32_t));
            uint32_t bits = 0;
            std::memcpy(&bits, value->getBufferPointer(), sizeof(bits));
            EXPECT_EQ(bits, item.bits);
            if (target == SLANG_DXIL) {
                EXPECT_EQ(parameters.find(item.name), parameters.end());
            } else {
                ASSERT_NE(parameters.find(item.name), parameters.end());
                auto *parameter = parameters.at(item.name);
                EXPECT_EQ(parameter->getCategory(), slang::ParameterCategory::SpecializationConstant);
                EXPECT_EQ(parameter->getOffset(slang::ParameterCategory::SpecializationConstant), item.id);
            }
        }
    }
}

TEST(SlangSpikeTest, SubpassInputCompilesToSpirvAndMslColorAttachments)
{
    const std::string source = std::string(kIdentity) + R"(
[AuroraResource(1,0,"fixture/subpass")] [[vk::binding(0,1)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gAlbedo;
[AuroraResource(1,1,"fixture/subpass")] [[vk::binding(1,1)]] [[vk::input_attachment_index(1)]] SubpassInput<float4> gNormal;
[AuroraResource(1,2,"fixture/subpass")] [[vk::binding(2,1)]] [[vk::input_attachment_index(2)]] SubpassInput<float4> gUnused;
[AuroraResource(1,3,"fixture/subpass")] [[vk::binding(3,1)]] Texture2D<float4> gExtra;
[AuroraResource(1,4,"fixture/subpass")] [[vk::binding(4,1)]] SamplerState gSmp;

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

[shader("vertex")]
VSOut mainVS(uint vid : SV_VertexID)
{
    VSOut o;
    o.pos = float4(0.0, 0.0, 0.0, 1.0);
    o.uv  = float2(0.5, 0.5);
    return o;
}

[shader("fragment")]
float4 mainFS(VSOut input) : SV_Target0
{
    return gAlbedo.SubpassLoad() + gNormal.SubpassLoad() + gExtra.Sample(gSmp, input.uv);
}
)";

    ShaderCompilerSlang compiler;
    for (const auto target : {ShaderTarget::SPIRV, ShaderTarget::MSL}) {
        SCOPED_TRACE(static_cast<uint32_t>(target));
        ShaderCompileDesc vsDesc;
        vsDesc.source     = source;
        vsDesc.sourcePath = "subpass_fixture.slang";
        vsDesc.entry      = "mainVS";
        vsDesc.stage      = ShaderStageFlagBit::VS;
        vsDesc.target     = target;
        ShaderCompileResult vsOut;
        ASSERT_TRUE(compiler.Compile(vsDesc, vsOut)) << vsOut.errorInfo;
        for (const auto &res : vsOut.reflection.resources)
            EXPECT_NE(res.type, ShaderResourceType::INPUT_ATTACHMENT);

        ShaderCompileDesc fsDesc = vsDesc;
        fsDesc.entry             = "mainFS";
        fsDesc.stage             = ShaderStageFlagBit::FS;
        ShaderCompileResult fsOut;
        ASSERT_TRUE(compiler.Compile(fsDesc, fsOut)) << fsOut.errorInfo;

        const ShaderResource *albedo = nullptr;
        const ShaderResource *normal = nullptr;
        const ShaderResource *unused = nullptr;
        for (const auto &res : fsOut.reflection.resources) {
            if (res.name == "gAlbedo")
                albedo = &res;
            else if (res.name == "gNormal")
                normal = &res;
            else if (res.name == "gUnused")
                unused = &res;
        }
        ASSERT_NE(albedo, nullptr);
        ASSERT_NE(normal, nullptr);
        EXPECT_EQ(unused, nullptr);
        EXPECT_EQ(albedo->type, ShaderResourceType::INPUT_ATTACHMENT);
        EXPECT_EQ(albedo->inputAttachmentIndex, 0u);
        EXPECT_EQ(normal->type, ShaderResourceType::INPUT_ATTACHMENT);
        EXPECT_EQ(normal->inputAttachmentIndex, 1u);

        const ShaderNativeBinding *albedoNative = nullptr;
        const ShaderNativeBinding *normalNative = nullptr;
        for (const auto &nb : fsOut.reflection.nativeBindings) {
            if (nb.set == 1 && nb.binding == 0)
                albedoNative = &nb;
            else if (nb.set == 1 && nb.binding == 1)
                normalNative = &nb;
        }
        ASSERT_NE(albedoNative, nullptr);
        ASSERT_NE(normalNative, nullptr);
        if (target == ShaderTarget::SPIRV) {
            EXPECT_EQ(albedoNative->category, ShaderNativeCategory::DESCRIPTOR);
            EXPECT_EQ(albedoNative->space, 1u);
            EXPECT_EQ(albedoNative->index, 0u);
            EXPECT_EQ(normalNative->category, ShaderNativeCategory::DESCRIPTOR);
            EXPECT_EQ(normalNative->space, 1u);
            EXPECT_EQ(normalNative->index, 1u);
        } else {
            EXPECT_EQ(albedoNative->category, ShaderNativeCategory::METAL_COLOR_ATTACHMENT);
            EXPECT_EQ(albedoNative->space, 0u);
            EXPECT_EQ(albedoNative->index, 0u);
            EXPECT_EQ(normalNative->category, ShaderNativeCategory::METAL_COLOR_ATTACHMENT);
            EXPECT_EQ(normalNative->space, 0u);
            EXPECT_EQ(normalNative->index, 1u);
            const std::string msl = WordsToText(fsOut.data);
            EXPECT_NE(msl.find("[[color(0)]]"), std::string::npos) << msl;
            EXPECT_NE(msl.find("[[color(1)]]"), std::string::npos) << msl;
            EXPECT_EQ(msl.find("[[color(2)]]"), std::string::npos) << msl;
        }

        ShaderReflection program;
        std::string      mergeError;
        ASSERT_TRUE(MergeShaderReflections(vsOut.reflection, program, mergeError)) << mergeError;
        ASSERT_TRUE(MergeShaderReflections(fsOut.reflection, program, mergeError)) << mergeError;
    }
}

TEST(SlangSpikeTest, TileLocalReadDualModeCompilesForBothVariants)
{
    const std::string source = std::string(kIdentity) + R"(
#if AURORA_TILE_LOCAL_READ
#define TILE_IN(type, name, s, b, owner, slot) \
    [AuroraResource(s, b, owner)] [[vk::binding(b, s)]] [[vk::input_attachment_index(slot)]] SubpassInput<type> name
#define TILE_LOAD(name, pos) (name).SubpassLoad()
#else
#define TILE_IN(type, name, s, b, owner, slot) \
    [AuroraResource(s, b, owner)] [[vk::binding(b, s)]] Texture2D<type> name
#define TILE_LOAD(name, pos) (name).Load(int3(int2((pos).xy), 0))
#endif

TILE_IN(float4, gColor, 1, 0, "fixture/dual", 0);

[shader("fragment")]
float4 mainFS(float4 svPos : SV_Position) : SV_Target0
{
    return TILE_LOAD(gColor, svPos) * 0.5;
}
)";
    ShaderCompilerSlang compiler;
    for (const auto target : {ShaderTarget::SPIRV, ShaderTarget::MSL}) {
        for (const uint32_t localRead : {0u, 1u}) {
            ShaderVariant variant;
            variant.entries.push_back({Name("AURORA_TILE_LOCAL_READ"), localRead, ShaderVariantType::UINT32});
            ShaderCompileDesc desc;
            desc.source     = source;
            desc.sourcePath = "dual_mode.slang";
            desc.entry      = "mainFS";
            desc.stage      = ShaderStageFlagBit::FS;
            desc.target     = target;
            desc.variant    = &variant;
            ShaderCompileResult out;
            ASSERT_TRUE(compiler.Compile(desc, out)) << out.errorInfo;
            ASSERT_EQ(out.reflection.resources.size(), 1u);
            const auto &res = out.reflection.resources[0];
            EXPECT_EQ(res.type, localRead ? ShaderResourceType::INPUT_ATTACHMENT : ShaderResourceType::SAMPLED_IMAGE);
            EXPECT_EQ(res.inputAttachmentIndex, localRead ? 0u : UINT32_MAX);
        }
    }
}

TEST(SlangSpikeTest, SubpassInputRejectsInvalidSlotDuplicateAndMultisampleOnMsl)
{
    ShaderCompilerSlang compiler;
    {
        const std::string msSource = std::string(kIdentity) + R"(
[AuroraResource(1,0,"fixture/ms")] [[vk::binding(0,1)]] [[vk::input_attachment_index(0)]] SubpassInputMS<float4> gMs;
[shader("fragment")]
float4 mainFS() : SV_Target0 { return gMs.SubpassLoad(0); }
)";
        ShaderCompileDesc desc;
        desc.source     = msSource;
        desc.sourcePath = "subpass_ms.slang";
        desc.entry      = "mainFS";
        desc.stage      = ShaderStageFlagBit::FS;
        desc.target     = ShaderTarget::MSL;
        ShaderCompileResult out;
        EXPECT_FALSE(compiler.Compile(desc, out));
        EXPECT_TRUE(out.data.empty());
    }
    {
        const std::string dupSource = std::string(kIdentity) + R"(
[AuroraResource(1,0,"fixture/dup")] [[vk::binding(0,1)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gA;
[AuroraResource(1,1,"fixture/dup")] [[vk::binding(1,1)]] [[vk::input_attachment_index(0)]] SubpassInput<float4> gB;
[shader("fragment")]
float4 mainFS() : SV_Target0 { return gA.SubpassLoad() + gB.SubpassLoad(); }
)";
        ShaderCompileDesc desc;
        desc.source     = dupSource;
        desc.sourcePath = "subpass_dup.slang";
        desc.entry      = "mainFS";
        desc.stage      = ShaderStageFlagBit::FS;
        desc.target     = ShaderTarget::SPIRV;
        ShaderCompileResult out;
        EXPECT_FALSE(compiler.Compile(desc, out));
        EXPECT_TRUE(out.data.empty());
    }
    {
        const std::string oobSource = std::string(kIdentity) + R"(
[AuroraResource(1,0,"fixture/oob")] [[vk::binding(0,1)]] [[vk::input_attachment_index(8)]] SubpassInput<float4> gOob;
[shader("fragment")]
float4 mainFS() : SV_Target0 { return gOob.SubpassLoad(); }
)";
        ShaderCompileDesc desc;
        desc.source     = oobSource;
        desc.sourcePath = "subpass_oob.slang";
        desc.entry      = "mainFS";
        desc.stage      = ShaderStageFlagBit::FS;
        desc.target     = ShaderTarget::SPIRV;
        ShaderCompileResult out;
        EXPECT_FALSE(compiler.Compile(desc, out));
        EXPECT_TRUE(out.data.empty());
    }
}

TEST(SlangSpikeTest, TileLocalReadHeaderDualModeColorDepthAndSparseOutput)
{
    ShaderCompilerSlang compiler;
    ShaderFileSystem    fs;
    fs.AddSearchPath((std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "assets/shaders").string());
    const std::string source = std::string(kIdentity) + R"(
#include <aurora/TileLocalRead.slangh>
[AuroraResource(1, 0, "fixture/tile")] [[vk::binding(0, 1)]] AURORA_TILE_INPUT_ATTR(0) AURORA_TILE_INPUT_TYPE(float4) gAlbedo;
[AuroraResource(1, 1, "fixture/tile")] [[vk::binding(1, 1)]] AURORA_TILE_INPUT_ATTR(1) AURORA_TILE_INPUT_TYPE(float4) gNormal;
[AuroraResource(1, 2, "fixture/tile")] [[vk::binding(2, 1)]] AURORA_TILE_DEPTH_ATTR(2) AURORA_TILE_DEPTH_TYPE gDepth;

struct TileOut {
    AURORA_TILE_OUTPUT_ATTR(2, 0) float4 hdr : AURORA_TILE_OUTPUT_SEM(SV_Target2, SV_Target0);
};

[shader("fragment")]
TileOut mainFS(float4 pos : SV_Position)
{
    float4 a = AURORA_TILE_LOAD(gAlbedo, pos);
    float4 n = AURORA_TILE_LOAD(gNormal, pos);
    float  d = AURORA_TILE_LOAD_DEPTH(gDepth, pos);
    TileOut o;
    o.hdr = float4(a.x + n.x, a.y + n.y, d, 1.0);
    return o;
}
)";
    struct Case {
        ShaderTarget target;
        uint32_t     colorLocal;
        uint32_t     depthLocal;
    };
    const std::vector<Case> cases{
        {ShaderTarget::SPIRV, 1u, 1u},
        {ShaderTarget::SPIRV, 0u, 0u},
        {ShaderTarget::MSL, 1u, 0u},
        {ShaderTarget::MSL, 0u, 0u},
#if defined(SKY_PLATFORM_WINDOWS)
        {ShaderTarget::DXIL, 0u, 0u},
#endif
    };
    for (const auto &c : cases) {
        ShaderVariant variant;
        variant.entries.push_back({Name("AURORA_TILE_LOCAL_READ"), c.colorLocal, ShaderVariantType::UINT32});
        variant.entries.push_back({Name("AURORA_TILE_DEPTH_LOCAL_READ"), c.depthLocal, ShaderVariantType::UINT32});
        ShaderCompileDesc desc;
        desc.source     = source;
        desc.sourcePath = "tile_unified.slang";
        desc.entry      = "mainFS";
        desc.stage      = ShaderStageFlagBit::FS;
        desc.target     = c.target;
        desc.fileSystem = &fs;
        desc.variant    = &variant;
        ShaderCompileResult out;
        ASSERT_TRUE(compiler.Compile(desc, out)) << out.errorInfo;
        ASSERT_EQ(out.reflection.resources.size(), 3u);
        EXPECT_EQ(out.reflection.resources[0].type,
                  c.colorLocal ? ShaderResourceType::INPUT_ATTACHMENT : ShaderResourceType::SAMPLED_IMAGE);
        EXPECT_EQ(out.reflection.resources[1].type,
                  c.colorLocal ? ShaderResourceType::INPUT_ATTACHMENT : ShaderResourceType::SAMPLED_IMAGE);
        EXPECT_EQ(out.reflection.resources[2].type,
                  c.depthLocal ? ShaderResourceType::INPUT_ATTACHMENT : ShaderResourceType::SAMPLED_IMAGE);
        if (c.target == ShaderTarget::MSL && c.colorLocal) {
            const std::string msl(reinterpret_cast<const char *>(out.data.data()), out.data.size());
            EXPECT_NE(msl.find("[[color(0)]]"), std::string::npos) << msl;
            EXPECT_NE(msl.find("[[color(1)]]"), std::string::npos) << msl;
            EXPECT_NE(msl.find("[[color(2)]]"), std::string::npos) << msl;
        }
    }
}
