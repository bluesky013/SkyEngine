//
// Created on 2026/12/15.
//

#include <pcg/city/CityProcedural.h>

#include <algorithm>
#include <cmath>
#include <core/hash/Sha256.h>
#include <numbers>
#include <unordered_map>

namespace sky::pcg::city::v2 {
    namespace {
        uint64_t HashTuple(uint64_t seed, uint64_t a, uint64_t b, uint64_t c)
        {
            uint64_t x = seed ^ 0x9e3779b97f4a7c15ULL;
            auto     mix = [&](uint64_t v) {
                x ^= v + 0x9e3779b97f4a7c15ULL + (x << 6) + (x >> 2);
                x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
                x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
                x ^= (x >> 31);
            };
            mix(a);
            mix(b);
            mix(c);
            return x;
        }

        double HashUnit(uint64_t seed, uint64_t a, uint64_t b, uint64_t c)
        {
            return static_cast<double>(HashTuple(seed, a, b, c) >> 11) * (1.0 / 9007199254740992.0);
        }

        uint64_t HashString(uint64_t seed, const std::string &text)
        {
            std::vector<uint8_t> bytes;
            bytes.reserve(8 + text.size());
            for (uint32_t i = 0; i < 8; ++i)
                bytes.push_back(static_cast<uint8_t>(seed >> (i * 8)));
            bytes.insert(bytes.end(), text.begin(), text.end());
            const auto digest = Sha256(bytes);
            uint64_t   out    = 0;
            for (uint32_t i = 0; i < 8; ++i)
                out = (out << 8) | digest[i];
            return out;
        }

        double Snap(double v)
        {
            return std::llround(v * 1000.0) * 0.001;
        }

        bool PointInRing(const Ring &ring, Point2 p)
        {
            bool inside = false;
            for (size_t i = 0; i < ring.size(); ++i) {
                const auto &a = ring[i];
                const auto &b = ring[(i + 1) % ring.size()];
                if ((a[1] > p[1]) != (b[1] > p[1])) {
                    const double cross = (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0]);
                    if ((b[1] > a[1] && cross > 0.0) || (b[1] < a[1] && cross < 0.0))
                        inside = !inside;
                }
            }
            return inside;
        }

        Point2 RingCentroid(const Ring &ring)
        {
            if (ring.empty())
                return {0.0, 0.0};
            double sx = 0.0, sz = 0.0;
            for (const auto &p : ring) {
                sx += p[0];
                sz += p[1];
            }
            const double inv = 1.0 / static_cast<double>(ring.size());
            return {sx * inv, sz * inv};
        }

        uint32_t LineRank(uint32_t index, uint32_t count, uint32_t arterialEvery, uint32_t collectorEvery)
        {
            if (index == 0 || index == count)
                return 2u;
            if (arterialEvery > 0 && (index % arterialEvery) == 0)
                return 2u;
            if (collectorEvery > 0 && (index % collectorEvery) == 0)
                return 1u;
            return 0u;
        }

