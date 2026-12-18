//
// Created on 2026/12/16.
//

#include <pcg/city/UrbanDetailGen.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace sky::pcg::city::v2 {

    std::vector<UrbanDecalPlacement> GenerateRoadMarkingDecals(const Layout &layout, const RoadMarkingConfig &config)
    {
        std::vector<UrbanDecalPlacement> decals;
        for (const auto &strip : layout.roadSurfaces) {
            if (strip.slices.size() < 2) {
                continue;
            }
            const auto sliceCenter = [](const StripSlice &s) -> std::array<double, 3> {
                return {0.5 * (s.left[0] + s.right[0]), s.elevation, 0.5 * (s.left[1] + s.right[1])};
            };
            const auto sliceWidth = [](const StripSlice &s) -> double {
                return std::hypot(s.left[0] - s.right[0], s.left[1] - s.right[1]);
            };

            if (config.emitCenterStripes) {
                for (size_t i = 0; i + 1 < strip.slices.size(); ++i) {
                    const auto   c0  = sliceCenter(strip.slices[i]);
                    const auto   c1  = sliceCenter(strip.slices[i + 1]);
                    const double dx  = c1[0] - c0[0];
                    const double dy  = c1[1] - c0[1];
                    const double dz  = c1[2] - c0[2];
                    const double len = std::hypot(dx, dz);
                    if (len < 2.0) {
                        continue;
                    }
                    const double   yaw    = std::atan2(dx, dz);
                    const uint32_t chunks = std::max(1u, static_cast<uint32_t>(std::ceil(len / std::max(config.dashSegmentLength, 2.0))));
                    for (uint32_t k = 0; k < chunks; ++k) {
                        const double t0 = static_cast<double>(k) / static_cast<double>(chunks);
                        const double t1 = static_cast<double>(k + 1u) / static_cast<double>(chunks);
                        const double tm = 0.5 * (t0 + t1);
                        const double cl = (t1 - t0) * len;
                        decals.push_back(UrbanDecalPlacement{
                            .position  = {c0[0] + dx * tm, c0[1] + dy * tm + 0.05, c0[2] + dz * tm},
                            .yaw       = yaw,
                            .size      = {config.stripeWidth, 0.6, cl},
                            .color     = {0.95f, 0.92f, 0.78f, 0.9f},
                            .kind      = UrbanDecalKind::ROAD_STRIPE,
                            .sortOrder = 1,
                        });
                    }
                }
            }

            if (config.emitCrosswalks) {
                const auto emitCrosswalkAt = [&](size_t idxA, size_t idxB) {
                    const auto   cA  = sliceCenter(strip.slices[idxA]);
                    const auto   cB  = sliceCenter(strip.slices[idxB]);
                    const double dx  = cB[0] - cA[0];
                    const double dz  = cB[2] - cA[2];
                    const double len = std::hypot(dx, dz);
                    if (len < config.crosswalkInset + config.crosswalkLength * 0.5) {
                        return;
                    }
                    const double w   = sliceWidth(strip.slices[idxA]);
                    const double t   = config.crosswalkInset / len;
                    const double yaw = std::atan2(dx, dz) + std::numbers::pi * 0.5;
                    decals.push_back(UrbanDecalPlacement{
                        .position  = {cA[0] + dx * t, cA[1] + 0.05, cA[2] + dz * t},
                        .yaw       = yaw,
                        .size      = {config.crosswalkLength, 0.6, std::max(2.0, w - 1.2)},
                        .color     = {0.96f, 0.96f, 0.96f, 0.92f},
                        .kind      = UrbanDecalKind::ROAD_STRIPE,
                        .sortOrder = 2,
                    });
                };
                emitCrosswalkAt(0, 1);
                emitCrosswalkAt(strip.slices.size() - 1, strip.slices.size() - 2);
            }
        }
        return decals;
    }

    std::vector<UrbanLightPlacement> GenerateStreetLightPlacements(const Layout &layout, const StreetLightConfig &config)
    {
        std::vector<UrbanLightPlacement> lights;
        const double                     spacing = std::max(config.lampSpacing, 4.0);

        for (const auto &block : layout.blocks) {
            if (block.isWater || block.curb.size() < 3) {
                continue;
            }
            const size_t n = block.curb.size();
            for (size_t i = 0; i < n; ++i) {
                const auto  &a   = block.curb[i];
                const auto  &b   = block.curb[(i + 1) % n];
                const double dx  = b[0] - a[0];
                const double dz  = b[1] - a[1];
                const double len = std::hypot(dx, dz);
                if (len < spacing * 0.6) {
                    continue;
                }
                const double elevA = (i < block.buildableElevations.size()) ? block.buildableElevations[i] : 0.0;
                const double elevB = (((i + 1) % n) < block.buildableElevations.size()) ? block.buildableElevations[(i + 1) % n] : elevA;
                // Inward normal for CCW curb ring.
                const double inX = -dz / len;
                const double inZ = dx / len;
                const uint32_t count = std::max(1u, static_cast<uint32_t>(std::floor(len / spacing)));
                for (uint32_t k = 0; k < count; ++k) {
                    const double t = (static_cast<double>(k) + 0.5) / static_cast<double>(count);
                    const double x = a[0] + dx * t + inX * config.curbOffset;
                    const double z = a[1] + dz * t + inZ * config.curbOffset;
                    const double y = elevA + (elevB - elevA) * t + config.lampHeight;
                    lights.push_back(UrbanLightPlacement{
                        .position  = {x, y, z},
                        .color     = {1.0f, 0.85f, 0.62f},
                        .intensity = config.intensity,
                        .range     = config.range,
                    });
                }
            }
        }
        return lights;
    }

    UrbanExclusionZones GenerateUrbanExclusionZones(const Layout &layout, const BuildingLayout &buildings, double margin)
    {
        UrbanExclusionZones zones;
        const double        m = std::max(0.0, margin);

        for (const auto &strip : layout.roadSurfaces) {
            if (strip.slices.size() < 2) {
                continue;
            }
            ExclusionCorridor2D corridor;
            double              maxW = 0.0;
            corridor.points.reserve(strip.slices.size());
            for (const auto &s : strip.slices) {
                corridor.points.push_back({0.5 * (s.left[0] + s.right[0]), 0.5 * (s.left[1] + s.right[1])});
                maxW = std::max(maxW, std::hypot(s.left[0] - s.right[0], s.left[1] - s.right[1]));
            }
            corridor.halfWidth = maxW * 0.5 + m;
            zones.roadCorridors.push_back(std::move(corridor));
        }

        zones.buildingBoxes.reserve(buildings.buildings.size());
        for (const auto &b : buildings.buildings) {
            if (b.footprint.empty()) {
                continue;
            }
            double minX = std::numeric_limits<double>::max(), maxX = std::numeric_limits<double>::lowest();
            double minZ = minX, maxZ = maxX;
            for (const auto &p : b.footprint) {
                minX = std::min(minX, p[0]);
                maxX = std::max(maxX, p[0]);
                minZ = std::min(minZ, p[1]);
                maxZ = std::max(maxZ, p[1]);
            }
            zones.buildingBoxes.push_back({{minX - m, minZ - m}, {maxX + m, maxZ + m}});
        }
        return zones;
    }

    uint32_t GenerateBridgesAndViaducts(const Network &network, const ProceduralCityParams &params, ProcMesh &outMesh)
    {
        uint32_t built = 0;
        for (const auto &road : network.roads) {
            if (road.path.segments.empty()) {
                continue;
            }
            path::PathSampler sampler;
            std::string       why;
            if (!sampler.Build(road.path, network.profile.sampling, why)) {
                continue;
            }
            const auto &knots = sampler.Knots();
            if (knots.size() < 2) {
                continue;
            }

            bool spansRiver = false;
            if (params.enableRiver) {
                const double zMin = params.riverCenterZ - params.riverHalfWidth;
                const double zMax = params.riverCenterZ + params.riverHalfWidth;
                for (const auto &k : knots) {
                    if (k.position[2] >= zMin && k.position[2] <= zMax) {
                        spansRiver = true;
                        break;
                    }
                }
            }
            if (!road.elevated && !spansRiver) {
                continue;
            }

            BridgeSpec spec;
            spec.deckWidth   = road.width + road.sidewalk;
            spec.pierSpacing = road.elevated ? 28.0 : 20.0;
            spec.groundY     = spansRiver ? -2.5 : 0.0;
            spec.centerline.reserve(knots.size());
            for (const auto &k : knots) {
                path::Point pt = k.position;
                if (spansRiver && !road.elevated) {
                    // Slight architectural arch lift across the water channel.
                    const double distFromRiver = std::abs(pt[2] - params.riverCenterZ);
                    const double u             = std::clamp(1.0 - distFromRiver / std::max(params.riverHalfWidth, 1.0), 0.0, 1.0);
                    pt[1] += 2.2 * u * u * (3.0 - 2.0 * u);
                }
                spec.centerline.push_back(pt);
            }
            if (BuildBridgeStructure(spec, outMesh)) {
                ++built;
            }
        }
        return built;
    }

    bool GenerateRingViaductMesh(const RingViaductConfig &config, ProcMesh &outMesh)
    {
        if (config.radiusX <= 20.0 || config.radiusZ <= 20.0 || config.segments < 8) {
            return false;
        }
        BridgeSpec spec;
        spec.deckWidth   = config.deckWidth;
        spec.pierSpacing = config.pierSpacing;
        spec.groundY     = config.groundY;
        spec.centerline.reserve(static_cast<size_t>(config.segments) + 1u);
        for (uint32_t i = 0; i <= config.segments; ++i) {
            const double angle = (2.0 * std::numbers::pi * static_cast<double>(i)) / static_cast<double>(config.segments);
            spec.centerline.push_back({std::cos(angle) * config.radiusX, config.clearanceY, std::sin(angle) * config.radiusZ});
        }
        return BuildBridgeStructure(spec, outMesh);
    }

} // namespace sky::pcg::city::v2
