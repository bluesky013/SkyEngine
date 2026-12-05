//
// Created on 2026/11/29.
//

#include "SceneVctRenderer.h"

#include "SceneGiGeometry.h"
#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <bit>
#include <cmath>
#include <core/logger/Logger.h>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <optional>

namespace sky::aurora {
    namespace {
        using Slots = shared::SceneGiPassBindings;
        bool SameVolume(const SceneGiSettings &a, const SceneGiSettings &b)
        {
            return a.origin == b.origin && a.spacing == b.spacing && a.countX == b.countX && a.countY == b.countY && a.countZ == b.countZ &&
                   a.vctResolution == b.vctResolution;
        }
        bool SameLights(const shared::SceneGiParams &a, const shared::SceneGiParams &b)
        {
            return a.lightCount.x == b.lightCount.x && a.countsDistance.w == b.countsDistance.w &&
                   std::memcmp(a.positions, b.positions, sizeof(a.positions)) == 0 &&
                   std::memcmp(a.directions, b.directions, sizeof(a.directions)) == 0 && std::memcmp(a.colors, b.colors, sizeof(a.colors)) == 0 &&
                   std::memcmp(a.cones, b.cones, sizeof(a.cones)) == 0;
        }
    } // namespace

    Extent2D SceneVctAtlasExtent(uint32_t resolution)
    {
        const uint32_t columns = 1u << ((std::bit_width(resolution) - 1u + 1u) / 2u);
        return {resolution * columns, resolution * ((resolution + columns - 1u) / columns)};
    }

    SceneVctRegions BuildSceneVctRegions(const SceneGiSettings &settings, const SceneGiGeometry *previous, const SceneGiGeometry &current)
    {
        SceneVctRegions result;
        const auto      n      = settings.vctResolution;
        const auto      extent = SceneVctAtlasExtent(n);
        if (!previous || settings.vctForceFullUpdate) {
            result.rectangles.push_back({{}, extent});
            result.voxels = n * n * n;
            result.full   = true;
            return result;
        }
        if (previous == &current)
            return result;
        std::vector<uint8_t> dirty(n * n * n, 0);
        const Vector3        size{float(settings.countX - 1) * settings.spacing, float(settings.countY - 1) * settings.spacing,
                           float(settings.countZ - 1) * settings.spacing};
        const auto           mark = [&](const AABB &bounds) {
            uint32_t low[3], high[3];
            for (uint32_t axis = 0; axis < 3; ++axis) {
                const double origin = settings.origin.v[axis], length = size.v[axis];
                const float  magnitude = float(std::max(
                    {std::abs(origin), std::abs(origin + length), std::abs(double(bounds.min.v[axis])), std::abs(double(bounds.max.v[axis]))}));
                // Cover FP32 rounding of world-space centers and box comparisons before mapping back to cells.
                const double rounding = double(std::nextafter(magnitude, std::numeric_limits<float>::infinity())) - magnitude +
                                        2 * std::numeric_limits<float>::epsilon() * length;
                const double a = (double(bounds.min.v[axis]) - origin - rounding) * n / length;
                const double b = (double(bounds.max.v[axis]) - origin + rounding) * n / length;
                if (b < 0 || a > double(n))
                    return;
                low[axis]  = uint32_t(std::clamp(std::floor(a) - 1, 0., double(n - 1)));
                high[axis] = uint32_t(std::clamp(std::floor(b) + 1, 0., double(n - 1)));
            }
            for (uint32_t z = low[2]; z <= high[2]; ++z)
                for (uint32_t y = low[1]; y <= high[1]; ++y)
                    for (uint32_t x = low[0]; x <= high[0]; ++x)
                        dirty[x + n * (y + n * z)] = 1;
        };
        std::map<SceneGiInstanceKey, const SceneGiInstance *> old;
        for (const auto &instance : previous->contributors)
            old.emplace(GetSceneGiInstanceKey(instance.source), &instance);
        for (const auto &instance : current.contributors) {
            const auto found = old.find(GetSceneGiInstanceKey(instance.source));
            if (found == old.end()) {
                mark(instance.bounds);
                continue;
            }
            const auto &before = *found->second;
            if (before.mesh != instance.mesh || before.albedo != instance.albedo ||
                !std::equal(std::begin(before.source.world.v), std::end(before.source.world.v), std::begin(instance.source.world.v))) {
                mark(before.bounds);
                mark(instance.bounds);
            }
            old.erase(found);
        }
        for (const auto &[id, instance] : old)
            mark(instance->bounds);
        const uint32_t columns = extent.width / n;
        // Merge identical horizontal runs vertically, never counting or writing overlapping cells twice.
        for (uint32_t z = 0; z < n; ++z) {
            std::map<std::pair<uint32_t, uint32_t>, size_t> last;
            for (uint32_t y = 0; y < n; ++y) {
                std::map<std::pair<uint32_t, uint32_t>, size_t> row;
                for (uint32_t x = 0; x < n;) {
                    if (!dirty[x + n * (y + n * z)]) {
                        ++x;
                        continue;
                    }
                    const uint32_t start = x;
                    while (x < n && dirty[x + n * (y + n * z)])
                        ++x;
                    result.voxels += x - start;
                    const auto run   = std::pair{start, x - start};
                    const auto found = last.find(run);
                    if (found != last.end()) {
                        ++result.rectangles[found->second].extent.height;
                        row[run] = found->second;
                    } else {
                        row[run] = result.rectangles.size();
                        result.rectangles.push_back({{int32_t((z % columns) * n + start), int32_t((z / columns) * n + y)}, {x - start, 1}});
                    }
                }
                last = std::move(row);
            }
        }
        if (result.rectangles.size() > 512 || result.voxels > n * n * n * 3 / 4) {
            result = {{{{}, extent}}, n * n * n, true};
        }
        return result;
    }

