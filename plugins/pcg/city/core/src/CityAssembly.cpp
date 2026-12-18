//
// Created on 2026/12/02.
//

#include <pcg/city/CityLayout.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>

namespace sky::pcg::city::v2 {
    namespace {
        using Point = path::Point;
        using UV    = std::array<double, 2>;
        Point Sub(Point a, Point b)
        {
            return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
        }
        Point Cross(Point a, Point b)
        {
            return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        }
        bool HasNonZeroElevation(std::span<const double> elevations)
        {
            return std::any_of(elevations.begin(), elevations.end(), [](double y) { return std::abs(y) > 1e-6; });
        }
        bool Collinear(Point2 a, Point2 b, Point2 c)
        {
            const auto cross = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
            const auto span  = std::hypot(b[0] - a[0], b[1] - a[1]) + std::hypot(c[0] - b[0], c[1] - b[1]);
            return std::abs(cross) <= span * 1e-4;
        }
        bool ConvexPieces(const Ring &ring, std::vector<Ring> &pieces, std::string &why)
        {
            pieces.clear();
            Ring simple;
            if (!geometry::SimplifyRing(ring, {}, simple, why))
                return false;
            std::string convexWhy;
            if (geometry::ValidateRing(simple, {}, true, convexWhy)) {
                if (simple.size() <= 32) {
                    pieces.push_back(std::move(simple));
                    return true;
                }
                for (size_t i = 1; i + 1 < simple.size(); i += 30) {
                    const auto end = std::min(simple.size() - 1, i + 30);
                    Ring       chunk;
                    chunk.push_back(simple[0]);
                    for (size_t k = i; k <= end; ++k)
                        chunk.push_back(simple[k]);
                    pieces.push_back(std::move(chunk));
                }
                return true;
            }
            std::vector<geometry::Triangle> triangles;
            if (!geometry::Triangulate(simple, {}, triangles, why))
                return false;
            for (const auto &t : triangles)
                pieces.push_back({simple[t[0]], simple[t[1]], simple[t[2]]});
            bool merged = true;
            while (merged) {
                merged = false;
                for (size_t i = 0; i < pieces.size() && !merged; ++i) {
                    for (size_t j = i + 1; j < pieces.size() && !merged; ++j) {
                        const auto &a = pieces[i], &b = pieces[j];
                        for (size_t ia = 0; ia < a.size() && !merged; ++ia) {
                            const auto &a0 = a[ia], &a1 = a[(ia + 1) % a.size()];
                            for (size_t ib = 0; ib < b.size() && !merged; ++ib) {
                                const auto &b0 = b[ib], &b1 = b[(ib + 1) % b.size()];
                                if (a0 != b1 || a1 != b0)
                                    continue;
                                Ring candidate;
                                candidate.reserve(a.size() + b.size() - 2);
                                for (size_t k = 1; k < a.size(); ++k)
                                    candidate.push_back(a[(ia + k) % a.size()]);
                                for (size_t k = 1; k < b.size(); ++k)
                                    candidate.push_back(b[(ib + k) % b.size()]);
                                Ring        simplified;
                                std::string mergeWhy;
                                if (geometry::SimplifyRing(candidate, {}, simplified, mergeWhy) && simplified.size() <= 32 &&
                                    geometry::ValidateRing(simplified, {}, true, mergeWhy)) {
                                    pieces[i] = std::move(simplified);
                                    pieces.erase(pieces.begin() + static_cast<ptrdiff_t>(j));
                                    merged = true;
                                }
                            }
                        }
                    }
                }
            }
            return true;
        }
        class Mesh {
        public:
            explicit Mesh(const AssemblyOptions &opts) : options(opts)
            {
                result.geometry.cellSize = opts.cellSize;
            }
            AssemblyOptions        options;
            std::optional<CellKey> pinnedCell;
            Assembly               result;

