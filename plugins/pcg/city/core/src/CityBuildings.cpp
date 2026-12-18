//
// Created on 2026/12/02.
//

#include <pcg/city/CityLayout.h>

#include <algorithm>
#include <cmath>
#include <core/hash/Sha256.h>
#include <map>
#include <set>

namespace sky::pcg::city::v2 {
    namespace {
        bool Fail(Diagnostic &error, const std::string &id, const char *field, const char *message)
        {
            error = {"buildings", "rule", id, field, message};
            return false;
        }
        bool RandomV1(uint64_t seed, const std::string &id, uint64_t &value)
        {
            std::vector<uint8_t> bytes;
            for (uint32_t i = 0; i < 8; ++i)
                bytes.push_back(static_cast<uint8_t>(seed >> (i * 8)));
            bytes.insert(bytes.end(), id.begin(), id.end());
            const auto digest = Sha256(bytes);
            value             = 0;
            for (uint32_t i = 0; i < 8; ++i)
                value = (value << 8) | digest[i];
            return true;
        }
        bool Random(BuildingRuleVersion version, uint64_t seed, const std::string &id, uint64_t &value)
        {
            // V1 retains its original preimage; changing it would reshuffle existing project modules.
            switch (version) {
            case BuildingRuleVersion::V1: return RandomV1(seed, id, value);
            case BuildingRuleVersion::V2: return RandomV1(seed, "v2:" + id, value);
            default: return false;
            }
        }
        double Length(Point2 a, Point2 b)
        {
            return std::hypot(b[0] - a[0], b[1] - a[1]);
        }
        bool ShrinkConvexRing(const Ring &ring, double insetRatio, Ring &out)
        {
            if (ring.size() < 3 || insetRatio <= 0.0 || insetRatio >= 0.45)
                return false;
            Point2 center{0.0, 0.0};
            for (const auto &p : ring) {
                center[0] += p[0];
                center[1] += p[1];
            }
            center[0] /= static_cast<double>(ring.size());
            center[1] /= static_cast<double>(ring.size());
            out.resize(ring.size());
            const double scale = 1.0 - 2.0 * insetRatio;
            for (size_t i = 0; i < ring.size(); ++i) {
                out[i][0] = std::llround((center[0] + (ring[i][0] - center[0]) * scale) * 1000.0) * 0.001;
                out[i][1] = std::llround((center[1] + (ring[i][1] - center[1]) * scale) * 1000.0) * 0.001;
            }
            for (size_t i = 0; i < out.size(); ++i)
                if (Length(out[i], out[(i + 1) % out.size()]) < 3.5)
                    return false;
            std::string why;
            return geometry::ValidateRing(out, {}, true, why);
        }
    } // namespace

