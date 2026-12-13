//
// Created on 2026/11/28.
//

#include "MaterialBlock.h"
#include <aurora/pipeline/SceneMaterialContract.h>
#include <aurora/renderer/RenderRasterData.h>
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
        auto vs                      = std::make_shared<ShaderStageArtifact>();
        vs->identity.sourcePath      = "aurora/materials/Lit.slang";
        vs->identity.sourceEntry     = "VSMain";
        vs->identity.stage           = ShaderStageFlagBit::VS;
        auto fs                      = std::make_shared<ShaderStageArtifact>();
        fs->identity.sourcePath      = "aurora/materials/Lit.slang";
        fs->identity.sourceEntry     = "FSMain";
        fs->identity.stage           = ShaderStageFlagBit::FS;
        technique.program.vertex                  = std::move(vs);
        technique.program.fragment                = std::move(fs);
        technique.program.reflection              = shared::GetMaterialBlockReflection();
        technique.program.reflection.kind         = ShaderReflectionKind::PROGRAM;
        technique.program.reflection.bindingModel = ShaderBindingModel::VULKAN_DESCRIPTORS;
        technique.program.reflection.stages       = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;
        technique.program.reflection.complete     = true;
        for (auto &resource : technique.program.reflection.resources) {
            resource.stages           = ShaderStageFlagBit::FS;
            resource.declarationOwner = "aurora/pipeline/MaterialBlock";
            technique.program.reflection.nativeBindings.push_back(
                {resource.set, resource.binding, ShaderStageFlagBit::FS, resource.binding, ShaderNativeCategory::DESCRIPTOR, resource.set, resource.count});
        }
        technique.program.reflection.declarations   = technique.program.reflection.resources;
        technique.program.reflection.declaredBlocks = technique.program.reflection.blocks;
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
