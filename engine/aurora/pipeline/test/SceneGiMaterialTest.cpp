//
// Created on 2026/11/28.
//

#include "ShaderSourcesFixture.h"
#include <aurora/pipeline/SceneMaterialContract.h>
#include <aurora/renderer/RenderRasterData.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderTechnique.h>
#include <gtest/gtest.h>
#include <limits>

using namespace sky;
using namespace sky::aurora;

namespace {
    RenderMaterialData LitMaterial()
    {
        RenderMaterialData material;
        auto              &technique = material.techniques.emplace_back();
        technique.tag                = Name("opaque");
        ShaderCompilerSlang compiler;
        struct Registration {
            IShaderCompiler *previous = ShaderCompilerFactory::Get().GetCompiler();
            ~Registration()
            {
                ShaderCompilerFactory::Get().Register(previous);
            }
        } registration;
        ShaderCompilerFactory::Get().Register(&compiler);
        const auto files = TestShaderSources();
        if (!files) {
            ADD_FAILURE() << "Shader sources are unavailable";
            return {};
        }
        const ShaderTechnique source{.vertex   = {.relativePath = "aurora/materials/Lit.slang", .entry = "VSMain"},
                                     .fragment = {.relativePath = "aurora/materials/Lit.slang", .entry = "FSMain"}};
        const auto            compiled = CompileShaderTechnique(*files, API::VULKAN, source);
        if (const auto *error = std::get_if<RendererError>(&compiled)) {
            ADD_FAILURE() << error->message;
            return {};
        }
        technique.program           = std::get<RenderTechniqueData>(compiled);
        technique.program.depth     = {.test = true, .write = true};
        technique.parameters.set    = GetSceneMaterialResourceSet();
        technique.parameters.values = {{Name("gMaterial.tint"), MakeShaderData(Vector4{2, .4f, -.1f, 1})},
                                       {Name("gMaterial.surface"), MakeShaderData(Vector4{.5f, .25f, 0, 0})}};
        return material;
    }
} // namespace

TEST(SceneGiMaterial, ResolvesDiffuseWeightAndRejectsUnsupportedContracts)
{
    const auto base   = LitMaterial();
    auto       result = ResolveSceneGiDiffuse(base);
    if (const auto *error = std::get_if<RendererError>(&result))
        ADD_FAILURE() << error->message;
    ASSERT_TRUE(std::holds_alternative<Vector3>(result));
    EXPECT_EQ(std::get<Vector3>(result), (Vector3{.75f, .3f, 0}));
    for (uint32_t failure = 0; failure < 10; ++failure) {
        auto  material  = base;
        auto &technique = material.techniques.front();
        if (failure == 0) {
            auto custom                 = std::make_shared<ShaderStageArtifact>(*technique.program.fragment);
            custom->identity.sourcePath = "custom/LooksLikeLit.slang";
            technique.program.fragment  = std::move(custom);
        }
        if (failure == 1)
            technique.program.depth.write = false;
        if (failure == 2)
            technique.program.blend.blendEn = true;
        if (failure == 3)
            technique.parameters.images.push_back({});
        if (failure == 4)
            technique.parameters.values.pop_back();
        if (failure == 5)
            technique.parameters.values[0].value = MakeShaderData(1.f);
        if (failure == 6)
            technique.parameters.values[1].value = MakeShaderData(Vector4{.5f, std::numeric_limits<float>::quiet_NaN(), 0, 0});
        if (failure == 7)
            technique.parameters.values.push_back(technique.parameters.values.front());
        if (failure == 8)
            technique.variants.push_back({.program = technique.program, .skinned = true});
        if (failure == 9)
            material.techniques.push_back(technique);
        EXPECT_TRUE(std::holds_alternative<RendererError>(ResolveSceneGiDiffuse(material))) << failure;
    }
}
