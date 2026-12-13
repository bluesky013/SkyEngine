//
// Created on 2026/11/26.
//

#include <aurora/pipeline/SceneMaterialContract.h>

#include "MaterialBlock.h"
#include "SkinningBatch.h"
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
