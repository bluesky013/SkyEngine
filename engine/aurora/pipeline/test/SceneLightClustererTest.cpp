//
// Created on 2026/12/15.
//

#include "SceneLightClusterer.h"

#include <aurora/pipeline/SceneGi.h>
#include <cmath>
#include <core/math/MathUtil.h>
#include <gtest/gtest.h>

namespace sky::aurora {
    namespace {
        PreparedViewData MakeClusterTestView()
        {
            PreparedViewData view;
            view.view.view       = Matrix4::Identity();
            view.view.projection = MakePerspective(60.f * 3.14159265f / 180.f, 16.f / 9.f, 0.25f, 2000.f);
            return view;
        }
    } // namespace

    TEST(SceneLightClustererTest, SupportsHundredsOfLightsAndBinsPunctualLightsIntoFrustumClusters)
    {
        auto view = MakeClusterTestView();
        // 1 directional sun + 64 streetlamp point lights distributed across the view frustum.
        PreparedPointLight sun;
        sun.light.kind      = RenderLightKind::DIRECTIONAL;
        sun.light.direction = {0.3f, -0.9f, -0.2f};
        sun.light.color     = {1.f, 0.95f, 0.85f};
        sun.light.intensity = 3.f;
        view.lights.push_back(sun);

        for (uint32_t i = 0; i < 64; ++i) {
            PreparedPointLight lamp;
            lamp.light.kind      = RenderLightKind::POINT;
            lamp.light.color     = {1.f, 0.8f, 0.5f};
            lamp.light.intensity = 5.f;
            lamp.light.range     = 25.f;
            const float x        = (static_cast<float>(i % 8) - 3.5f) * 20.f;
            const float z        = -15.f - static_cast<float>(i / 8) * 25.f;
            lamp.position        = {x, 5.f, z};
            view.lights.push_back(lamp);
        }

        ClusteredLightBuffers       buffers;
        shared::SceneLightingParams params{};
        ClusteredLightGridConfig    config{};
        std::string                 error;
        ASSERT_TRUE(BuildLightClusters(view, config, buffers, params, error)) << error;
        EXPECT_EQ(buffers.totalLights, 65u);
        EXPECT_EQ(buffers.directionalCount, 1u);
        EXPECT_EQ(buffers.lights.size(), 65u * 4u);
        EXPECT_FLOAT_EQ(params.lightCount.x, 65.f);
        EXPECT_FLOAT_EQ(params.lightCount.y, 1.f); // Clustered mode active (> 8 lights)
        EXPECT_FLOAT_EQ(params.clusterGrid.w, 1.f);

        const uint32_t clusterCount = config.gridX * config.gridY * config.gridZ;
        ASSERT_GT(buffers.clusters.size(), clusterCount);
        uint32_t nonEmptyClusters = 0;
        for (uint32_t ci = 0; ci < clusterCount; ++ci) {
            const uint32_t count = static_cast<uint32_t>(buffers.clusters[ci].y);
            if (count > 0) {
                ++nonEmptyClusters;
                const uint32_t offset = static_cast<uint32_t>(buffers.clusters[ci].x);
                EXPECT_GE(offset, clusterCount);
                EXPECT_LT(offset + (count + 3u) / 4u, buffers.clusters.size() + 1u);
            }
        }
        EXPECT_GT(nonEmptyClusters, 0u);
        EXPECT_LT(nonEmptyClusters, clusterCount);
    }

    TEST(SceneLightClustererTest, ClipmapGiOriginSnapsToVoxelGridAroundCamera)
    {
        SceneGiSettings settings;
        settings.spacing      = 4.f;
        settings.countX       = 8;
        settings.countY       = 4;
        settings.countZ       = 8;
        settings.followCamera = 1;

        const Vector3 originA = ComputeClipmapGiOrigin({100.2f, 12.1f, -249.8f}, settings);
        const Vector3 originB = ComputeClipmapGiOrigin({101.8f, 13.4f, -248.2f}, settings);
        // Sub-voxel camera motion keeps identical snapped origin (zero temporal probe swimming).
        EXPECT_FLOAT_EQ(originA.x, originB.x);
        EXPECT_FLOAT_EQ(originA.y, originB.y);
        EXPECT_FLOAT_EQ(originA.z, originB.z);
        EXPECT_FLOAT_EQ(std::fmod(std::abs(originA.x), settings.spacing), 0.f);

        // Moving by > 1 voxel advances origin cleanly by spacing.
        const Vector3 originC = ComputeClipmapGiOrigin({104.5f, 12.1f, -250.3f}, settings);
        EXPECT_FLOAT_EQ(originC.x, originA.x + settings.spacing);
    }
} // namespace sky::aurora
