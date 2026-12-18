//
// Created on 2026/12/15.
//

#include "GpuCullPass.h"
#include "HiZPass.h"
#include "ShaderSourcesFixture.h"
#include <aurora/pipeline/SceneDecal.h>
#include <aurora/pipeline/SceneOcclusionCuller.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <cmath>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::aurora;

namespace {
    Matrix4 MakeOrthoMatrix(float l, float r, float b, float t, float n, float f, bool reverseZ)
    {
        Matrix4 m = RenderIdentityMatrix();
        m.v[0]    = 2.f / (r - l);
        m.v[5]    = 2.f / (t - b);
        m.v[12]   = -(r + l) / (r - l);
        m.v[13]   = -(t + b) / (t - b);
        if (reverseZ) {
            m.v[10] = -1.f / (f - n);
            m.v[14] = f / (f - n);
        } else {
            m.v[10] = 1.f / (f - n);
            m.v[14] = -n / (f - n);
        }
        return m;
    }
} // namespace

TEST(SceneOcclusionCullerTest, HiZPyramidConservativeReductionStandardAndReverseZ)
{
    // Odd NPOT 5x3 depth buffer with one farthest hole at (4, 2).
    const Extent2D     ext{5, 3};
    std::vector<float> stdDepth(15, 0.25f);
    stdDepth[2 * 5 + 4] = 0.90f;

    const auto stdPyr = BuildHiZPyramidCpu(stdDepth, ext, false);
    ASSERT_EQ(stdPyr.mips.size(), ComputeHiZMipCount(ext));
    ASSERT_EQ(stdPyr.mips.size(), 3u); // 5x3 -> 2x1 -> 1x1
    EXPECT_FLOAT_EQ(stdPyr.mips.back()[0], 0.90f);

    std::vector<float> revDepth(15, 0.85f);
    revDepth[2 * 5 + 4] = 0.12f;
    const auto revPyr   = BuildHiZPyramidCpu(revDepth, ext, true);
    ASSERT_EQ(revPyr.mips.size(), 3u);
    EXPECT_FLOAT_EQ(revPyr.mips.back()[0], 0.12f);
}

TEST(SceneOcclusionCullerTest, FrustumAndHiZOcclusionCullStandardAndReverseZ)
{
    for (const bool reverseZ : {false, true}) {
        SCOPED_TRACE(reverseZ);
        const Matrix4 vp = MakeOrthoMatrix(-10.f, 10.f, -10.f, 10.f, 0.f, 100.f, reverseZ);

        // Fullscreen occluder wall at z = 20 (std depth = 0.20, rev depth = 0.80).
        const float        wallDepth = reverseZ ? 0.80f : 0.20f;
        const Extent2D     ext{16, 16};
        std::vector<float> depth(16u * 16u, wallDepth);
        const auto         hiZ = BuildHiZPyramidCpu(depth, ext, reverseZ);

        std::vector<GpuCullCandidate> candidates{
            // 0: In front of occluder (z in [5, 10]) -> visible
            {AABB{{-2.f, -2.f, 5.f}, {2.f, 2.f, 10.f}}, CmdDrawIndexed{36, 1, 0, 0, 0}},
            // 1: Behind occluder (z in [40, 50]) -> occluded
            {AABB{{-2.f, -2.f, 40.f}, {2.f, 2.f, 50.f}}, CmdDrawIndexed{36, 4, 0, 0, 0}},
            // 2: Outside frustum (x in [25, 30]) -> frustum culled
            {AABB{{25.f, -2.f, 5.f}, {30.f, 2.f, 10.f}}, CmdDrawIndexed{36, 2, 0, 0, 0}},
            // 3: Straddles occluder (z in [15, 30]) -> conservatively visible
            {AABB{{-1.f, -1.f, 15.f}, {1.f, 1.f, 30.f}}, CmdDrawIndexed{12, 3, 0, 0, 0}},
        };

        std::vector<CmdDrawIndexed> outDraws;
        GpuCullStats                stats;
        EvaluateGpuCullCpu(candidates, vp, &hiZ, outDraws, stats);

        ASSERT_EQ(outDraws.size(), 4u);
        EXPECT_EQ(stats.total, 4u);
        EXPECT_EQ(stats.visible, 2u);
        EXPECT_EQ(stats.frustumCulled, 1u);
        EXPECT_EQ(stats.occlusionCulled, 1u);
        EXPECT_EQ(outDraws[0].instanceCount, 1u);
        EXPECT_EQ(outDraws[1].instanceCount, 0u);
        EXPECT_EQ(outDraws[2].instanceCount, 0u);
        EXPECT_EQ(outDraws[3].instanceCount, 3u);
    }
}

