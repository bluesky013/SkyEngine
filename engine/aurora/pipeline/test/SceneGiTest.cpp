//
// Created on 2026/11/28.
//

#include "SceneGiGeometry.h"
#include "SceneVctRenderer.h"
#include <algorithm>
#include <aurora/pipeline/SceneGi.h>
#include <gtest/gtest.h>
#include <limits>

using namespace sky::aurora;

TEST(SceneGi, ValidatesFiniteVolumeExclusiveEnumAndBudgets)
{
    EXPECT_FALSE(ValidateSceneGi({}));
    for (uint32_t failure = 0; failure < 12; ++failure) {
        SceneGiSettings settings;
        if (failure == 0)
            settings.countX = UINT32_MAX;
        if (failure == 1)
            settings.countY = 1;
        if (failure == 2)
            settings.countX = settings.countY = settings.countZ = 32;
        if (failure == 3)
            settings.raysPerProbe = 33;
        if (failure == 4)
            settings.probesPerFrame = 0;
        if (failure == 5)
            settings.debug = SceneGiDebug::END;
        if (failure == 6)
            settings.debug = static_cast<SceneGiDebug>(UINT32_MAX);
        if (failure == 7)
            settings.origin.x = std::numeric_limits<float>::infinity();
        if (failure == 8)
            settings.spacing = std::numeric_limits<float>::quiet_NaN();
        if (failure == 9)
            settings.historyWeight = 1;
        if (failure == 10)
            settings.normalBias = settings.spacing;
        if (failure == 11)
            settings.enabled = 2;
        EXPECT_TRUE(ValidateSceneGi(settings)) << failure;
    }
    SceneGiSettings last;
    last.debug  = SceneGiDebug::INDIRECT_ONLY;
    last.countX = last.countY = last.countZ = 16;
    last.raysPerProbe                       = 256;
    EXPECT_FALSE(ValidateSceneGi(last));
}

TEST(SceneVct, DirtyCellsCoverOldAndNewBoundsWithoutOverlappingWrites)
{
    using namespace sky;
    SceneGiSettings settings;
    settings.origin  = {};
    settings.spacing = 1;
    settings.countX = settings.countY = settings.countZ = 3;
    settings.vctResolution                              = 32;
    SceneGiGeometry before;
    SceneGiInstance instance;
    instance.source.entity = {{0, 1}, {0, 1}};
    instance.bounds        = {{.4f, .4f, .4f}, {.6f, .6f, .6f}};
    before.contributors.push_back(instance);
    auto after                               = before;
    after.contributors[0].source.world.v[12] = 1;
    after.contributors[0].bounds             = {{1.4f, .4f, .4f}, {1.6f, .6f, .6f}};
    const auto regions                       = BuildSceneVctRegions(settings, &before, after);
    EXPECT_FALSE(regions.full);
    EXPECT_LT(regions.voxels, 32u * 32u * 32u / 10u);
    const auto           extent = SceneVctAtlasExtent(32);
    std::vector<uint8_t> writes(extent.width * extent.height, 0);
    uint32_t             count = 0;
    for (const auto &rect : regions.rectangles) {
        ASSERT_GE(rect.offset.x, 0);
        ASSERT_GE(rect.offset.y, 0);
        ASSERT_LE(uint32_t(rect.offset.x) + rect.extent.width, extent.width);
        ASSERT_LE(uint32_t(rect.offset.y) + rect.extent.height, extent.height);
        for (uint32_t y = 0; y < rect.extent.height; ++y)
            for (uint32_t x = 0; x < rect.extent.width; ++x) {
                EXPECT_EQ(writes[rect.offset.x + x + extent.width * (rect.offset.y + y)]++, 0);
                ++count;
            }
    }
    EXPECT_EQ(count, regions.voxels);
    const auto covered = [&](uint32_t x, uint32_t y, uint32_t z) { return writes[(z % 8) * 32 + x + extent.width * ((z / 8) * 32 + y)] != 0; };
    EXPECT_TRUE(covered(8, 8, 8));
    EXPECT_TRUE(covered(24, 8, 8));
    EXPECT_FALSE(covered(16, 8, 8));
    auto removed = after;
    removed.contributors.clear();
    EXPECT_GT(BuildSceneVctRegions(settings, &after, removed).voxels, 0u);
    EXPECT_EQ(BuildSceneVctRegions(settings, &before, before).voxels, 0u);
    auto unchanged = before;
    EXPECT_EQ(BuildSceneVctRegions(settings, &before, unchanged).voxels, 0u);
    unchanged.contributors[0].albedo = {1, 0, 0};
    EXPECT_GT(BuildSceneVctRegions(settings, &before, unchanged).voxels, 0u);
    EXPECT_TRUE(BuildSceneVctRegions(settings, nullptr, before).full);
    settings.vctForceFullUpdate = 1;
    EXPECT_TRUE(BuildSceneVctRegions(settings, &before, before).full);
}

