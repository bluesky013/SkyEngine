#include "plugins/first/shaders/ToonPass.h"
#include "plugins/second/shaders/ToonPass.h"
#include <aurora/rdg/FrameBindings.h>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <gtest/gtest.h>

using namespace sky::aurora;

namespace {
    class ExternalShader final : public Shader {
    public:
        explicit ExternalShader(const ShaderReflection &value) : reflection(value)
        {
            reflection.kind           = ShaderReflectionKind::PROGRAM;
            reflection.bindingModel   = ShaderBindingModel::VULKAN_DESCRIPTORS;
            reflection.complete       = true;
            reflection.stages         = ShaderStageFlagBit::FS;
            reflection.declarations   = reflection.resources;
            reflection.declaredBlocks = reflection.blocks;
            for (auto &resource : reflection.resources) {
                resource.stages           = ShaderStageFlagBit::FS;
                resource.declarationOwner = "test/external-pass";
                reflection.nativeBindings.push_back({resource.set, resource.binding, ShaderStageFlagBit::FS, resource.binding,
                                                     ShaderNativeCategory::DESCRIPTOR, resource.set, resource.count});
            }
            for (auto &resource : reflection.declarations)
                resource.declarationOwner = "test/external-pass";
            std::string error;
            BuildShaderParameterTable(reflection, 1, {}, parameters, error);
        }
        const ShaderReflection &GetReflection() const override
        {
            return reflection;
        }

    private:
        ShaderReflection reflection;
    };
    class ExternalPassServices final : public FrameGraphServices {
    public:
        const FrameBuildInputs &GetInputs() const override { return inputs; }
        std::optional<FrameRenderTarget> GetOutput(ViewportId) const override { return {}; }
        std::optional<GraphImageHandle> ResolveViewOutput(ViewOutputRef) const override { return {}; }
        std::optional<GraphImageHandle> ResolveImage(const RenderResourceKey &) const override { return {}; }
        std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &) override { return FrameError{FrameErrorCode::UNSUPPORTED}; }
        std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &) override { return FrameError{FrameErrorCode::UNSUPPORTED}; }
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte>, BufferUsageFlags, uint64_t = 0) override { return FrameError{FrameErrorCode::UNSUPPORTED}; }
        std::variant<FrameError, RasterUniformBinding> WriteUniform(uint32_t, uint32_t, std::span<const std::byte>, ShaderResourceType) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        std::variant<FrameError, std::vector<ResolvedRasterDraw>> ResolveDraws(sky::Name, Rect2D, PreparedDrawList, const ShaderVariant *) override
        {
            return FrameError{FrameErrorCode::UNSUPPORTED};
        }
        FrameBuildInputs inputs;
    };
} // namespace

TEST(ExternalPass, IndependentLayoutsAndNamesLinkWithoutBuiltinPipeline)
{
    static_assert(!std::is_same_v<test_pipeline::first::ToonParams, test_pipeline::second::ToonParams>);
    EXPECT_EQ(sizeof(test_pipeline::first::ToonParams), 16u);
    EXPECT_EQ(sizeof(test_pipeline::second::ToonParams), 80u);
    ExternalPassServices services;
    for (const auto *schema : {&test_pipeline::first::GetToonPassReflection(), &test_pipeline::second::GetToonPassReflection()}) {
        RasterDraw draw;
        draw.shader = new ExternalShader(*schema);
        PassResourceBindings bindings(*schema);
        for (const auto &block : schema->blocks) {
            ASSERT_TRUE(
                std::holds_alternative<FrameOperationComplete>(bindings.Uniform({block.set, block.binding}, {{1, block.set}, 0, block.size})));
        }
        const PassResourceBindings *groups[]{&bindings};
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(PassResourceBindings::Apply(services, draw, groups)));
        ASSERT_EQ(ResolveRasterBindings(draw).uniforms.size(), 3u);
        EXPECT_EQ(ResolveRasterBindings(draw).uniforms[1].binding, schema->blocks[1].binding);
    }
}