        double EvalTerrainElevation(const ProceduralCityParams &params, double x, double z, double safeAmplitude)
        {
            if (safeAmplitude <= 0.0)
                return 0.0;
            const double k = (2.0 * std::numbers::pi) / std::max(params.elevationWavelength, 100.0);
            const double phaseX = HashUnit(params.seed, 101, 0, 0) * 2.0 * std::numbers::pi;
            const double phaseZ = HashUnit(params.seed, 102, 0, 0) * 2.0 * std::numbers::pi;
            const double h1     = std::sin(x * k + phaseX) * std::cos(z * k + phaseZ);
            const double h2     = 0.35 * std::sin((x + z) * k * 0.7 + phaseX * 0.5);
            return Snap(safeAmplitude * (h1 + h2) / 1.35);
        }
    } // namespace

    bool GenerateProceduralCityNetwork(const ProceduralCityParams &params, Network &output, Diagnostic &error)
    {
        if (!std::isfinite(params.widthMeters) || !std::isfinite(params.depthMeters) || !std::isfinite(params.blockSpanX) ||
            !std::isfinite(params.blockSpanZ) || params.widthMeters < 80.0 || params.depthMeters < 80.0 || params.blockSpanX < 40.0 ||
            params.blockSpanZ < 40.0) {
            error = {"procedural", "params", "city", "dimensions", "invalid city extent or block span"};
            return false;
        }
        const double halfW = params.widthMeters * 0.5;
        const double halfD = params.depthMeters * 0.5;
        const geometry::PlanarLimits limits{};
        if (halfW > limits.maxCoordinate - 32.0 || halfD > limits.maxCoordinate - 32.0) {
            error = {"procedural", "bounds", "city", "extent", "city extent exceeds planar coordinate bounds"};
            return false;
        }
        if (!std::isfinite(params.organicJitter) || params.organicJitter < 0.0 || params.organicJitter > 0.18 ||
            !std::isfinite(params.curveOffset) || params.curveOffset < 0.0 || params.curveOffset > 8.0 ||
            !std::isfinite(params.elevationAmplitude) || params.elevationAmplitude < 0.0) {
            error = {"procedural", "params", "city", "geometry", "invalid jitter, curve offset, or elevation amplitude"};
            return false;
        }
        for (const auto w : {params.arterialWidth, params.collectorWidth, params.localWidth})
            if (!std::isfinite(w) || w < 4.0 || w > 60.0) {
                error = {"procedural", "params", "city", "roadWidth", "invalid road width"};
                return false;
            }
        for (const auto s : {params.arterialSidewalk, params.collectorSidewalk, params.localSidewalk})
            if (!std::isfinite(s) || s < 1.0 || s > 15.0) {
                error = {"procedural", "params", "city", "sidewalk", "invalid sidewalk width"};
                return false;
            }

        const uint32_t cols = std::max(2u, static_cast<uint32_t>(std::llround(params.widthMeters / params.blockSpanX)));
        const uint32_t rows = std::max(2u, static_cast<uint32_t>(std::llround(params.depthMeters / params.blockSpanZ)));
        const double   stepX = params.widthMeters / static_cast<double>(cols);
        const double   stepZ = params.depthMeters / static_cast<double>(rows);
        const double   minRequiredRoadLen = std::max({params.arterialWidth, params.collectorWidth, params.localWidth}) * 4.2;
        if (stepX < minRequiredRoadLen || stepZ < minRequiredRoadLen) {
            error = {"procedural", "params", "city", "blockSpan", "block span too small for configured road width"};
            return false;
        }

        // Clamp elevation amplitude so every generated segment respects profile.maxGrade.
        double safeAmplitude = 0.0;
        if (params.elevationAmplitude > 0.0 && params.profile.maxGrade > 0.0) {
            const double maxDerivPerUnitAmp = (2.0 * std::numbers::pi / std::max(params.elevationWavelength, 100.0)) * 1.4;
            const double maxAmp             = (params.profile.maxGrade * 0.75) / maxDerivPerUnitAmp;
            safeAmplitude                   = std::min(params.elevationAmplitude, maxAmp);
        }

        // Optional river corridor occupies one horizontal row band when rows >= 3.
        int32_t riverRow = -1;
        if (params.enableRiver && rows >= 3) {
            const double relZ = (params.riverCenterZ + halfD) / stepZ;
            riverRow          = std::clamp(static_cast<int32_t>(std::floor(relZ)), 1, static_cast<int32_t>(rows) - 2);
        }
        const uint32_t bridgeSpacing = std::max(1u, params.bridgeSpacingBlocks);

        Network result;
        result.seed    = params.seed;
        result.profile = params.profile;

        const size_t nodeCount = static_cast<size_t>(cols + 1) * static_cast<size_t>(rows + 1);
        result.nodes.reserve(nodeCount);
        const auto nodeIndex = [&](uint32_t ix, uint32_t iz) -> size_t {
            return static_cast<size_t>(iz) * static_cast<size_t>(cols + 1) + static_cast<size_t>(ix);
        };

        for (uint32_t iz = 0; iz <= rows; ++iz) {
            const uint32_t rankZ = LineRank(iz, rows, params.arterialEvery, params.collectorEvery);
            for (uint32_t ix = 0; ix <= cols; ++ix) {
                const uint32_t rankX = LineRank(ix, cols, params.arterialEvery, params.collectorEvery);
                double         x     = -halfW + static_cast<double>(ix) * stepX;
                double         z     = -halfD + static_cast<double>(iz) * stepZ;
                const bool     onBoundary = ix == 0 || ix == cols || iz == 0 || iz == rows;
                const bool     onRiverSouth = riverRow >= 0 && static_cast<int32_t>(iz) == riverRow;
                const bool     onRiverNorth = riverRow >= 0 && static_cast<int32_t>(iz) == riverRow + 1;
                const bool     onRiverBank  = onRiverSouth || onRiverNorth;
                if (onRiverBank && !onBoundary) {
                    const uint32_t spanStart = (ix / bridgeSpacing) * bridgeSpacing;
                    const uint32_t spanEnd   = std::min(cols, spanStart + bridgeSpacing);
                    if (ix > spanStart && ix < spanEnd) {
                        const double t   = static_cast<double>(ix - spanStart) / static_cast<double>(spanEnd - spanStart);
                        const double bow = 4.0 * t * (1.0 - t) * std::min(stepZ * 0.08, 6.0);
                        z += onRiverSouth ? -bow : +bow;
                    }
                } else if (!onBoundary && !onRiverBank && params.organicJitter > 0.0) {
                    const double scale = (rankX == 2u || rankZ == 2u) ? (params.organicJitter * 0.35) : params.organicJitter;
                    const double jx    = (HashUnit(params.seed, ix, iz, 1) * 2.0 - 1.0) * stepX * scale;
                    const double jz    = (HashUnit(params.seed, ix, iz, 2) * 2.0 - 1.0) * stepZ * scale;
                    x += jx;
                    z += jz;
                }
                x = Snap(x);
                z = Snap(z);
                double y = EvalTerrainElevation(params, x, z, safeAmplitude);
                if (onRiverBank)
                    y = 0.0;
                result.nodes.push_back({"n_" + std::to_string(ix) + "_" + std::to_string(iz), {x, z}, y});
            }
        }

        const auto roadSpecs = [&](uint32_t rank, double &width, double &sidewalk) {
            if (rank >= 2u) {
                width    = params.arterialWidth;
                sidewalk = params.arterialSidewalk;
            } else if (rank == 1u) {
                width    = params.collectorWidth;
                sidewalk = params.collectorSidewalk;
            } else {
                width    = params.localWidth;
                sidewalk = params.localSidewalk;
            }
        };

        const auto addRoad = [&](std::string id, size_t idxA, size_t idxB, uint32_t rank, bool allowCurve, uint64_t curveTag) {
            const auto &a = result.nodes[idxA];
            const auto &b = result.nodes[idxB];
            Road        road;
            road.id    = std::move(id);
            road.start = a.id;
            road.end   = b.id;
            road.rank  = rank;
            roadSpecs(rank, road.width, road.sidewalk);

            const double dx  = b.position[0] - a.position[0];
            const double dz  = b.position[1] - a.position[1];
            const double len = std::hypot(dx, dz);
            path::Segment seg;
            if (allowCurve && params.curveOffset > 0.0 && len > (road.width + road.sidewalk * 2.0) * 5.0) {
                const double sign = HashUnit(params.seed, curveTag, idxA, idxB) < 0.5 ? -1.0 : 1.0;
                const double mag  = std::min(params.curveOffset, len * 0.06) * sign;
                const double nx   = -dz / len;
                const double nz   = dx / len;
                const double y1   = a.elevation + (b.elevation - a.elevation) / 3.0;
                const double y2   = a.elevation + (b.elevation - a.elevation) * 2.0 / 3.0;
                seg.kind          = path::SegmentKind::BEZIER;
                seg.control       = {{{a.position[0], a.elevation, a.position[1]},
                                      {Snap(a.position[0] + dx / 3.0 + nx * mag), Snap(y1), Snap(a.position[1] + dz / 3.0 + nz * mag)},
                                      {Snap(a.position[0] + dx * 2.0 / 3.0 + nx * mag), Snap(y2), Snap(a.position[1] + dz * 2.0 / 3.0 + nz * mag)},
                                      {b.position[0], b.elevation, b.position[1]}}};
            } else {
                seg.kind    = path::SegmentKind::LINEAR;
                seg.control = {{{a.position[0], a.elevation, a.position[1]},
                                {Snap(a.position[0] + dx / 3.0), Snap(a.elevation + (b.elevation - a.elevation) / 3.0), Snap(a.position[1] + dz / 3.0)},
                                {Snap(a.position[0] + dx * 2.0 / 3.0), Snap(a.elevation + (b.elevation - a.elevation) * 2.0 / 3.0),
                                 Snap(a.position[1] + dz * 2.0 / 3.0)},
                                {b.position[0], b.elevation, b.position[1]}}};
            }
            road.path.segments.push_back(seg);
            result.roads.push_back(std::move(road));
        };

        result.roads.reserve(static_cast<size_t>(cols) * (rows + 1) + static_cast<size_t>(rows) * (cols + 1));
        for (uint32_t iz = 0; iz <= rows; ++iz) {
            const uint32_t rank = LineRank(iz, rows, params.arterialEvery, params.collectorEvery);
            const bool     isRiverEmbankment = riverRow >= 0 && (static_cast<int32_t>(iz) == riverRow || static_cast<int32_t>(iz) == riverRow + 1);
            for (uint32_t ix = 0; ix < cols; ++ix) {
                const bool curve = !isRiverEmbankment && iz > 0 && iz < rows && rank == 1u && ((ix + iz) % 2 == 0);
                addRoad("h_" + std::to_string(ix) + "_" + std::to_string(iz), nodeIndex(ix, iz), nodeIndex(ix + 1, iz),
                        isRiverEmbankment ? std::max(rank, 1u) : rank, curve, 1000u + iz);
            }
        }
        for (uint32_t ix = 0; ix <= cols; ++ix) {
            const uint32_t rank = LineRank(ix, cols, params.arterialEvery, params.collectorEvery);
            for (uint32_t iz = 0; iz < rows; ++iz) {
                if (riverRow >= 0 && static_cast<int32_t>(iz) == riverRow) {
                    const bool isBridge = ix == 0 || ix == cols || rank >= 2u || (ix % bridgeSpacing == 0);
                    if (!isBridge)
                        continue;
                }
                const bool curve = ix > 0 && ix < cols && rank == 1u && ((ix + iz) % 2 == 1) && (riverRow < 0 || static_cast<int32_t>(iz) != riverRow);
                addRoad("v_" + std::to_string(ix) + "_" + std::to_string(iz), nodeIndex(ix, iz), nodeIndex(ix, iz + 1), rank, curve, 2000u + ix);
            }
        }

        output = std::move(result);
        return true;
    }

    void AssignProceduralDistricts(const ProceduralCityParams &params, Layout &layout)
    {
        const double halfW = std::max(params.widthMeters * 0.5, 1.0);
        const double halfD = std::max(params.depthMeters * 0.5, 1.0);
        const double stepZ = params.depthMeters / static_cast<double>(std::max(2u, static_cast<uint32_t>(std::llround(params.depthMeters / std::max(params.blockSpanZ, 40.0)))));
        double       riverMinZ = 1e18, riverMaxZ = -1e18;
        if (params.enableRiver) {
            const uint32_t rows     = std::max(2u, static_cast<uint32_t>(std::llround(params.depthMeters / std::max(params.blockSpanZ, 40.0))));
            const int32_t  riverRow = std::clamp(static_cast<int32_t>(std::floor((params.riverCenterZ + halfD) / stepZ)), 1, static_cast<int32_t>(rows) - 2);
            riverMinZ               = -halfD + static_cast<double>(riverRow) * stepZ;
            riverMaxZ               = riverMinZ + stepZ;
        }

        std::unordered_map<std::string, DistrictKind> blockDistricts;
        blockDistricts.reserve(layout.blocks.size());
        for (auto &block : layout.blocks) {
            const auto   c = RingCentroid(block.buildable.empty() ? block.curb : block.buildable);
            const double nx = c[0] / halfW;
            const double nz = c[1] / halfD;
            const double r  = std::hypot(nx, nz);
            const double u  = static_cast<double>(HashString(params.seed, block.id + "/district") >> 11) * (1.0 / 9007199254740992.0);
            block.isPark    = false;
            block.isWater   = false;

            if (params.enableRiver && c[1] >= riverMinZ && c[1] <= riverMaxZ) {
                block.district = DistrictKind::WATERFRONT;
                block.isPark   = true;
                block.isWater  = true;
            } else if (r <= params.cbdRadiusFraction) {
                block.district = DistrictKind::CBD;
            } else if (params.enableRiver && (std::abs(c[1] - riverMinZ) <= stepZ * 0.85 || std::abs(c[1] - riverMaxZ) <= stepZ * 0.85)) {
                block.district = DistrictKind::WATERFRONT;
            } else if (u < params.parkFraction && r > params.cbdRadiusFraction * 0.6) {
                block.district = DistrictKind::PARK;
                block.isPark   = true;
            } else if (r <= params.commercialRadiusFraction) {
                block.district = (u < 0.25) ? DistrictKind::CIVIC : DistrictKind::COMMERCIAL;
            } else {
                const double ang     = std::atan2(nz, nx);
                const double delta   = std::abs(std::remainder(ang - params.industrialSectorAngle, 2.0 * std::numbers::pi));
                block.district       = (delta < 0.65) ? DistrictKind::INDUSTRIAL : DistrictKind::RESIDENTIAL;
            }
            blockDistricts.emplace(block.id, block.district);
        }

        for (auto &lot : layout.lots) {
            if (const auto it = blockDistricts.find(lot.block); it != blockDistricts.end())
                lot.district = it->second;
        }
    }

    bool BuildStreetFurniture(const Layout                &layout,
                              const StreetFurnitureConfig &config,
                              uint64_t                     seed,
                              std::vector<Placement>      &output,
                              Diagnostic                  &error)
    {
        if (!std::isfinite(config.lampSpacing) || config.lampSpacing <= 0.0 || !std::isfinite(config.treeSpacing) ||
            config.treeSpacing <= 0.0 || !std::isfinite(config.benchSpacing) || config.benchSpacing <= 0.0 ||
            !std::isfinite(config.parkTreeSpacing) || config.parkTreeSpacing <= 0.0 || !std::isfinite(config.curbOffset) ||
            config.curbOffset < 0.0 || !std::isfinite(config.cornerClearance) || config.cornerClearance < 0.0) {
            error = {"furniture", "config", "streetFurniture", "spacing", "invalid street furniture spacing parameters"};
            return false;
        }

        std::vector<Placement> placements;
        const auto sampleStrip = [&](const SidewalkStrip &strip, double dist, Point2 &pos, double &elev, double &yaw) -> bool {
            if (strip.curb.size() < 2 || strip.distances.size() != strip.curb.size() || strip.buildable.size() != strip.curb.size())
                return false;
            const auto it  = std::upper_bound(strip.distances.begin(), strip.distances.end(), dist);
            const auto idx = std::min(strip.curb.size() - 2, static_cast<size_t>(std::max<ptrdiff_t>(0, it - strip.distances.begin() - 1)));
            const double span = strip.distances[idx + 1] - strip.distances[idx];
            const double t    = span > 1e-9 ? std::clamp((dist - strip.distances[idx]) / span, 0.0, 1.0) : 0.0;
            const auto  &c0   = strip.curb[idx], &c1 = strip.curb[idx + 1];
            const auto  &b0   = strip.buildable[idx], &b1 = strip.buildable[idx + 1];
            const Point2 cp{c0[0] + (c1[0] - c0[0]) * t, c0[1] + (c1[1] - c0[1]) * t};
            const Point2 bp{b0[0] + (b1[0] - b0[0]) * t, b0[1] + (b1[1] - b0[1]) * t};
            const double dx   = c1[0] - c0[0];
            const double dz   = c1[1] - c0[1];
            const double slen = std::hypot(dx, dz);
            if (slen < 1e-6)
                return false;
            const double inX = bp[0] - cp[0];
            const double inZ = bp[1] - cp[1];
            const double inL = std::hypot(inX, inZ);
            const double off = inL > 1e-6 ? std::min(config.curbOffset, inL * 0.45) / inL : 0.0;
            pos              = {cp[0] + inX * off, cp[1] + inZ * off};
            elev             = strip.elevations.size() == strip.curb.size()
                                   ? strip.elevations[idx] + (strip.elevations[idx + 1] - strip.elevations[idx]) * t
                                   : 0.0;
            yaw              = -std::atan2(dz, dx);
            return true;
        };

        for (const auto &block : layout.blocks) {
            for (size_t sIdx = 0; sIdx < block.sidewalks.size(); ++sIdx) {
                const auto &strip = block.sidewalks[sIdx];
                if (strip.distances.size() < 2)
                    continue;
                const double totalLen = strip.distances.back();
                const double startD   = config.cornerClearance;
                const double endD     = totalLen - config.cornerClearance;

                if (!config.signalToken.empty() && totalLen > config.cornerClearance * 1.5) {
                    Point2 pos{};
                    double elev = 0.0, yaw = 0.0;
                    if (sampleStrip(strip, std::min(2.5, totalLen * 0.25), pos, elev, yaw)) {
                        placements.push_back({block.id + "/furniture/signal/" + std::to_string(sIdx), block.id, config.signalToken,
                                              {pos[0], elev, pos[1]}, yaw});
                    }
                }
                if (endD <= startD)
                    continue;

                const auto emitLinear = [&](const std::string &token, const char *kind, double spacing, double phaseOffset) {
                    if (token.empty())
                        return;
                    uint32_t seq = 0;
                    for (double d = startD + phaseOffset; d <= endD + 1e-6; d += spacing) {
                        Point2 pos{};
                        double elev = 0.0, yaw = 0.0;
                        if (sampleStrip(strip, d, pos, elev, yaw)) {
                            placements.push_back({block.id + "/furniture/" + kind + "/" + std::to_string(sIdx) + "/" + std::to_string(seq++),
                                                  block.id, token, {pos[0], elev, pos[1]}, yaw});
                        }
                    }
                };
                emitLinear(config.lampToken, "lamp", config.lampSpacing, 0.0);
                emitLinear(config.treeToken, "tree", config.treeSpacing, config.treeSpacing * 0.5);
                emitLinear(config.benchToken, "bench", config.benchSpacing, config.benchSpacing * 0.25);
            }

            if (block.isPark && block.district == DistrictKind::PARK && !config.parkTreeToken.empty() && block.buildable.size() >= 3) {
                double minX = block.buildable[0][0], maxX = minX;
                double minZ = block.buildable[0][1], maxZ = minZ;
                for (const auto &p : block.buildable) {
                    minX = std::min(minX, p[0]);
                    maxX = std::max(maxX, p[0]);
                    minZ = std::min(minZ, p[1]);
                    maxZ = std::max(maxZ, p[1]);
                }
                const double baseElev = block.buildableElevations.empty() ? 0.0 : block.buildableElevations.front();
                const uint64_t bHash  = HashString(seed, block.id + "/park");
                uint32_t       seq    = 0;
                for (double x = minX + config.parkTreeSpacing * 0.5; x < maxX - 3.0; x += config.parkTreeSpacing) {
                    for (double z = minZ + config.parkTreeSpacing * 0.5; z < maxZ - 3.0; z += config.parkTreeSpacing) {
                        const double jx = (HashUnit(bHash, seq, 1, 0) - 0.5) * config.parkTreeSpacing * 0.45;
                        const double jz = (HashUnit(bHash, seq, 2, 0) - 0.5) * config.parkTreeSpacing * 0.45;
                        const Point2 pt{x + jx, z + jz};
                        if (!PointInRing(block.buildable, pt))
                            continue;
                        const double yaw = HashUnit(bHash, seq, 3, 0) * 2.0 * std::numbers::pi;
                        placements.push_back({block.id + "/park/tree/" + std::to_string(seq++), block.id, config.parkTreeToken,
                                              {pt[0], baseElev, pt[1]}, yaw});
                    }
                }
            }
        }

        std::sort(placements.begin(), placements.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
        output = std::move(placements);
        return true;
    }
} // namespace sky::pcg::city::v2
