#include "SceneShadow.h"

#include <cmath>
#include <gtest/gtest.h>
#include <limits>

namespace sky::aurora {
    namespace {
        Matrix4 MakeLookAtView(const Vector3 &pos, const Vector3 &target, const Vector3 &worldUp = {0.f, 1.f, 0.f})
        {
            Vector3 f = target - pos;
            f.Normalize();
            Vector3 r = f.Cross(worldUp);
            r.Normalize();
            Vector3 u = r.Cross(f);
            u.Normalize();
            return {{r.x, u.x, -f.x, 0.f},
                    {r.y, u.y, -f.y, 0.f},
                    {r.z, u.z, -f.z, 0.f},
                    {-r.Dot(pos), -u.Dot(pos), f.Dot(pos), 1.f}};
        }

        Matrix4 MakePerspectiveStandard(float fovYRad, float aspect, float nearZ, float farZ)
        {
            const float cot   = 1.f / std::tan(fovYRad * 0.5f);
            const float depth = farZ / (nearZ - farZ);
            return {{cot / aspect, 0.f, 0.f, 0.f},
                    {0.f, cot, 0.f, 0.f},
                    {0.f, 0.f, depth, -1.f},
                    {0.f, 0.f, nearZ * depth, 0.f}};
        }

        Matrix4 MakePerspectiveReverseInfinite(float fovYRad, float aspect, float nearZ)
        {
            const float cot = 1.f / std::tan(fovYRad * 0.5f);
            return {{cot / aspect, 0.f, 0.f, 0.f},
                    {0.f, cot, 0.f, 0.f},
                    {0.f, 0.f, 0.f, -1.f},
                    {0.f, 0.f, nearZ, 0.f}};
        }

        PreparedDrawPacket MakeBoxPacket(const Vector3 &minPt, const Vector3 &maxPt)
        {
            PreparedDrawPacket pkt;
            pkt.worldBounds = AABB{minPt, maxPt};
            return pkt;
        }

        RenderLightDesc MakeSunLight(const Vector3 &dir = {0.35f, -0.85f, -0.39f}, float shadowDist = 600.f)
        {
            RenderLightDesc light;
            light.kind           = RenderLightKind::DIRECTIONAL;
            light.color          = {1.f, 0.95f, 0.88f};
            light.intensity      = 3.f;
            light.direction      = dir;
            light.castShadow     = true;
            light.shadowDistance = shadowDist;
            return light;
        }
    } // namespace

    TEST(SceneShadowTest, FrustumSliceBoundingSphereIsInvariantUnderCameraRotation)
    {
        PreparedViewData viewA;
        viewA.view.cameraPosition = {0.f, 50.f, 0.f};
        viewA.view.view           = MakeLookAtView(viewA.view.cameraPosition, {0.f, 40.f, -200.f});
        viewA.view.projection     = MakePerspectiveStandard(1.0472f, 16.f / 9.f, 0.25f, 4000.f);
        viewA.draws.push_back(MakeBoxPacket({-2500.f, 0.f, -2500.f}, {2500.f, 200.f, 2500.f}));
        viewA.shadowCasters = viewA.draws;

        PreparedViewData viewB = viewA;
        viewB.view.view        = MakeLookAtView(viewB.view.cameraPosition, {170.f, 15.f, -110.f});

        const auto sun  = MakeSunLight();
        const auto resA = BuildDirectionalShadowCascades(viewA, sun);
        const auto resB = BuildDirectionalShadowCascades(viewB, sun);
        ASSERT_TRUE(std::holds_alternative<ShadowCascadePlan>(resA));
        ASSERT_TRUE(std::holds_alternative<ShadowCascadePlan>(resB));

        const auto &planA = std::get<ShadowCascadePlan>(resA);
        const auto &planB = std::get<ShadowCascadePlan>(resB);
        EXPECT_FLOAT_EQ(planA.maxShadowDistance, planB.maxShadowDistance);
        for (uint32_t c = 0; c < 4; ++c) {
            EXPECT_FLOAT_EQ(planA.cascades[c].texelSize, planB.cascades[c].texelSize);
            EXPECT_FLOAT_EQ(planA.cascades[c].maxX - planA.cascades[c].minX, planB.cascades[c].maxX - planB.cascades[c].minX);
            EXPECT_FLOAT_EQ(planA.cascades[c].maxY - planA.cascades[c].minY, planB.cascades[c].maxY - planB.cascades[c].minY);
        }
    }