    bool SceneVctRenderer::HasContentChanges(const SceneGiSettings                        &settings,
                                             const std::shared_ptr<const SceneGiGeometry> &geometry,
                                             const shared::SceneGiParams                  &params) const
    {
        return !committed.geometry || committed.geometry != geometry || !SameVolume(settings, committed.settings) ||
               !SameLights(params, committed.lighting);
    }

    bool SceneVctRenderer::NeedsUpdate(const SceneGiSettings                        &settings,
                                       const std::shared_ptr<const SceneGiGeometry> &geometry,
                                       const shared::SceneGiParams                  &params) const
    {
        return settings.vctForceFullUpdate || HasContentChanges(settings, geometry, params);
    }

    FrameOperationResult SceneVctRenderer::Build(FrameGraphBuildContext                &context,
                                                 const SceneGiSettings                 &settings,
                                                 std::shared_ptr<const SceneGiGeometry> geometry,
                                                 shared::SceneGiParams                 &params,
                                                 const PassResourceBindings            &resources,
                                                 const Programs                        &programs,
                                                 RadianceImages                        &images)
    {
        const auto n = settings.vctResolution;
        if (allocatedResolution != n) {
            std::array<FramePersistentImage, 8> images;
            for (size_t i = 0; i < images.size(); ++i) {
                const auto        extent = SceneVctAtlasExtent(i == 0 ? n : std::max(1u, n >> (i - 1)));
                Image::Descriptor desc;
                desc.format = PixelFormat::RGBA32_SFLOAT;
                desc.extent = {extent.width, extent.height, 1};
                desc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                auto image  = context.CreatePersistentImage(desc);
                if (const auto *error = std::get_if<FrameError>(&image))
                    return *error;
                images[i] = std::get<FramePersistentImage>(std::move(image));
            }
            surface = std::move(images[0]);
            for (size_t i = 0; i < radiance.size(); ++i)
                radiance[i] = std::move(images[i + 1]);
            allocatedResolution = n;
            committed           = {};
        }
        auto imported = context.ImportPersistentImage(surface);
        if (const auto *error = std::get_if<FrameError>(&imported))
            return *error;
        const auto     voxel = std::get<FrameImportedImage>(imported);
        RadianceImages levels;
        bool           initialized = voxel.initialized;
        for (size_t i = 0; i < levels.size(); ++i) {
            const auto image = context.ImportPersistentImage(radiance[i]);
            if (const auto *error = std::get_if<FrameError>(&image))
                return *error;
            const auto value = std::get<FrameImportedImage>(image);
            levels[i]        = value.image;
            initialized      = initialized && value.initialized;
        }
        if (NeedsUpdate(settings, geometry, params) || !initialized) {
            const bool compatible = initialized && committed.geometry && SameVolume(settings, committed.settings);
            const auto regions    = BuildSceneVctRegions(settings, compatible ? committed.geometry.get() : nullptr, *geometry);
            const auto raster = [&](const ShaderPtr &program, std::optional<GraphImageHandle> source, GraphImageHandle target, uint32_t resolution,
                                    std::span<const Rect2D> rectangles, LoadOp load, const char *label) -> FrameOperationResult {
                auto passResources = resources;
                if (source) {
                    if (const auto result = passResources.Image(Slots::gVctSource, *source); std::holds_alternative<FrameError>(result))
                        return result;
                }
                params.vct.z = float(resolution);
                if (const auto result = passResources.UniformData(Slots::gSceneGi, params); std::holds_alternative<FrameError>(result))
                    return result;
                RasterDraw draw;
                draw.shader              = program;
                draw.command.vertexCount = 3;
                const PassResourceBindings *groups[]{&passResources};
                if (const auto result = PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<FrameError>(result))
                    return result;
                FrameRasterPass pass;
                pass.color        = target;
                pass.load         = load;
                pass.clear        = {0.f, 0.f, 0.f, 0.f};
                pass.profileLabel = label;
                for (const auto &rectangle : rectangles) {
                    draw.scissor = rectangle;
                    pass.draws.push_back(draw);
                }
                return context.Raster(std::move(pass));
            };
            if (!regions.rectangles.empty()) {
                if (const auto result = raster(programs.voxelize, {}, voxel.image, n, regions.rectangles, compatible ? LoadOp::LOAD : LoadOp::CLEAR,
                                               "scene.vct.voxelize");
                    std::holds_alternative<FrameError>(result))
                    return result;
            }
            const Rect2D rectangle{{}, SceneVctAtlasExtent(n)};
            if (const auto result = raster(programs.relight, voxel.image, levels[0], n, {&rectangle, 1}, LoadOp::CLEAR, "scene.vct.relight");
                std::holds_alternative<FrameError>(result))
                return result;
            for (size_t i = 1; i < levels.size(); ++i) {
                const auto   resolution = std::max(1u, n >> i);
                const Rect2D mipRectangle{{}, SceneVctAtlasExtent(resolution)};
                params.vct.w = float(std::max(1u, n >> (i - 1)));
                if (const auto result =
                        raster(programs.filter, levels[i - 1], levels[i], resolution, {&mipRectangle, 1}, LoadOp::CLEAR, "scene.vct.filter");
                    std::holds_alternative<FrameError>(result))
                    return result;
            }
            pending = {context.GetInputs().prepared->packetSequence, settings, params, std::move(geometry)};
            if (const char *diagnostics = std::getenv("SKY_GI_DIAGNOSTICS"); diagnostics && std::strcmp(diagnostics, "1") == 0)
                LOG_I("SceneGi", "VCT_UPDATE sequence=%llu resolution=%u voxel_cells=%u total_cells=%u rectangles=%zu full=%u relight_cells=%u",
                      pending.sequence, n, regions.voxels, n * n * n, regions.rectangles.size(), regions.full ? 1u : 0u, n * n * n);
        }
        if (const auto result = context.Export(voxel.image); std::holds_alternative<FrameError>(result))
            return result;
        for (const auto level : levels) {
            if (const auto result = context.Export(level); std::holds_alternative<FrameError>(result))
                return result;
        }
        images = levels;
        return FrameOperationComplete{};
    }

    void SceneVctRenderer::OnFrameSubmitted(uint64_t sequence)
    {
        if (pending.geometry && pending.sequence == sequence) {
            committed = std::move(pending);
            pending   = {};
        }
    }
} // namespace sky::aurora