            CellKey CellForPoint(double x, double z) const
            {
                if (options.cellSize <= 0.0)
                    return {0, 0};
                return {static_cast<int32_t>(std::floor(x / options.cellSize)), static_cast<int32_t>(std::floor(z / options.cellSize))};
            }
            CellKey CellForRing(const Ring &ring) const
            {
                if (options.cellSize <= 0.0 || ring.empty())
                    return {0, 0};
                double sx = 0.0, sz = 0.0;
                for (const auto &p : ring) {
                    sx += p[0];
                    sz += p[1];
                }
                const double inv = 1.0 / static_cast<double>(ring.size());
                return CellForPoint(sx * inv, sz * inv);
            }
            Point CellOrigin(CellKey key) const
            {
                if (options.cellSize <= 0.0 || !options.recenterCells)
                    return {0.0, 0.0, 0.0};
                return {(static_cast<double>(key[0]) + 0.5) * options.cellSize, 0.0, (static_cast<double>(key[1]) + 0.5) * options.cellSize};
            }

            bool TriangleUV(const std::string &material,
                            const std::string &entity,
                            Point              a,
                            UV                 uvA,
                            Point              b,
                            UV                 uvB,
                            Point              c,
                            UV                 uvC,
                            Diagnostic        &error)
            {
                const auto normal = Cross(Sub(b, a), Sub(c, a));
                const auto length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                if (!std::isfinite(length) || length < 1e-9) {
                    error = {"assembly", "degenerate", entity, "triangle", "zero area or non-finite triangle"};
                    return false;
                }
                const std::array<Point, 3> pts{a, b, c};
                const std::array<UV, 3>    uvs{uvA, uvB, uvC};
                const CellKey              cellKey = pinnedCell.has_value()
                                                         ? *pinnedCell
                                                         : CellForPoint((a[0] + b[0] + c[0]) / 3.0, (a[2] + b[2] + c[2]) / 3.0);
                const Point                origin  = CellOrigin(cellKey);
                result.geometry.cellOrigins.emplace(cellKey, origin);
                auto      &primitive = result.geometry.cells[cellKey][material];
                const auto start     = static_cast<uint32_t>(primitive.vertices.size());
                const auto nx = normal[0] / length, ny = normal[1] / length, nz = normal[2] / length;
                for (size_t i = 0; i < 3; ++i) {
                    if (!std::isfinite(uvs[i][0]) || !std::isfinite(uvs[i][1])) {
                        error = {"assembly", "degenerate", entity, "uv", "non-finite texture coordinate"};
                        return false;
                    }
                    primitive.vertices.push_back(
                        {pts[i][0] - origin[0], pts[i][1] - origin[1], pts[i][2] - origin[2], nx, ny, nz, uvs[i][0], uvs[i][1]});
                }
                auto &ranges = primitive.entities[entity];
                if (!ranges.empty() && ranges.back()[0] + ranges.back()[1] == start)
                    ranges.back()[1] += 3;
                else
                    ranges.push_back({start, 3});
                ++result.geometry.triangles;
                return true;
            }
            bool QuadUV(const std::string &material,
                        const std::string &id,
                        Point              a,
                        UV                 uvA,
                        Point              b,
                        UV                 uvB,
                        Point              c,
                        UV                 uvC,
                        Point              d,
                        UV                 uvD,
                        Diagnostic        &error)
            {
                return TriangleUV(material, id, a, uvA, b, uvB, c, uvC, error) && TriangleUV(material, id, a, uvA, c, uvC, d, uvD, error);
            }
            bool Triangle(const std::string &material, const std::string &entity, Point a, Point b, Point c, Diagnostic &error)
            {
                const auto normal = Cross(Sub(b, a), Sub(c, a));
                const auto length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                if (!std::isfinite(length) || length < 1e-9) {
                    error = {"assembly", "degenerate", entity, "triangle", "zero area or non-finite triangle"};
                    return false;
                }
                const auto proj = [&](const Point &p) -> UV {
                    const auto u = std::abs(normal[1]) > length * .5 ? p[0] : (std::abs(normal[0]) > std::abs(normal[2]) ? p[2] : p[0]);
                    const auto v = std::abs(normal[1]) > length * .5 ? p[2] : p[1];
                    return {u / 4, v / 4};
                };
                return TriangleUV(material, entity, a, proj(a), b, proj(b), c, proj(c), error);
            }
            bool Quad(const std::string &material, const std::string &id, Point a, Point b, Point c, Point d, Diagnostic &error)
            {
                return Triangle(material, id, a, b, c, error) && Triangle(material, id, a, c, d, error);
            }
            bool Surface(const Ring             &ring,
                         double                  yOffset,
                         const std::string      &material,
                         const std::string      &id,
                         Diagnostic             &error,
                         std::span<const double> elevations = {})
            {
                std::string                     why;
                std::vector<geometry::Triangle> triangles;
                if (!geometry::Triangulate(ring, {}, triangles, why)) {
                    error = {"assembly", "triangulation", id, "polygon", why};
                    return false;
                }
                const bool perVertex = elevations.size() == ring.size();
                const auto yAt       = [&](uint32_t idx) { return (perVertex ? elevations[idx] : 0.0) + yOffset; };
                for (const auto &t : triangles) {
                    const auto &a = ring[t[0]], &b = ring[t[1]], &c = ring[t[2]];
                    if (!Triangle(material, id, {a[0], yAt(t[0]), a[1]}, {c[0], yAt(t[2]), c[1]}, {b[0], yAt(t[1]), b[1]}, error))
                        return false;
                }
                return true;
            }
            bool Collision(const Ring             &ring,
                           double                  bottomOffset,
                           double                  topOffset,
                           const std::string      &id,
                           Diagnostic             &error,
                           std::span<const double> elevations = {})
            {
                if (!options.emitCollisions)
                    return true;
                std::string why;
                if (ring.size() > 32 || !geometry::ValidateRing(ring, {}, true, why)) {
                    error = {"assembly", "collision", id, "convex", why.empty() ? "invalid convex collision ring" : why};
                    return false;
                }
                const bool perVertex = elevations.size() == ring.size();
                ConvexBody body;
                body.id   = id;
                body.cell = pinnedCell.has_value() ? *pinnedCell : CellForRing(ring);
                body.points.reserve(ring.size() * 2);
                for (const auto offset : {bottomOffset, topOffset})
                    for (size_t i = 0; i < ring.size(); ++i)
                        body.points.push_back({ring[i][0], (perVertex ? elevations[i] : 0.0) + offset, ring[i][1]});
                result.collisions.push_back(std::move(body));
                return true;
            }
            bool PolygonCollisions(const Ring             &ring,
                                   std::span<const double> elevations,
                                   double                  bottomOffset,
                                   double                  topOffset,
                                   const std::string      &idPrefix,
                                   const char             *errorCode,
                                   const std::string      &errorEntity,
                                   Diagnostic             &error)
            {
                const bool sloped = elevations.size() == ring.size() && HasNonZeroElevation(elevations);
                if (sloped) {
                    std::string                     why;
                    std::vector<geometry::Triangle> tris;
                    if (!geometry::Triangulate(ring, {}, tris, why)) {
                        error = {"assembly", errorCode, errorEntity, "polygon", why};
                        return false;
                    }
                    for (size_t i = 0; i < tris.size(); ++i) {
                        const auto                  &t = tris[i];
                        const Ring                   tri{ring[t[0]], ring[t[1]], ring[t[2]]};
                        const std::array<double, 3>  elev{elevations[t[0]], elevations[t[1]], elevations[t[2]]};
                        if (!Collision(tri, bottomOffset, topOffset, idPrefix + "/" + std::to_string(i), error, elev))
                            return false;
                    }
                    return true;
                }
                std::vector<Ring> pieces;
                std::string       why;
                if (!ConvexPieces(ring, pieces, why)) {
                    error = {"assembly", errorCode, errorEntity, "polygon", why};
                    return false;
                }
                for (size_t i = 0; i < pieces.size(); ++i)
                    if (!Collision(pieces[i], bottomOffset, topOffset, idPrefix + "/" + std::to_string(i), error))
                        return false;
                return true;
            }
        };
    } // namespace