    bool CarveBuildingFootprint(const Ring &quadFootprint, FootprintShape shape, double wingFraction, Ring &out)
    {
        if (quadFootprint.size() != 4 || shape == FootprintShape::RECT || shape >= FootprintShape::END) {
            out = quadFootprint;
            return quadFootprint.size() >= 3;
        }
        const double w = std::clamp(wingFraction, 0.28, 0.45);
        const auto   bilerp = [&](double u, double v) -> Point2 {
            // Bilinear interpolation across quad corners p0(0,0), p1(1,0), p2(1,1), p3(0,1).
            const auto &p0 = quadFootprint[0], &p1 = quadFootprint[1], &p2 = quadFootprint[2], &p3 = quadFootprint[3];
            const double x = (1.0 - u) * (1.0 - v) * p0[0] + u * (1.0 - v) * p1[0] + u * v * p2[0] + (1.0 - u) * v * p3[0];
            const double z = (1.0 - u) * (1.0 - v) * p0[1] + u * (1.0 - v) * p1[1] + u * v * p2[1] + (1.0 - u) * v * p3[1];
            return {std::llround(x * 1000.0) * 0.001, std::llround(z * 1000.0) * 0.001};
        };

        Ring candidate;
        if (shape == FootprintShape::L_SHAPE) {
            // Front wing (v in [0, w]) + left wing (u in [0, w]).
            candidate = {bilerp(0.0, 0.0), bilerp(1.0, 0.0), bilerp(1.0, w), bilerp(w, w), bilerp(w, 1.0), bilerp(0.0, 1.0)};
        } else if (shape == FootprintShape::U_SHAPE) {
            // Front wing + left & right side wings enclosing a rear courtyard.
            const double rw = std::clamp(wingFraction * 0.85, 0.24, 0.36);
            candidate       = {bilerp(0.0, 0.0), bilerp(1.0, 0.0), bilerp(1.0, 1.0), bilerp(1.0 - rw, 1.0),
                               bilerp(1.0 - rw, w), bilerp(rw, w),   bilerp(rw, 1.0),  bilerp(0.0, 1.0)};
        } else if (shape == FootprintShape::COURTYARD) {
            // Perimeter block with narrow rear service gap forming a C-courtyard simple polygon.
            const double t   = std::clamp(wingFraction * 0.72, 0.20, 0.32);
            const double gap = 0.08;
            candidate        = {bilerp(0.0, 0.0),           bilerp(1.0, 0.0),          bilerp(1.0, 1.0),
                                bilerp(0.5 + gap, 1.0),     bilerp(0.5 + gap, 1.0 - t), bilerp(1.0 - t, 1.0 - t),
                                bilerp(1.0 - t, t),         bilerp(t, t),              bilerp(t, 1.0 - t),
                                bilerp(0.5 - gap, 1.0 - t), bilerp(0.5 - gap, 1.0),    bilerp(0.0, 1.0)};
        }

        std::string why;
        if (candidate.size() >= 4 && geometry::ValidateRing(candidate, {}, false, why)) {
            out = std::move(candidate);
            return true;
        }
        out = quadFootprint;
        return false;
    }
    bool BuildBuildingLayout(const std::vector<Lot>    &lots,
                             const std::vector<Module> &modules,
                             const std::vector<Family> &families,
                             uint64_t                   seed,
                             BuildingRuleVersion        ruleVersion,
                             BuildingLayout            &output,
                             Diagnostic                &error)
    {
        if (ruleVersion != BuildingRuleVersion::V1 && ruleVersion != BuildingRuleVersion::V2)
            return Fail(error, "profile", "ruleVersion", "unsupported building rule version");
        if (lots.empty() || families.empty())
            return Fail(error, "catalog", "capacity", "lots and families must be non-empty");
        std::map<std::string, const Family *> styles;
        for (const auto &family : families) {
            if (family.id.empty() || family.wallMaterial.empty() || !styles.emplace(family.id, &family).second || family.minFloors < 1 ||
                family.maxFloors < family.minFloors || family.maxFloors > 200 || family.roofStyle >= RoofStyle::END ||
                family.footprintShape >= FootprintShape::END || (family.district > DistrictKind::END))
                return Fail(error, family.id, "family", "invalid identity, material, roof style, or floor range");
            for (const auto dimension : {family.floorHeight, family.groundHeight, family.bay, family.fillerMax})
                if (!std::isfinite(dimension) || dimension <= 0 || dimension > 20)
                    return Fail(error, family.id, "dimensions", "invalid family dimensions");
            if (!std::isfinite(family.towerInsetRatio) || family.towerInsetRatio < 0.0 || family.towerInsetRatio >= 0.45 ||
                !std::isfinite(family.parapetHeight) || family.parapetHeight < 0.0 || family.parapetHeight > 4.0)
                return Fail(error, family.id, "massing", "invalid setback tower or parapet parameters");
        }
        std::map<std::pair<std::string, ModuleRole>, std::vector<const Module *>> catalog;
        std::set<std::string>                                                     tokens;
        for (const auto &module : modules) {
            if (module.token.empty() || !tokens.insert(module.token).second || !styles.contains(module.family) || module.role >= ModuleRole::END)
                return Fail(error, module.token, "module", "invalid token, family or role");
            for (const auto value : {module.width, module.height, module.depth, module.weight})
                if (!std::isfinite(value) || value <= 0 || value > 100)
                    return Fail(error, module.token, "dimensions/weight", "invalid module dimension or selection weight");
            catalog[{module.family, module.role}].push_back(&module);
        }
        for (auto &[key, variants] : catalog)
            std::sort(variants.begin(), variants.end(), [](const auto *a, const auto *b) { return a->token < b->token; });

        std::vector<const Family *> sortedFamilies;
        sortedFamilies.reserve(styles.size());
        for (const auto &[id, ptr] : styles)
            sortedFamilies.push_back(ptr);

        BuildingLayout        result;
        result.buildings.reserve(lots.size());
        std::set<std::string> identities;
        for (const auto &lot : lots) {
            std::string why;
            if (lot.id.empty() || !identities.insert(lot.id).second || lot.footprint.size() != 4 ||
                !geometry::ValidateRing(lot.footprint, {}, true, why) || (!lot.fronts.empty() && lot.primary >= lot.fronts.size()) ||
                (lot.corner && !lot.fronts.empty() && (lot.fronts.size() < 2 || lot.primary >= 2)))
                return Fail(error, lot.id, "footprint", "a unique identity and supported convex four-sided footprint are required");
            uint64_t random = 0;
            if (!Random(ruleVersion, seed, lot.id + "/family", random))
                return Fail(error, lot.id, "seed", "identity hash failed");

            const Family *chosenFamily = nullptr;
            if (ruleVersion == BuildingRuleVersion::V2) {
                std::vector<const Family *> pool;
                for (const auto *f : sortedFamilies)
                    if (f->district == lot.district)
                        pool.push_back(f);
                if (pool.empty()) {
                    for (const auto *f : sortedFamilies)
                        if (f->district == DistrictKind::END)
                            pool.push_back(f);
                }
                if (pool.empty())
                    pool = sortedFamilies;
                chosenFamily = pool[random % pool.size()];
            } else {
                chosenFamily = sortedFamilies[random % sortedFamilies.size()];
            }
            const auto &family = *chosenFamily;
            if (!Random(ruleVersion, seed, lot.id + "/floors", random))
                return Fail(error, lot.id, "seed", "identity hash failed");
            const auto floors = family.minFloors + static_cast<uint32_t>(random % (family.maxFloors - family.minFloors + 1));
            Mass mass{lot.id,
                      family.id,
                      family.wallMaterial,
                      lot.footprint,
                      floors,
                      family.groundHeight + (floors - 1) * family.floorHeight,
                      family.groundHeight,
                      lot.baseElevation,
                      lot.foundationDepth,
                      lot.district,
                      ruleVersion == BuildingRuleVersion::V2 ? family.roofStyle : RoofStyle::FLAT,
                      ruleVersion == BuildingRuleVersion::V2 ? family.parapetHeight : 0.0,
                      FootprintShape::RECT,
                      {}};

            if (ruleVersion == BuildingRuleVersion::V2) {
                FootprintShape shape = family.footprintShape;
                if (shape == FootprintShape::RECT && !family.allowSetbackTower &&
                    (lot.district == DistrictKind::RESIDENTIAL || lot.district == DistrictKind::CIVIC || lot.district == DistrictKind::COMMERCIAL)) {
                    const double spanA = Length(lot.footprint[0], lot.footprint[1]);
                    const double spanB = Length(lot.footprint[1], lot.footprint[2]);
                    if (spanA >= 16.0 && spanB >= 16.0) {
                        uint64_t shapeRand = 0;
                        if (Random(ruleVersion, seed, lot.id + "/shape", shapeRand)) {
                            const uint64_t bucket = shapeRand % 10u;
                            if (bucket == 0 || bucket == 1)
                                shape = FootprintShape::L_SHAPE;
                            else if (bucket == 2 && spanA >= 20.0 && spanB >= 20.0)
                                shape = FootprintShape::U_SHAPE;
                            else if (bucket == 3 && spanA >= 24.0 && spanB >= 24.0)
                                shape = FootprintShape::COURTYARD;
                        }
                    }
                }
                if (shape != FootprintShape::RECT) {
                    Ring carved;
                    if (CarveBuildingFootprint(lot.footprint, shape, 0.36, carved)) {
                        mass.footprint      = std::move(carved);
                        mass.footprintShape = shape;
                    }
                }
            }

            if (ruleVersion == BuildingRuleVersion::V2) {
                const uint32_t podiumFloors = std::clamp(family.podiumFloors, 1u, std::max(1u, floors - 1));
                if (family.allowSetbackTower && floors > podiumFloors + 2) {
                    Ring towerRing;
                    const double inset = family.towerInsetRatio > 0.0 ? family.towerInsetRatio : 0.18;
                    if (ShrinkConvexRing(lot.footprint, inset, towerRing)) {
                        const double podiumH = family.groundHeight + (podiumFloors - 1) * family.floorHeight;
                        if (floors >= podiumFloors + 10) {
                            const uint32_t midFloors = podiumFloors + (floors - podiumFloors) * 2 / 3;
                            const double   midH      = family.groundHeight + (midFloors - 1) * family.floorHeight;
                            mass.tiers.push_back({towerRing, podiumH, midH, family.wallMaterial});
                            Ring crownRing;
                            if (ShrinkConvexRing(towerRing, 0.14, crownRing)) {
                                mass.tiers.push_back({crownRing, midH, mass.height, family.wallMaterial});
                                Ring mechRing;
                                if (ShrinkConvexRing(crownRing, 0.25, mechRing))
                                    mass.tiers.push_back({mechRing, mass.height, mass.height + family.floorHeight * 0.85, family.wallMaterial});
                            } else {
                                mass.tiers.push_back({towerRing, midH, mass.height, family.wallMaterial});
                            }
                        } else {
                            mass.tiers.push_back({towerRing, podiumH, mass.height, family.wallMaterial});
                            Ring mechRing;
                            if (floors >= 8 && ShrinkConvexRing(towerRing, 0.28, mechRing))
                                mass.tiers.push_back({mechRing, mass.height, mass.height + family.floorHeight * 0.75, family.wallMaterial});
                        }
                    }
                } else if (family.roofStyle == RoofStyle::STEPPED && floors >= 4) {
                    Ring stepRing;
                    if (ShrinkConvexRing(lot.footprint, 0.18, stepRing)) {
                        const double baseH = mass.height - family.floorHeight;
                        mass.tiers.push_back({stepRing, baseH, mass.height, family.wallMaterial});
                    }
                }
            }

            const uint32_t facadeCount = (ruleVersion == BuildingRuleVersion::V2) ? 4u : (lot.corner ? 2u : 1u);
            const uint32_t secondaryEdge = lot.primary == 1u ? 3u : 1u;
            const auto     emitEdgeFacade = [&](uint32_t facadeIndex, uint32_t edge, bool streetFacing, bool cornerAtStart, bool cornerAtEnd,
                                            uint32_t maxFloorsForEdge) -> bool {
                const auto a = lot.footprint[edge], b = lot.footprint[(edge + 1) % 4];
                const auto width  = Length(a, b);
                const auto bays   = static_cast<uint32_t>(std::floor((width + .001) / family.bay));
                const auto filler = width - bays * family.bay;
                if (bays == 0 || bays > 128 || (streetFacing && filler > family.fillerMax * 2)) {
                    if (!streetFacing)
                        return true;
                    return Fail(error, lot.id, "facade.width", "bay layout cannot fit supported filler widths");
                }
                const Point2 axis{(b[0] - a[0]) / width, (b[1] - a[1]) / width};
                for (uint32_t floor = 0; floor < maxFloorsForEdge; ++floor) {
                    uint32_t    consecutiveShops = 0;
                    std::string lastShop;
                    for (uint32_t bay = 0; bay < bays; ++bay) {
                        ModuleRole role = ModuleRole::WINDOW;
                        if (floor == 0) {
                            if (streetFacing) {
                                if (bays == 1)
                                    role = ModuleRole::ENTRANCE;
                                else if (cornerAtStart)
                                    role = bay == 0 ? ModuleRole::CORNER : (bay == 1 ? ModuleRole::ENTRANCE : ModuleRole::SHOP);
                                else
                                    role = bay == 0 ? ModuleRole::ENTRANCE : (cornerAtEnd && bay + 1 == bays ? ModuleRole::CORNER : ModuleRole::SHOP);
                            } else {
                                role = catalog.contains({family.id, ModuleRole::WALL}) ? ModuleRole::WALL : ModuleRole::WINDOW;
                            }
                        }
                        const auto key      = std::make_pair(family.id, role);
                        const auto variants = catalog.find(key);
                        if (variants == catalog.end() ||
                            (streetFacing && (role == ModuleRole::WINDOW || role == ModuleRole::SHOP) && variants->second.size() < 2)) {
                            if (!streetFacing)
                                continue;
                            return Fail(error, lot.id, "catalog", "each facade role needs variants; the entrance needs at least one");
                        }
                        const auto                  height = floor ? family.floorHeight : family.groundHeight;
                        std::vector<const Module *> fitting;
                        double                      total = 0;
                        for (const auto *module : variants->second)
                            if (std::abs(module->width - family.bay) < .001 && std::abs(module->height - height) < .001 && module->depth <= 1) {
                                fitting.push_back(module);
                                total += module->weight;
                            }
                        if (fitting.empty()) {
                            if (!streetFacing)
                                continue;
                            return Fail(error, lot.id, "catalog.dimensions", "no module matches the slot width, height and clearance");
                        }
                        if (streetFacing && (role == ModuleRole::WINDOW || role == ModuleRole::SHOP) && fitting.size() < 2)
                            return Fail(error, lot.id, "catalog.variants", "each repeated role requires two dimension-compatible variants");
                        const auto id =
                            lot.id + "/facade/" + std::to_string(facadeIndex) + "/floor/" + std::to_string(floor) + "/bay/" + std::to_string(bay);
                        if (!Random(ruleVersion, seed, id, random))
                            return Fail(error, lot.id, "seed", "identity hash failed");
                        const auto    pick        = static_cast<double>(random >> 11) * (1.0 / 9007199254740992.0) * total;
                        const Module *selected    = fitting.back();
                        double        accumulated = 0;
                        for (const auto *module : fitting) {
                            accumulated += module->weight;
                            if (pick < accumulated) {
                                selected = module;
                                break;
                            }
                        }
                        if (role == ModuleRole::SHOP) {
                            if (consecutiveShops >= 2 && selected->token == lastShop) {
                                const auto index = static_cast<size_t>(std::find(fitting.begin(), fitting.end(), selected) - fitting.begin());
                                selected         = fitting[(index + 1) % fitting.size()];
                            }
                            if (selected->token == lastShop)
                                ++consecutiveShops;
                            else {
                                lastShop         = selected->token;
                                consecutiveShops = 1;
                            }
                        } else {
                            lastShop.clear();
                            consecutiveShops = 0;
                        }
                        const auto x = filler * .5 + bay * family.bay;
                        const auto y = lot.baseElevation + (floor ? family.groundHeight + (floor - 1) * family.floorHeight : 0);
                        result.placements.push_back(
                            {id, lot.id, selected->token, {a[0] + axis[0] * x, y, a[1] + axis[1] * x}, -std::atan2(axis[1], axis[0])});
                    }
                }
                return true;
            };

            if (!modules.empty()) {
                const uint32_t baseFacadeFloors =
                    (ruleVersion == BuildingRuleVersion::V2 && !mass.tiers.empty())
                        ? std::max(1u, static_cast<uint32_t>(std::llround((mass.tiers.front().bottomHeight - family.groundHeight) / family.floorHeight)) + 1u)
                        : floors;
                if (ruleVersion == BuildingRuleVersion::V1) {
                    for (uint32_t facade = 0; facade < facadeCount; ++facade) {
                        const uint32_t edge          = facade == 0 ? 0u : secondaryEdge;
                        const bool     cornerAtStart = lot.corner && ((lot.primary == 0u && facade == 1u) || (lot.primary == 1u && facade == 0u));
                        const bool     cornerAtEnd   = lot.corner && !cornerAtStart;
                        if (!emitEdgeFacade(facade, edge, true, cornerAtStart, cornerAtEnd, floors))
                            return false;
                    }
                } else {
                    // V2 emits street frontages first, then rear/side facades for complete 4-sided buildings.
                    std::array<uint32_t, 4> edgeOrder{0u, secondaryEdge, 2u, secondaryEdge == 1u ? 3u : 1u};
                    for (uint32_t f = 0; f < 4u; ++f) {
                        const uint32_t edge         = edgeOrder[f];
                        const bool     streetFacing = (f == 0u) || (lot.corner && f == 1u);
                        const bool     cornerAtStart = streetFacing && lot.corner && ((lot.primary == 0u && f == 1u) || (lot.primary == 1u && f == 0u));
                        const bool     cornerAtEnd   = streetFacing && lot.corner && !cornerAtStart;
                        if (!emitEdgeFacade(f, edge, streetFacing, cornerAtStart, cornerAtEnd, baseFacadeFloors))
                            return false;
                    }
                }

                const auto caps = catalog.find({family.id, ModuleRole::ROOF});
                if (caps == catalog.end())
                    return Fail(error, lot.id, "roof", "style has no roof edge module");
                const auto cap = std::find_if(caps->second.begin(), caps->second.end(), [&](const auto *m) {
                    return std::abs(m->width - family.bay) < .001 && m->height <= 1 && m->depth <= 1;
                });
                if (cap == caps->second.end())
                    return Fail(error, lot.id, "roof", "no roof module fits the bay and clearance");
                const double capHeight = (ruleVersion == BuildingRuleVersion::V2 && !mass.tiers.empty()) ? mass.tiers.front().bottomHeight : mass.height;
                for (uint32_t edge = 0; edge < 4; ++edge) {
                    const auto   a = lot.footprint[edge], b = lot.footprint[(edge + 1) % 4];
                    const auto   width = Length(a, b);
                    const Point2 axis{(b[0] - a[0]) / width, (b[1] - a[1]) / width};
                    const auto   bays = static_cast<uint32_t>(std::floor((width + .001) / family.bay));
                    for (uint32_t bay = 0; bay < bays; ++bay) {
                        const auto x = (width - bays * family.bay) * .5 + bay * family.bay;
                        result.placements.push_back({lot.id + "/roof/" + std::to_string(edge) + "/" + std::to_string(bay),
                                                     lot.id,
                                                     (*cap)->token,
                                                     {a[0] + axis[0] * x, lot.baseElevation + capHeight, a[1] + axis[1] * x},
                                                     -std::atan2(axis[1], axis[0])});
                    }
                }
            }
            result.buildings.push_back(std::move(mass));
        }
        std::sort(result.buildings.begin(), result.buildings.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
        std::sort(result.placements.begin(), result.placements.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
        output = std::move(result);
        return true;
    }
} // namespace sky::pcg::city::v2