    TEST(SceneShadowTest, TexelSnappingLocksWorldShadowGridAcrossSubTexelTranslation)
    {
        PreparedViewData viewA;
        viewA.view.cameraPosition = {10.f, 30.f, 20.f};
        viewA.view.view           = MakeLookAtView(viewA.view.cameraPosition, {10.f, 25.f, -100.f});
        viewA.view.projection     = MakePerspectiveStandard(1.0472f, 16.f / 9.f, 0.25f, 4000.f);
        viewA.draws.push_back(MakeBoxPacket({-2000.f, 0.f, -2000.f}, {2000.f, 150.f, 2000.f}));
        viewA.shadowCasters = viewA.draws;

        PreparedViewData viewB    = viewA;
        viewB.view.cameraPosition = {10.17f, 30.09f, 19.83f};
        viewB.view.view           = MakeLookAtView(viewB.view.cameraPosition, {10.17f, 25.09f, -100.17f});

        const auto sun  = MakeSunLight();
        const auto resA = BuildDirectionalShadowCascades(viewA, sun);
        const auto resB = BuildDirectionalShadowCascades(viewB, sun);
        ASSERT_TRUE(std::holds_alternative<ShadowCascadePlan>(resA));
        ASSERT_TRUE(std::holds_alternative<ShadowCascadePlan>(resB));

        const auto &planA = std::get<ShadowCascadePlan>(resA);
        const auto &planB = std::get<ShadowCascadePlan>(resB);
        for (uint32_t c = 0; c < 4; ++c) {
            const float t  = planA.cascades[c].texelSize;
            const float dx = (planB.cascades[c].minX - planA.cascades[c].minX) / t;
            const float dy = (planB.cascades[c].minY - planA.cascades[c].minY) / t;
            // Ortho origin shifts strictly by integer texels so shadow texels stay anchored in world space.
            EXPECT_NEAR(dx, std::round(dx), 1e-3f) << "cascade " << c;
            EXPECT_NEAR(dy, std::round(dy), 1e-3f) << "cascade " << c;
        }
    }

    TEST(SceneShadowTest, PerCascadeCullingExcludesFarAndDownstreamCastersButKeepsUpstreamBlockers)
    {
        PreparedViewData view;
        view.view.cameraPosition = {0.f, 10.f, 0.f};
        view.view.view           = MakeLookAtView(view.view.cameraPosition, {0.f, 10.f, -100.f});
        view.view.projection     = MakePerspectiveStandard(1.0472f, 16.f / 9.f, 0.25f, 4000.f);

        // Large ground plane forces full 500m shadow distance.
        view.draws.push_back(MakeBoxPacket({-2500.f, 0.f, -2500.f}, {2500.f, 1.f, 2500.f}));

        // 1) Near building inside Cascade 0.
        const AABB nearTower{{-5.f, 0.f, -20.f}, {5.f, 30.f, -10.f}};
        // 2) Upstream high blocker along -lightDir (light shines along (0, -1, 0) straight down -> above camera frustum!).
        const AABB overheadBridge{{-4.f, 140.f, -18.f}, {4.f, 155.f, -12.f}};
        // 3) Far 1,800 m tile well outside 500 m shadow distance.
        const AABB distantTile{{1700.f, 0.f, -1800.f}, {1900.f, 60.f, -1600.f}};
        // 4) Underground slab strictly downstream of Cascade 0 receivers along +lightDir (y in [-400, -350]).
        const AABB downstreamSlab{{-10.f, -400.f, -25.f}, {10.f, -350.f, -5.f}};

        view.shadowCasters.push_back(MakeBoxPacket(nearTower.min, nearTower.max));
        view.shadowCasters.push_back(MakeBoxPacket(overheadBridge.min, overheadBridge.max));
        view.shadowCasters.push_back(MakeBoxPacket(distantTile.min, distantTile.max));
        view.shadowCasters.push_back(MakeBoxPacket(downstreamSlab.min, downstreamSlab.max));

        const auto sun = MakeSunLight({0.f, -1.f, 0.f}, 500.f);
        const auto res = BuildDirectionalShadowCascades(view, sun);
        ASSERT_TRUE(std::holds_alternative<ShadowCascadePlan>(res));
        const auto &plan = std::get<ShadowCascadePlan>(res);

        EXPECT_TRUE(CasterIntersectsShadowCascade(plan, 0u, nearTower));
        EXPECT_TRUE(CasterIntersectsShadowCascade(plan, 0u, overheadBridge));
        EXPECT_FALSE(CasterIntersectsShadowCascade(plan, 0u, downstreamSlab));
        for (uint32_t c = 0; c < 4; ++c) {
            EXPECT_FALSE(CasterIntersectsShadowCascade(plan, c, distantTile)) << "cascade " << c;
        }
        // Overhead bridge at y=155 must pull Cascade 0 minZ upstream (lightForward=(0,-1,0), so lz=-y=-155).
        EXPECT_LE(plan.cascades[0].minZ, -155.f);
        // Distant tile must NOT bloat Cascade 0 depthRange to thousands of meters.
        EXPECT_LT(plan.cascades[0].depthRange, 300.f);
    }