    bool BuildAssembly(const Layout           &layout,
                       const BuildingLayout   &buildings,
                       double                  curbHeight,
                       Assembly               &output,
                       Diagnostic             &error,
                       const SurfaceMaterials &materials,
                       const AssemblyOptions  &options)
    {
        if (!std::isfinite(curbHeight) || curbHeight <= 0 || curbHeight > 1 || !std::isfinite(options.cellSize) || options.cellSize < 0.0 ||
            materials.asphalt.empty() || materials.paving.empty() || materials.curb.empty() || materials.grass.empty() || materials.roof.empty()) {
            error = {"assembly", "input", "layout", "capacity", "invalid dimensions, materials or options"};
            return false;
        }
        Mesh mesh(options);
        for (const auto &road : layout.roadSurfaces) {
            if (road.slices.size() >= 2) {
                bool roadSloped = false;
                for (const auto &s : road.slices)
                    if (std::abs(s.elevation) > 1e-6)
                        roadSloped = true;
                for (size_t i = 0; i + 1 < road.slices.size(); ++i) {
                    const auto &s0 = road.slices[i], &s1 = road.slices[i + 1];
                    const auto  w0 = std::hypot(s0.left[0] - s0.right[0], s0.left[1] - s0.right[1]) / 4.;
                    const auto  w1 = std::hypot(s1.left[0] - s1.right[0], s1.left[1] - s1.right[1]) / 4.;
                    const auto  v0 = s0.distance / 4., v1 = s1.distance / 4.;
                    const Point r0{s0.right[0], s0.elevation, s0.right[1]}, l0{s0.left[0], s0.elevation, s0.left[1]};
                    const Point r1{s1.right[0], s1.elevation, s1.right[1]}, l1{s1.left[0], s1.elevation, s1.left[1]};
                    if (s0.right == s1.right) {
                        if (!mesh.TriangleUV(materials.asphalt, road.id, r0, {0, v0}, l0, {w0, v0}, l1, {w1, v1}, error))
                            return false;
                    } else if (s0.left == s1.left) {
                        if (!mesh.TriangleUV(materials.asphalt, road.id, r0, {0, v0}, l0, {w0, v0}, r1, {0, v1}, error))
                            return false;
                    } else if (!mesh.QuadUV(materials.asphalt, road.id, r0, {0, v0}, l0, {w0, v0}, l1, {w1, v1}, r1, {0, v1}, error))
                        return false;
                }
                if (roadSloped) {
                    for (size_t i = 0; i + 1 < road.slices.size(); ++i) {
                        const auto &s0 = road.slices[i], &s1 = road.slices[i + 1];
                        const Ring  piece = s0.right == s1.right ? Ring{s0.right, s1.left, s0.left}
                                                                 : (s0.left == s1.left ? Ring{s0.right, s1.right, s0.left}
                                                                                       : Ring{s0.right, s1.right, s1.left, s0.left});
                        const std::vector<double> elev =
                            s0.right == s1.right
                                ? std::vector<double>{s0.elevation, s1.elevation, s0.elevation}
                                : (s0.left == s1.left ? std::vector<double>{s0.elevation, s1.elevation, s0.elevation}
                                                      : std::vector<double>{s0.elevation, s1.elevation, s1.elevation, s0.elevation});
                        if (!mesh.Collision(piece, -.3, 0, road.id + "/" + std::to_string(i), error, elev))
                            return false;
                    }
                    continue;
                }
                if (!mesh.PolygonCollisions(road.polygon, {}, -.3, 0, road.id, "triangulation", road.id, error))
                    return false;
            } else {
                if (!mesh.Surface(road.polygon, 0, materials.asphalt, road.id, error, road.vertexElevations) ||
                    !mesh.PolygonCollisions(road.polygon, road.vertexElevations, -.3, 0, road.id, "triangulation", road.id, error))
                    return false;
            }
        }
        for (const auto &block : layout.blocks) {
            if (!block.sidewalks.empty()) {
                size_t pieceIndex = 0;
                for (const auto &strip : block.sidewalks) {
                    if (strip.curb.size() < 2 || strip.curb.size() != strip.buildable.size() || strip.curb.size() != strip.distances.size()) {
                        error = {"assembly", "correspondence", block.id, "sidewalks", "mismatched sidewalk strip vertices"};
                        return false;
                    }
                    const bool   hasElev = strip.elevations.size() == strip.curb.size();
                    const auto   yAt     = [&](size_t idx) { return hasElev ? strip.elevations[idx] : 0.0; };
                    const size_t segs    = strip.curb.size() - 1;
                    for (size_t i = 0; i < segs; ++i) {
                        const auto &a = strip.curb[i], &b = strip.curb[i + 1];
                        const auto &c = strip.buildable[i + 1], &d = strip.buildable[i];
                        const auto  y0 = yAt(i), y1 = yAt(i + 1);
                        const auto  v0 = strip.distances[i] / 4., v1 = strip.distances[i + 1] / 4.;
                        const auto  w0 = std::hypot(d[0] - a[0], d[1] - a[1]) / 4.;
                        const auto  w1 = std::hypot(c[0] - b[0], c[1] - b[1]) / 4.;
                        if (!mesh.QuadUV(materials.curb, block.id + "/curb", {a[0], y0, a[1]}, {v0, 0}, {a[0], y0 + curbHeight, a[1]},
                                         {v0, curbHeight / 4.}, {b[0], y1 + curbHeight, b[1]}, {v1, curbHeight / 4.}, {b[0], y1, b[1]}, {v1, 0},
                                         error))
                            return false;
                        if (c == d) {
                            if (!mesh.TriangleUV(materials.paving, block.id + "/sidewalk", {a[0], y0 + curbHeight, a[1]}, {0, v0},
                                                 {d[0], (y0 + y1) * .5 + curbHeight, d[1]}, {w0, (v0 + v1) * .5}, {b[0], y1 + curbHeight, b[1]},
                                                 {0, v1}, error))
                                return false;
                        } else if (!mesh.QuadUV(materials.paving, block.id + "/sidewalk", {a[0], y0 + curbHeight, a[1]}, {0, v0},
                                                {d[0], y0 + curbHeight, d[1]}, {w0, v0}, {c[0], y1 + curbHeight, c[1]}, {w1, v1},
                                                {b[0], y1 + curbHeight, b[1]}, {0, v1}, error))
                            return false;
                    }
                    const bool stripSloped = hasElev && HasNonZeroElevation(strip.elevations);
                    for (size_t i = 0; i < segs;) {
                        if (strip.buildable[i] == strip.buildable[i + 1]) {
                            const Ring                  tri{strip.curb[i], strip.curb[i + 1], strip.buildable[i]};
                            const std::array<double, 3> elev{yAt(i), yAt(i + 1), (yAt(i) + yAt(i + 1)) * .5};
                            if (!mesh.Collision(tri, -.3, curbHeight, block.id + "/sidewalk/" + std::to_string(pieceIndex++), error,
                                                stripSloped ? std::span<const double>(elev) : std::span<const double>{}))
                                return false;
                            ++i;
                            continue;
                        }
                        size_t run = 1;
                        while (!stripSloped && i + run < segs && strip.buildable[i + run] != strip.buildable[i + run + 1]) {
                            if (!Collinear(strip.curb[i], strip.curb[i + run], strip.curb[i + run + 1]) ||
                                !Collinear(strip.buildable[i], strip.buildable[i + run], strip.buildable[i + run + 1]))
                                break;
                            std::string why;
                            if (!geometry::ValidateRing(Ring{strip.curb[i], strip.curb[i + run + 1], strip.buildable[i + run + 1], strip.buildable[i]},
                                                        {}, true, why))
                                break;
                            ++run;
                        }
                        const Ring                  quad{strip.curb[i], strip.curb[i + run], strip.buildable[i + run], strip.buildable[i]};
                        const std::array<double, 4> elev{yAt(i), yAt(i + run), yAt(i + run), yAt(i)};
                        if (!mesh.Collision(quad, -.3, curbHeight, block.id + "/sidewalk/" + std::to_string(pieceIndex++), error,
                                            stripSloped ? std::span<const double>(elev) : std::span<const double>{}))
                            return false;
                        i += run;
                    }
                }
            } else {
                const auto count = block.curb.size();
                if (count != block.buildable.size() || count != block.courtyard.size() || count < 3) {
                    error = {"assembly", "correspondence", block.id, "bands", "mismatched sidewalk boundary correspondence"};
                    return false;
                }
                for (size_t i = 0; i < count; ++i) {
                    const auto  next = (i + 1) % count;
                    const auto &a = block.curb[i], &b = block.curb[next], &c = block.buildable[next], &d = block.buildable[i];
                    const Ring  quad{a, b, c, d};
                    if (!mesh.Surface(quad, curbHeight, materials.paving, block.id + "/sidewalk", error) ||
                        !mesh.Quad(materials.curb, block.id + "/curb", {a[0], 0, a[1]}, {a[0], curbHeight, a[1]}, {b[0], curbHeight, b[1]},
                                   {b[0], 0, b[1]}, error))
                        return false;
                }
                size_t start = 0;
                for (size_t i = 0; i < count; ++i) {
                    const auto prev = (i + count - 1) % count, next = (i + 1) % count;
                    if (!Collinear(block.curb[prev], block.curb[i], block.curb[next]) ||
                        !Collinear(block.buildable[prev], block.buildable[i], block.buildable[next])) {
                        start = i;
                        break;
                    }
                }
                size_t pieceIndex = 0;
                for (size_t offset = 0; offset < count;) {
                    const auto i   = (start + offset) % count;
                    size_t     run = 1;
                    while (offset + run < count) {
                        const auto mid = (start + offset + run) % count, end = (start + offset + run + 1) % count;
                        if (!Collinear(block.curb[i], block.curb[mid], block.curb[end]) ||
                            !Collinear(block.buildable[i], block.buildable[mid], block.buildable[end]))
                            break;
                        std::string why;
                        if (!geometry::ValidateRing(Ring{block.curb[i], block.curb[end], block.buildable[end], block.buildable[i]}, {}, true, why))
                            break;
                        ++run;
                    }
                    const auto end = (start + offset + run) % count;
                    const Ring quad{block.curb[i], block.curb[end], block.buildable[end], block.buildable[i]};
                    if (!mesh.Collision(quad, -.3, curbHeight, block.id + "/sidewalk/" + std::to_string(pieceIndex++), error))
                        return false;
                    offset += run;
                }
            }
            const std::string &waterMat = materials.water.empty() ? materials.grass : materials.water;
            if (block.isWater) {
                const double waterY = -1.5;
                if (!mesh.Surface(block.buildable, waterY, waterMat, block.id + "/water", error))
                    return false;
                for (size_t i = 0; i < block.buildable.size(); ++i) {
                    const auto &a = block.buildable[i], &b = block.buildable[(i + 1) % block.buildable.size()];
                    const double yTopA = block.buildableElevations.size() == block.buildable.size() ? block.buildableElevations[i] + curbHeight : curbHeight;
                    const double yTopB = block.buildableElevations.size() == block.buildable.size()
                                             ? block.buildableElevations[(i + 1) % block.buildable.size()] + curbHeight
                                             : curbHeight;
                    if (!mesh.Quad(materials.curb, block.id + "/embankment", {a[0], waterY, a[1]}, {a[0], yTopA, a[1]}, {b[0], yTopB, b[1]},
                                   {b[0], waterY, b[1]}, error))
                        return false;
                }
                if (!block.buildable.empty()) {
                    double minX = block.buildable[0][0], maxX = minX, minZ = block.buildable[0][1], maxZ = minZ;
                    for (const auto &p : block.buildable) {
                        minX = std::min(minX, p[0]);
                        maxX = std::max(maxX, p[0]);
                        minZ = std::min(minZ, p[1]);
                        maxZ = std::max(maxZ, p[1]);
                    }
                    mesh.result.hlodBoxes.push_back(
                        {{minX, waterY, minZ}, {maxX, waterY, maxZ}, waterMat, waterMat, mesh.CellForRing(block.buildable), true});
                }
                if (!mesh.PolygonCollisions(block.buildable, {}, waterY - 0.5, waterY, block.id + "/water", "ground", block.id, error))
                    return false;
            } else {
                if (!mesh.Surface(block.buildable, curbHeight - .015, materials.grass, block.id + "/ground", error, block.buildableElevations) ||
                    !mesh.PolygonCollisions(block.buildable, block.buildableElevations, -.3, curbHeight - .015, block.id + "/ground", "ground",
                                            block.id, error))
                    return false;
            }
        }
        const auto emitBoxWalls = [&](const Ring &ring, double bottomY, double topY, const std::string &material, const std::string &entity,
                                      Diagnostic &err) -> bool {
            for (size_t i = 0; i < ring.size(); ++i) {
                const auto &a       = ring[i], &b = ring[(i + 1) % ring.size()];
                const auto  edgeLen = std::hypot(b[0] - a[0], b[1] - a[1]);
                if (!mesh.QuadUV(material, entity, {a[0], bottomY, a[1]}, {0, bottomY / 4.}, {a[0], topY, a[1]}, {0, topY / 4.},
                                 {b[0], topY, b[1]}, {edgeLen / 4., topY / 4.}, {b[0], bottomY, b[1]}, {edgeLen / 4., bottomY / 4.}, err))
                    return false;
            }
            return true;
        };

        const auto pushHlodBox = [&](const Ring &ring, double yBot, double yTop, const std::string &wallMat, const std::string &roofMat,
                                     CellKey cell) {
            if (ring.empty() || yTop <= yBot)
                return;
            double minX = ring[0][0], maxX = minX, minZ = ring[0][1], maxZ = minZ;
            for (const auto &p : ring) {
                minX = std::min(minX, p[0]);
                maxX = std::max(maxX, p[0]);
                minZ = std::min(minZ, p[1]);
                maxZ = std::max(maxZ, p[1]);
            }
            mesh.result.hlodBoxes.push_back({{minX, yBot, minZ}, {maxX, yTop, maxZ}, wallMat, roofMat, cell, false});
        };

        for (const auto &building : buildings.buildings) {
            const double baseY      = building.baseElevation;
            const double foundation = std::max(0.0, building.foundationDepth);
            const double wallBottom = baseY + curbHeight - foundation;
            const double wallTop    = baseY + curbHeight + building.height;
            if (building.material.empty() || !std::isfinite(building.height) || building.height <= 0 || building.height > 1000.0 ||
                !std::isfinite(baseY) || !std::isfinite(foundation) || building.footprint.size() < 3) {
                error = {"assembly", "building", building.id, "height/material", "invalid building shell"};
                return false;
            }
            mesh.pinnedCell = mesh.CellForRing(building.footprint);
            if (!building.tiers.empty()) {
                const double podiumTop = baseY + curbHeight + building.tiers.front().bottomHeight;
                if (!emitBoxWalls(building.footprint, wallBottom, podiumTop, building.material, building.id + "/wall", error) ||
                    !mesh.Surface(building.footprint, podiumTop, materials.roof, building.id + "/podium-roof", error) ||
                    !mesh.PolygonCollisions(building.footprint, {}, baseY - foundation, podiumTop, building.id, "building", building.id, error))
                    return false;
                // Record a single crisp shaft box for HLOD (collapsing setbacks, parapets, and penthouses).
                pushHlodBox(building.tiers.front().footprint, wallBottom, wallTop, building.material, materials.roof, *mesh.pinnedCell);
                for (size_t ti = 0; ti < building.tiers.size(); ++ti) {
                    const auto  &tier = building.tiers[ti];
                    const double tBot = baseY + curbHeight + tier.bottomHeight;
                    const double tTop = baseY + curbHeight + tier.topHeight;
                    const auto  &tMat = tier.material.empty() ? building.material : tier.material;
                    if (!std::isfinite(tBot) || !std::isfinite(tTop) || tTop <= tBot || tier.footprint.size() < 3) {
                        error = {"assembly", "building", building.id, "tier", "invalid building tier"};
                        return false;
                    }
                    const auto suffix = "/tier/" + std::to_string(ti);
                    if (!emitBoxWalls(tier.footprint, tBot, tTop, tMat, building.id + suffix + "/wall", error) ||
                        !mesh.Surface(tier.footprint, tTop, materials.roof, building.id + suffix + "/roof", error) ||
                        !mesh.PolygonCollisions(tier.footprint, {}, tBot, tTop, building.id + suffix, "building", building.id, error))
                        return false;
                    if (ti + 1 == building.tiers.size() && building.roofStyle == RoofStyle::PARAPET) {
                        const double pH = building.parapetHeight > 0.0 ? building.parapetHeight : 0.9;
                        if (!emitBoxWalls(tier.footprint, tTop, tTop + pH, tMat, building.id + "/parapet", error))
                            return false;
                    }
                }
            } else {
                if (!emitBoxWalls(building.footprint, wallBottom, wallTop, building.material, building.id + "/wall", error))
                    return false;
                if (building.roofStyle == RoofStyle::GABLED && building.footprint.size() == 4) {
                    const auto  &p0 = building.footprint[0], &p1 = building.footprint[1];
                    const auto  &p2 = building.footprint[2], &p3 = building.footprint[3];
                    const double len01 = std::hypot(p1[0] - p0[0], p1[1] - p0[1]);
                    const double len12 = std::hypot(p2[0] - p1[0], p2[1] - p1[1]);
                    const double ridgeH = std::clamp(std::min(len01, len12) * 0.28, 1.2, 5.0);
                    Point        e0{}, e1{}, e2{}, e3{}, rA{}, rB{};
                    if (len01 >= len12) {
                        e0 = {p0[0], wallTop, p0[1]};
                        e1 = {p1[0], wallTop, p1[1]};
                        e2 = {p2[0], wallTop, p2[1]};
                        e3 = {p3[0], wallTop, p3[1]};
                        rA = {(p0[0] + p3[0]) * 0.5, wallTop + ridgeH, (p0[1] + p3[1]) * 0.5};
                        rB = {(p1[0] + p2[0]) * 0.5, wallTop + ridgeH, (p1[1] + p2[1]) * 0.5};
                    } else {
                        e0 = {p1[0], wallTop, p1[1]};
                        e1 = {p2[0], wallTop, p2[1]};
                        e2 = {p3[0], wallTop, p3[1]};
                        e3 = {p0[0], wallTop, p0[1]};
                        rA = {(p1[0] + p0[0]) * 0.5, wallTop + ridgeH, (p1[1] + p0[1]) * 0.5};
                        rB = {(p2[0] + p3[0]) * 0.5, wallTop + ridgeH, (p2[1] + p3[1]) * 0.5};
                    }
                    if (!mesh.Quad(materials.roof, building.id + "/roof", e0, rA, rB, e1, error) ||
                        !mesh.Quad(materials.roof, building.id + "/roof", e2, rB, rA, e3, error) ||
                        !mesh.Triangle(building.material, building.id + "/gable", e3, rA, e0, error) ||
                        !mesh.Triangle(building.material, building.id + "/gable", e1, rB, e2, error))
                        return false;
                } else {
                    if (!mesh.Surface(building.footprint, wallTop, materials.roof, building.id + "/roof", error))
                        return false;
                    if (building.roofStyle == RoofStyle::PARAPET) {
                        const double pH = building.parapetHeight > 0.0 ? building.parapetHeight : 0.9;
                        if (!emitBoxWalls(building.footprint, wallTop, wallTop + pH, building.material, building.id + "/parapet", error))
                            return false;
                    }
                }
                if (!mesh.PolygonCollisions(building.footprint, {}, baseY - foundation, wallTop, building.id, "building", building.id, error))
                    return false;
                pushHlodBox(building.footprint, wallBottom, wallTop, building.material, materials.roof, *mesh.pinnedCell);
            }
            mesh.pinnedCell.reset();
        }
        mesh.result.placements = buildings.placements;
        for (auto &placement : mesh.result.placements)
            placement.position[1] += curbHeight;
        output = std::move(mesh.result);
        return true;
    }
} // namespace sky::pcg::city::v2