TEST(SceneVct, ResolutionMethodAndFullUpdateHaveExplicitBoundaries)
{
    SceneGiSettings settings;
    settings.method = SceneGiMethod::VCT;
    for (const auto resolution : {32u, 64u}) {
        settings.vctResolution = resolution;
        EXPECT_FALSE(ValidateSceneGi(settings));
        const auto extent = SceneVctAtlasExtent(resolution);
        EXPECT_EQ(extent.width * extent.height, resolution * resolution * resolution);
    }
    for (const auto cones : {4u, 7u}) {
        settings.vctConeCount = cones;
        EXPECT_FALSE(ValidateSceneGi(settings));
    }
    for (const auto cones : {0u, 3u, 5u, 6u, 8u, UINT32_MAX}) {
        settings.vctConeCount = cones;
        EXPECT_TRUE(ValidateSceneGi(settings));
    }
    settings.vctConeCount  = 4;
    settings.vctResolution = 48;
    EXPECT_TRUE(ValidateSceneGi(settings));
    settings.vctResolution = 64;
    settings.method        = SceneGiMethod::VCT_PROBES;
    EXPECT_FALSE(ValidateSceneGi(settings));
    settings.method = SceneGiMethod::END;
    EXPECT_TRUE(ValidateSceneGi(settings));
    settings.method = static_cast<SceneGiMethod>(UINT32_MAX);
    EXPECT_TRUE(ValidateSceneGi(settings));
    settings.method             = SceneGiMethod::VCT;
    settings.vctForceFullUpdate = 2;
    EXPECT_TRUE(ValidateSceneGi(settings));
}

TEST(SceneVct, DirtyBoundsCoverRoundedVoxelCentersAtLargeOrigins)
{
    using namespace sky;
    for (const float origin : {-100000.f, 100000.f}) {
        for (uint32_t axis = 0; axis < 3; ++axis) {
            for (const uint32_t resolution : {32u, 64u}) {
                SCOPED_TRACE(origin);
                SCOPED_TRACE(axis);
                SCOPED_TRACE(resolution);
                SceneGiSettings settings;
                settings.origin         = {};
                settings.origin.v[axis] = origin;
                settings.spacing        = .05f;
                settings.countX = settings.countY = settings.countZ = 2;
                settings.normalBias                                 = .001f;
                settings.vctResolution                              = resolution;
                settings.method                                     = SceneGiMethod::VCT;
                ASSERT_FALSE(ValidateSceneGi(settings));
                SceneGiGeometry before;
                SceneGiInstance instance;
                instance.source.entity      = {{0, 1}, {0, 1}};
                const float plane           = origin + .0234375f;
                instance.bounds             = {{0, 0, 0}, {.05f, .05f, .05f}};
                instance.bounds.min.v[axis] = instance.bounds.max.v[axis] = plane;
                instance.source.world.v[12 + axis]                        = plane;
                before.contributors.push_back(instance);
                auto after = before;
                after.contributors[0].source.world.v[12 + axis] += .0078125f;
                after.contributors[0].bounds.min.v[axis] += .0078125f;
                after.contributors[0].bounds.max.v[axis] += .0078125f;
                const auto regions = BuildSceneVctRegions(settings, &before, after);
                ASSERT_FALSE(regions.full);
                const auto           extent  = SceneVctAtlasExtent(resolution);
                const uint32_t       columns = extent.width / resolution;
                std::vector<uint8_t> covered(extent.width * extent.height, 0);
                for (const auto &rect : regions.rectangles)
                    for (uint32_t y = 0; y < rect.extent.height; ++y)
                        for (uint32_t x = 0; x < rect.extent.width; ++x)
                            covered[rect.offset.x + x + extent.width * (rect.offset.y + y)] = 1;
                uint32_t touched = 0, missed = 0;
                for (uint32_t z = 0; z < resolution; ++z)
                    for (uint32_t y = 0; y < resolution; ++y)
                        for (uint32_t x = 0; x < resolution; ++x) {
                            const uint32_t cell[]{x, y, z};
                            const float    center   = origin + (float(cell[axis]) + .5f) * settings.spacing / float(resolution);
                            const float    halfSize = settings.spacing / (2 * resolution);
                            for (const float position : {plane, plane + .0078125f}) {
                                if (center + halfSize < position || center - halfSize > position)
                                    continue;
                                ++touched;
                                missed += !covered[(z % columns) * resolution + x + extent.width * ((z / columns) * resolution + y)];
                            }
                        }
                EXPECT_GT(touched, 0u);
                EXPECT_EQ(missed, 0u);
            }
        }
    }
}
