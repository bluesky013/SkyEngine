//
// Created on 2026/12/15.
//

#include "ShaderSourcesFixture.h"
#include <aurora/pipeline/ScenePostProcess.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <cmath>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::aurora;

namespace {
    Matrix4 MakeOrtho(float l, float r, float b, float t, float n, float f, bool reverseZ)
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

    Matrix4 MakeInvOrtho(float l, float r, float b, float t, float n, float f, bool reverseZ)
    {
        Matrix4 inv = RenderIdentityMatrix();
        inv.v[0]    = (r - l) * 0.5f;
        inv.v[5]    = (t - b) * 0.5f;
        inv.v[12]   = (r + l) * 0.5f;
        inv.v[13]   = (t + b) * 0.5f;
        if (reverseZ) {
            inv.v[10] = -(f - n);
            inv.v[14] = f;
        } else {
            inv.v[10] = (f - n);
            inv.v[14] = n;
        }
        return inv;
    }
} // namespace

TEST(ScenePostProcessTest, ValidatesPostProcessWireInputs)
{
    auto                     feature = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
    ScenePostProcessSettings settings;
    settings.gtao.enabled = true;
    settings.ssr.enabled  = true;

    EXPECT_FALSE(feature->Validate(ScenePostProcessInput(Name("scene"), {0, 1}, settings)).has_value());

    auto badGtao            = settings;
    badGtao.gtao.directions = 0;
    EXPECT_TRUE(feature->Validate(ScenePostProcessInput(Name("scene"), {0, 1}, badGtao)).has_value());

    auto badSsr          = settings;
    badSsr.ssr.intensity = 1.5f;
    EXPECT_TRUE(feature->Validate(ScenePostProcessInput(Name("scene"), {0, 1}, badSsr)).has_value());
}

TEST(ScenePostProcessTest, GtaoDarkensConcaveCornerRelativeToFlatSurface)
{
    const Extent2D     ext{16, 16};
    const Matrix4      invProj = MakeInvOrtho(-4.f, 4.f, -4.f, 4.f, 1.f, 21.f, false);
    SceneGtaoSettings  settings;
    settings.enabled    = true;
    settings.radius     = 2.0f;
    settings.intensity  = 1.0f;
    settings.directions = 4;
    settings.steps      = 4;

    // Flat plane at depth = 0.5 (z = 11).
    std::vector<float> flatDepth(16u * 16u, 0.5f);
    const float        flatAo = EvaluateGtaoHorizonCpu(flatDepth, ext, 8, 8, invProj, false, settings);

    // Deep concave pit at (8, 8) surrounded by closer walls (depth = 0.42 -> z = 9.4).
    std::vector<float> pitDepth(16u * 16u, 0.42f);
    pitDepth[8u * 16u + 8u] = 0.50f;
    const float pitAo       = EvaluateGtaoHorizonCpu(pitDepth, ext, 8, 8, invProj, false, settings);

    EXPECT_GT(flatAo, 0.9f);
    EXPECT_LT(pitAo, flatAo - 0.15f);
}

TEST(ScenePostProcessTest, HiZSsrFindsIntersectionAgainstOccluderWall)
{
    for (const bool reverseZ : {false, true}) {
        SCOPED_TRACE(reverseZ);
        const Matrix4      vp = MakeOrtho(-10.f, 10.f, -10.f, 10.f, 0.f, 100.f, reverseZ);
        const Extent2D     ext{32, 32};
        const float        sky = reverseZ ? 0.f : 1.f;
        std::vector<float> depth(32u * 32u, sky);

        // Place a vertical reflector target wall on the right half (x > 0 -> u >= 0.5) at z = 30.
        const float wallDepth = reverseZ ? 0.70f : 0.30f;
        for (uint32_t y = 0; y < 32; ++y) {
            for (uint32_t x = 16; x < 32; ++x) {
                depth[y * 32u + x] = wallDepth;
            }
        }
        const auto hiZ = BuildHiZPyramidCpu(depth, ext, reverseZ);

        SceneSsrSettings ssr;
        ssr.enabled     = true;
        ssr.maxDistance = 40.f;
        ssr.thickness   = 1.5f;
        ssr.maxSteps    = 32;

        float hitU = 0.f, hitV = 0.f, hitT = 0.f;
        // Ray starts at (-4, 0, 20) and moves toward (+X, +Z) intersecting the z=30 wall around x=+2.
        Vector3 dir{0.6f, 0.f, 0.8f};
        EXPECT_TRUE(TraceHiZSsrCpu(hiZ, {-4.f, 0.f, 20.f}, dir, vp, ssr, hitU, hitV, hitT));
        EXPECT_GT(hitU, 0.5f);
        EXPECT_GT(hitT, 0.f);
        EXPECT_LT(hitT, 1.f);
    }
}

TEST(ScenePostProcessTest, PhotorealismMaterialAndPostProcessShadersCompileAcrossTargets)
{
    const auto files = TestShaderSources();
    ASSERT_TRUE(files);
    ShaderCompilerSlang compiler;

    struct ShaderCheck {
        const char *path;
        const char *entry;
        ShaderStageFlagBit stage;
    };
    const ShaderCheck checks[]{
        {"aurora/materials/LitPbr.slang", "VSMain", ShaderStageFlagBit::VS},
        {"aurora/materials/LitPbr.slang", "FSMain", ShaderStageFlagBit::FS},
        {"aurora/materials/BuildingFacade.slang", "VSMain", ShaderStageFlagBit::VS},
        {"aurora/materials/BuildingFacade.slang", "FSMain", ShaderStageFlagBit::FS},
        {"aurora/materials/Water.slang", "VSMain", ShaderStageFlagBit::VS},
        {"aurora/materials/Water.slang", "FSMain", ShaderStageFlagBit::FS},
        {"aurora/pipeline/Gtao.slang", "VSMain", ShaderStageFlagBit::VS},
        {"aurora/pipeline/Gtao.slang", "FSGtao", ShaderStageFlagBit::FS},
        {"aurora/pipeline/Gtao.slang", "FSComposite", ShaderStageFlagBit::FS},
        {"aurora/pipeline/Ssr.slang", "VSMain", ShaderStageFlagBit::VS},
        {"aurora/pipeline/Ssr.slang", "FSSsr", ShaderStageFlagBit::FS},
    };

#if defined(_WIN32)
    constexpr ShaderTarget kTargets[] = {ShaderTarget::SPIRV, ShaderTarget::DXIL, ShaderTarget::MSL};
#else
    constexpr ShaderTarget kTargets[] = {ShaderTarget::SPIRV, ShaderTarget::MSL};
#endif
    for (const ShaderTarget target : kTargets) {
        SCOPED_TRACE(static_cast<int>(target));
        for (const auto &check : checks) {
            SCOPED_TRACE(check.path);
            SCOPED_TRACE(check.entry);
            ShaderCompileDesc desc;
            ASSERT_TRUE(files->ReadFile(check.path, desc.source));
            desc.sourcePath = check.path;
            desc.entry      = check.entry;
            desc.stage      = check.stage;
            desc.target     = target;
            desc.fileSystem = files.get();
            ShaderCompileResult result;
            ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
        }
    }
}
