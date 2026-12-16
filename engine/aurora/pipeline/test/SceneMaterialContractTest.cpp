//
// Created on 2026/11/26.
//

#include <aurora/pipeline/SceneMaterialContract.h>

#include "MaterialBlock.h"
#include "SceneBatch.h"
#include "SkinningBatch.h"
#include <aurora/renderer/RenderRasterData.h>
#include <aurora/rhi/ShaderReflection.h>
#include <gtest/gtest.h>

using namespace sky::aurora;

TEST(SceneMaterialContractTest, MaterialResourceSetUsesAuthoritativeDeclaration)
{
    EXPECT_EQ(GetSceneMaterialResourceSet(), shared::MaterialBlockBindings::gMaterial.set);
    for (const auto &resource : shared::GetMaterialBlockReflection().resources) {
        EXPECT_EQ(GetSceneMaterialResourceSet(), resource.set);
    }
}

TEST(SceneMaterialContractTest, SkinningPaletteIsRequiredOnlyBySkeletalVariants)
{
    auto reflection = shared::GetSkinningBatchReflection();
    EXPECT_TRUE(MatchesSceneSkinningPalette(reflection, true));
    EXPECT_FALSE(MatchesSceneSkinningPalette(reflection, false));

    reflection.resources.clear();
    EXPECT_FALSE(MatchesSceneSkinningPalette(reflection, true));
    EXPECT_TRUE(MatchesSceneSkinningPalette(reflection, false));

    reflection = shared::GetMaterialBlockReflection();
    EXPECT_FALSE(MatchesSceneSkinningPalette(reflection, true));
    EXPECT_TRUE(MatchesSceneSkinningPalette(reflection, false));
}

TEST(SceneMaterialContractTest, SkeletalVariantRejectsIncompatiblePaletteBindings)
{
    const auto rejects = [](const auto &mutate) {
        auto reflection = shared::GetSkinningBatchReflection();
        mutate(reflection.resources.front());
        EXPECT_FALSE(MatchesSceneSkinningPalette(reflection, true));
    };

    rejects([](auto &resource) { ++resource.set; });
    rejects([](auto &resource) { ++resource.binding; });
    rejects([](auto &resource) { resource.type = ShaderResourceType::UNIFORM_BUFFER; });
    rejects([](auto &resource) { resource.bufferKind = ShaderBufferKind::RAW; });
    rejects([](auto &resource) { ++resource.elementStride; });
    rejects([](auto &resource) { resource.access = ShaderResourceAccess::READ_WRITE; });
    rejects([](auto &resource) { resource.count = 0; });
    rejects([](auto &resource) { ++resource.count; });
    rejects([](auto &resource) { resource.descriptorArray = true; });
}

TEST(SceneMaterialContractTest, RigidVariantRejectsOccupiedPaletteSlotRegardlessOfType)
{
    auto reflection                   = shared::GetSkinningBatchReflection();
    reflection.resources.front().type = ShaderResourceType::UNIFORM_BUFFER;
    EXPECT_FALSE(MatchesSceneSkinningPalette(reflection, false));
}

TEST(SceneMaterialContractTest, PromoteSceneDynamicUniformBindingsAppliesOnlyToSceneTags)
{
    auto makeProgram = [] {
        RenderTechniqueData program;
        auto                mat = shared::GetMaterialBlockReflection().resources.front();
        auto                bat = shared::GetSceneBatchReflection().resources.front();
        ShaderResource      custom{"gCustom", ShaderResourceType::UNIFORM_BUFFER, 1, 5, 1};
        program.reflection.resources = {mat, bat, custom};
        return program;
    };

    for (const auto *tag : {"opaque", "shadow", "motion"}) {
        auto program = makeProgram();
        PromoteSceneDynamicUniformBindings(tag, program);
        PromoteSceneDynamicUniformBindings(tag, program); // idempotent: no duplicate policies
        EXPECT_EQ(program.reflection.resources[0].type, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) << tag;
        EXPECT_EQ(program.reflection.resources[1].type, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) << tag;
        EXPECT_EQ(program.reflection.resources[2].type, ShaderResourceType::UNIFORM_BUFFER) << tag;
        EXPECT_EQ(program.bindingPolicies.size(), 2u) << tag;
    }

    for (const auto *tag : {"custom", "post", ""}) {
        auto program = makeProgram();
        PromoteSceneDynamicUniformBindings(tag, program);
        EXPECT_EQ(program.reflection.resources[0].type, ShaderResourceType::UNIFORM_BUFFER) << tag;
        EXPECT_EQ(program.reflection.resources[1].type, ShaderResourceType::UNIFORM_BUFFER) << tag;
        EXPECT_EQ(program.reflection.resources[2].type, ShaderResourceType::UNIFORM_BUFFER) << tag;
        EXPECT_TRUE(program.bindingPolicies.empty()) << tag;
    }
}