TEST(SceneOcclusionCullerTest, ComputeAndTransparentShadersCompileAcrossTargets)
{
    const auto files = TestShaderSources();
    ASSERT_TRUE(files);
    ShaderCompilerSlang compiler;
#if defined(_WIN32)
    constexpr ShaderTarget kTargets[] = {ShaderTarget::SPIRV, ShaderTarget::DXIL, ShaderTarget::MSL};
#else
    constexpr ShaderTarget kTargets[] = {ShaderTarget::SPIRV, ShaderTarget::MSL};
#endif
    for (const ShaderTarget target : kTargets) {
        SCOPED_TRACE(static_cast<int>(target));
        for (const char *computePath : {"aurora/pipeline/HiZDownsample.slang", "aurora/pipeline/GpuCull.slang"}) {
            SCOPED_TRACE(computePath);
            ShaderCompileDesc desc;
            ASSERT_TRUE(files->ReadFile(computePath, desc.source));
            desc.sourcePath = computePath;
            desc.entry      = "CSMain";
            desc.stage      = ShaderStageFlagBit::CS;
            desc.target     = target;
            desc.fileSystem = files.get();
            ShaderCompileResult result;
            ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
            EXPECT_FALSE(result.reflection.resources.empty());
        }
        {
            ShaderCompileDesc desc;
            ASSERT_TRUE(files->ReadFile("aurora/materials/Transparent.slang", desc.source));
            desc.sourcePath = "aurora/materials/Transparent.slang";
            desc.entry      = "FSTransparent";
            desc.stage      = ShaderStageFlagBit::FS;
            desc.target     = target;
            desc.fileSystem = files.get();
            ShaderCompileResult result;
            ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
        }
    }
}

TEST(SceneDecalTest, ProjectionEvaluationAndValidation)
{
    SceneDecalDesc decal;
    decal.world       = RenderIdentityMatrix();
    decal.world.v[0]  = 4.f;  // width 4m
    decal.world.v[5]  = 2.f;  // height 2m
    decal.world.v[10] = 8.f;  // length 8m
    decal.world.v[12] = 10.f; // centered at x=10, y=0, z=0
    decal.baseColor   = {1.f, 0.9f, 0.2f, 0.8f};
    decal.surface     = {0.5f, 0.f, 0.f, 1.f};
    decal.pattern     = SceneDecalPattern::SOLID;

    Vector4 color{};
    EXPECT_TRUE(EvaluateSceneDecalCpu(decal, {10.f, 0.f, 0.f}, color));
    EXPECT_NEAR(color.x, 1.f, 1e-4f);
    EXPECT_NEAR(color.w, 0.8f, 1e-4f);
    EXPECT_FALSE(EvaluateSceneDecalCpu(decal, {13.f, 0.f, 0.f}, color)); // outside X half-extent 2m
    EXPECT_FALSE(EvaluateSceneDecalCpu(decal, {10.f, 1.5f, 0.f}, color)); // outside Y half-extent 1m

    decal.pattern = SceneDecalPattern::RADIAL_STAIN;
    Vector4 center{}, edge{};
    EXPECT_TRUE(EvaluateSceneDecalCpu(decal, {10.f, 0.f, 0.f}, center));
    EXPECT_FALSE(EvaluateSceneDecalCpu(decal, {11.99f, 0.f, 3.99f}, edge)); // corner outside radius 0.5

    auto       feature = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
    const auto payload = SceneDecalInput(Name("scene"), {0, 1}, std::span{&decal, 1});
    EXPECT_FALSE(feature->Validate(payload).has_value());

    SceneDecalDesc badEnum = decal;
    badEnum.pattern        = SceneDecalPattern::END;
    EXPECT_TRUE(feature->Validate(SceneDecalInput(Name("scene"), {0, 1}, std::span{&badEnum, 1})).has_value());

    SceneDecalDesc singular = decal;
    singular.world.v[0]     = 0.f;
    EXPECT_TRUE(feature->Validate(SceneDecalInput(Name("scene"), {0, 1}, std::span{&singular, 1})).has_value());
}