    TEST(SceneShadowTest, SupportsReverseZInfiniteAndOrthographicCameras)
    {
        PreparedViewData revView;
        revView.view.cameraPosition = {0.f, 40.f, 0.f};
        revView.view.view           = MakeLookAtView(revView.view.cameraPosition, {0.f, 20.f, -200.f});
        revView.view.projection     = MakePerspectiveReverseInfinite(1.0472f, 16.f / 9.f, 0.25f);
        revView.view.depthMode      = RenderDepthMode::REVERSE;
        revView.draws.push_back(MakeBoxPacket({-1000.f, 0.f, -1000.f}, {1000.f, 80.f, 1000.f}));
        revView.shadowCasters = revView.draws;

        const auto sun    = MakeSunLight();
        const auto revRes = BuildDirectionalShadowCascades(revView, sun);
        ASSERT_TRUE(std::holds_alternative<ShadowCascadePlan>(revRes));
        const auto &revPlan = std::get<ShadowCascadePlan>(revRes);
        EXPECT_GT(revPlan.splits.x, 0.25f);
        EXPECT_LT(revPlan.splits.x, revPlan.splits.y);
        EXPECT_LT(revPlan.splits.y, revPlan.splits.z);
        EXPECT_LT(revPlan.splits.z, revPlan.splits.w);
        EXPECT_FLOAT_EQ(revPlan.splits.w, 600.f);

        PreparedViewData orthoView;
        orthoView.view.cameraPosition = {0.f, 0.f, -1.f};
        orthoView.view.view           = RenderIdentityMatrix();
        orthoView.view.projection     = RenderIdentityMatrix();
        orthoView.draws.push_back(MakeBoxPacket({-1.f, -1.f, 0.2f}, {1.f, 1.f, 0.8f}));
        orthoView.shadowCasters = orthoView.draws;

        const auto orthoRes = BuildDirectionalShadowCascades(orthoView, sun);
        ASSERT_TRUE(std::holds_alternative<ShadowCascadePlan>(orthoRes));
        const auto &orthoPlan = std::get<ShadowCascadePlan>(orthoRes);
        EXPECT_GT(orthoPlan.cameraForward.z, 0.99f);
        EXPECT_TRUE(orthoPlan.cascades[0].hasCasters);
        EXPECT_GT(orthoPlan.cascades[0].texelSize, 0.f);
    }

    TEST(SceneShadowTest, SanitizesInvalidConfigAndRejectsMissingBounds)
    {
        RenderLightDesc bad;
        bad.shadowDistance           = -100.f;
        bad.shadowCascadeCount       = 99u;
        bad.shadowResolution         = 123u;
        bad.shadowSplitLambda        = 5.f;
        bad.shadowTransitionFraction = -1.f;
        bad.shadowFadeFraction       = 9.f;
        bad.shadowDepthBias          = -3.f;
        bad.shadowSlopeBias          = 999.f;
        bad.shadowNormalBias         = std::numeric_limits<float>::quiet_NaN();

        const auto clean = SanitizeDirectionalShadowConfig(bad);
        EXPECT_FLOAT_EQ(clean.maxDistance, 600.f);
        EXPECT_EQ(clean.cascadeCount, 4u);
        EXPECT_EQ(clean.resolution, 512u);
        EXPECT_FLOAT_EQ(clean.splitLambda, 1.f);
        EXPECT_FLOAT_EQ(clean.transitionFraction, 0.f);
        EXPECT_FLOAT_EQ(clean.fadeFraction, 0.5f);
        EXPECT_FLOAT_EQ(clean.depthBiasTexels, 0.5f);
        EXPECT_FLOAT_EQ(clean.slopeBiasScale, 16.f);
        EXPECT_FLOAT_EQ(clean.normalBiasTexels, 1.5f);

        PreparedViewData missingBounds;
        missingBounds.shadowCasters.push_back(PreparedDrawPacket{});
        const auto err = BuildDirectionalShadowCascades(missingBounds, MakeSunLight());
        ASSERT_TRUE(std::holds_alternative<FrameError>(err));
        EXPECT_EQ(std::get<FrameError>(err).code, FrameErrorCode::UNSUPPORTED);
    }
} // namespace sky::aurora
