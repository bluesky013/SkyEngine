#include "ShaderArtifactTestHelper.h"
#include <aurora/rhi/Shader.h>
#include <core/archive/BinaryData.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;

namespace {

    class ShaderArtifactProbe final : public ShaderFunction {
    public:
        using ShaderFunction::InitArtifact;
    };

    BinaryDataPtr MakeBinaryFromData(const void *data, uint32_t size)
    {
        auto bin = CounterPtr<BinaryData>(new BinaryData(size));
        std::memcpy(bin->Data(), data, size);
        return bin;
    }

    ShaderFunction::Descriptor MakeSpirvVertexDesc(const BinaryDataPtr &binary)
    {
        auto *provider       = new ShaderBinaryProvider();
        provider->binaryData = binary;

        ShaderFunction::Descriptor desc = {};
        desc.stage                      = ShaderStageFlagBit::VS;
        desc.data                       = CounterPtr<ShaderDataProvider>(provider);
        if (binary && binary->Size()) {
            const auto *bytes = static_cast<const uint8_t *>(binary->Data());
            desc.artifact     = MakeTestShaderArtifact(ShaderTarget::SPIRV, ShaderStageFlagBit::VS, {bytes, binary->Size()}, "main", {});
        }
        return desc;
    }

    // Minimal SPIR-V vertex shader: void main() { gl_Position = vec4(0.0); }
    // clang-format off
    constexpr uint32_t SPIRV_VS[] = {
        0x07230203, 0x00010000, 0x00000000, 0x0000000B, 0x00000000,
        0x00020011, 0x00000001,
        0x0003000E, 0x00000000, 0x00000001,
        0x0006000F, 0x00000000, 0x00000001, 0x6E69616D, 0x00000000, 0x00000002,
        0x00040047, 0x00000002, 0x0000000B, 0x00000000,
        0x00020013, 0x00000003,
        0x00030021, 0x00000004, 0x00000003,
        0x00030016, 0x00000005, 0x00000020,
        0x00040017, 0x00000006, 0x00000005, 0x00000004,
        0x00040020, 0x00000007, 0x00000003, 0x00000006,
        0x0004003B, 0x00000007, 0x00000002, 0x00000003,
        0x0004002B, 0x00000005, 0x00000008, 0x00000000,
        0x00050036, 0x00000003, 0x00000001, 0x00000000, 0x00000004,
        0x000200F8, 0x00000009,
        0x00070050, 0x00000006, 0x0000000A, 0x00000008, 0x00000008, 0x00000008, 0x00000008,
        0x0003003E, 0x00000002, 0x0000000A,
        0x000100FD,
        0x00010038,
    };
    // clang-format on

} // namespace

TEST(ShaderEnvironmentTest, AndroidSpirvBaselineDoesNotChangeOtherPlatforms)
{
    const auto android = DefaultShaderEnvironment(ShaderTarget::SPIRV, ShaderPlatform::ANDROID_OS);
    EXPECT_EQ(android.profile, "spirv_1_3");
    EXPECT_EQ(android.minimumVersion, 10300u);
    EXPECT_EQ(android.requiredCapabilities, 0u);
    for (const auto platform : {ShaderPlatform::WINDOWS, ShaderPlatform::MACOS, ShaderPlatform::LINUX, ShaderPlatform::HARMONYOS}) {
        const auto environment = DefaultShaderEnvironment(ShaderTarget::SPIRV, platform);
        EXPECT_EQ(environment.profile, "spirv_1_5");
        EXPECT_EQ(environment.minimumVersion, 10500u);
    }
    for (const auto platform : {ShaderPlatform::MACOS, ShaderPlatform::IOS}) {
        const auto environment = DefaultShaderEnvironment(ShaderTarget::MSL, platform);
        EXPECT_EQ(environment.profile, "metallib_2_3");
        EXPECT_EQ(environment.minimumVersion, 20300u);
    }
    const auto dxil = DefaultShaderEnvironment(ShaderTarget::DXIL, ShaderPlatform::WINDOWS);
    EXPECT_EQ(dxil.profile, "sm_6_5");
    EXPECT_EQ(dxil.minimumVersion, 60500u);
}

TEST(ShaderEnvironmentTest, RuntimeAdapterAcceptsTheCurrentPlatformBaseline)
{
    const auto          descriptor = MakeSpirvVertexDesc(MakeBinaryFromData(SPIRV_VS, sizeof(SPIRV_VS)));
    ShaderArtifactProbe probe;
    std::string         error;
    ASSERT_TRUE(probe.InitArtifact(descriptor, API::VULKAN, error)) << error;
    ASSERT_TRUE(probe.GetArtifact());
    EXPECT_EQ(probe.GetArtifact()->identity.environment, DefaultShaderEnvironment(ShaderTarget::SPIRV));
}

TEST(ShaderEnvironmentTest, AndroidVersionGatePreservesPlatformChecksAndRejectsOld15)
{
    auto descriptor = MakeSpirvVertexDesc(MakeBinaryFromData(SPIRV_VS, sizeof(SPIRV_VS)));
    ASSERT_TRUE(descriptor.artifact);
    ShaderStageArtifact artifact  = *descriptor.artifact;
    artifact.identity.environment = DefaultShaderEnvironment(ShaderTarget::SPIRV, ShaderPlatform::ANDROID_OS);
    artifact.data[5]              = 3;
    std::string error;
    ASSERT_TRUE(SealShaderArtifact(artifact, error)) << error;
    descriptor.data     = {};
    descriptor.artifact = std::make_shared<const ShaderStageArtifact>(artifact);
    ShaderArtifactProbe probe;
    if (CurrentShaderPlatform() == ShaderPlatform::ANDROID_OS) {
        ASSERT_TRUE(probe.InitArtifact(descriptor, API::VULKAN, error)) << error;
    } else {
        ASSERT_FALSE(probe.InitArtifact(descriptor, API::VULKAN, error));
        EXPECT_NE(error.find("target, platform, stage or native entry"), std::string::npos);
    }
    const auto accepted                          = probe.GetArtifact();
    artifact.identity.environment.profile        = "spirv_1_5";
    artifact.identity.environment.minimumVersion = 10500;
    artifact.data[5]                             = 5;
    ASSERT_TRUE(SealShaderArtifact(artifact, error)) << error;
    descriptor.artifact = std::make_shared<const ShaderStageArtifact>(artifact);
    EXPECT_FALSE(probe.InitArtifact(descriptor, API::VULKAN, error));
    EXPECT_NE(error.find("requirements are unsupported"), std::string::npos);
    EXPECT_EQ(probe.GetArtifact(), accepted);
}
