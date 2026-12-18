//
// Created on 2026/12/15.
//

#include "SceneLightClusterer.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sky::aurora {
    namespace {
        struct PackedLight {
            Vector4 position;
            Vector4 direction;
            Vector4 color;
            Vector4 cone;
            bool            isDirectional = false;
            bool            castShadow    = false;
            Vector3         worldPos;
            float           range = 0.f;
            RenderLightDesc sourceDesc{};
        };

        Vector3 TransformPoint(const Matrix4 &m, const Vector3 &p)
        {
            return {m.v[0] * p.x + m.v[4] * p.y + m.v[8] * p.z + m.v[12],
                    m.v[1] * p.x + m.v[5] * p.y + m.v[9] * p.z + m.v[13],
                    m.v[2] * p.x + m.v[6] * p.y + m.v[10] * p.z + m.v[14]};
        }
    } // namespace

    bool BuildLightClusters(const PreparedViewData         &view,
                            const ClusteredLightGridConfig &config,
                            ClusteredLightBuffers          &out,
                            shared::SceneLightingParams    &params,
                            std::string                    &error)
    {
        if (config.gridX == 0 || config.gridY == 0 || config.gridZ == 0 || !std::isfinite(config.zNear) || !std::isfinite(config.zFar) ||
            config.zNear <= 0.f || config.zFar <= config.zNear) {
            error = "Invalid clustered lighting grid configuration";
            return false;
        }

        std::vector<PackedLight> directional;
        std::vector<PackedLight> punctual;
        directional.reserve(4);
        punctual.reserve(view.lights.size());

        for (const auto &source : view.lights) {
            const auto &light = source.light;
            if (light.unit >= RenderLightUnit::END || (light.unit == RenderLightUnit::PHOTOMETRIC && light.intensity > 1.e9f)) {
                error = "Invalid light unit or photometric intensity";
                return false;
            }
            auto direction = light.direction;
            if (light.kind != RenderLightKind::POINT) {
                const double length = std::sqrt((double(direction.x) * direction.x) + (double(direction.y) * direction.y) +
                                                (double(direction.z) * direction.z));
                if (!std::isfinite(length) || length < 1e-6) {
                    error = "Directional and spot lights require a nonzero finite direction";
                    return false;
                }
                direction = {static_cast<float>(direction.x / length), static_cast<float>(direction.y / length),
                             static_cast<float>(direction.z / length)};
            }
            if (!std::isfinite(light.color.x * light.intensity) || !std::isfinite(light.color.y * light.intensity) ||
                !std::isfinite(light.color.z * light.intensity)) {
                error = "Light radiance exceeds the finite range";
                return false;
            }
            const bool   physical   = light.unit == RenderLightUnit::PHOTOMETRIC;
            const double luminance  = double(light.color.x) * .2126 + double(light.color.y) * .7152 + double(light.color.z) * .0722;
            const double colorScale = physical && luminance > 0 ? 1. / luminance : 1.;

            PackedLight packed;
            packed.position      = {source.position.x, source.position.y, source.position.z, light.range};
            packed.direction     = {direction.x, direction.y, direction.z, static_cast<float>(light.kind)};
            packed.color         = {static_cast<float>(light.color.x * colorScale), static_cast<float>(light.color.y * colorScale),
                                    static_cast<float>(light.color.z * colorScale), light.intensity};
            packed.cone          = {std::cos(light.innerConeAngle), std::cos(light.outerConeAngle), physical ? 1.f : 0.f,
                                    physical ? 1.f / PHYSICAL_LUMINANCE_SCALE : 1.f};
            packed.isDirectional = light.kind == RenderLightKind::DIRECTIONAL;
            packed.castShadow    = light.castShadow;
            packed.worldPos      = source.position;
            packed.range         = light.range;
            packed.sourceDesc    = light;
            packed.sourceDesc.direction = direction;
            if (packed.isDirectional)
                directional.push_back(packed);
            else
                punctual.push_back(packed);
        }

        std::vector<PackedLight> ordered;
        ordered.reserve(directional.size() + punctual.size());
        ordered.insert(ordered.end(), directional.begin(), directional.end());
        ordered.insert(ordered.end(), punctual.begin(), punctual.end());

        out                  = {};
        out.directionalCount = static_cast<uint32_t>(directional.size());
        out.totalLights      = static_cast<uint32_t>(ordered.size());
        out.lights.reserve(std::max<size_t>(1, ordered.size()) * 4);
        if (ordered.empty()) {
            out.lights.resize(4, Vector4{0.f, 0.f, 0.f, 0.f});
        } else {
            for (size_t i = 0; i < ordered.size(); ++i) {
                const auto &l = ordered[i];
                out.lights.push_back(l.position);
                out.lights.push_back(l.direction);
                out.lights.push_back(l.color);
                out.lights.push_back(l.cone);
                if (out.shadowLightIndex == 0 && l.isDirectional && l.castShadow && !view.shadowCasters.empty()) {
                    out.shadowLightIndex = static_cast<uint32_t>(i + 1);
                    out.shadowLight      = l.sourceDesc;
                }
            }
        }

        // Fill legacy inline UBO slots for the first min(8, N) lights.
        const size_t inlineCount = std::min<size_t>(ordered.size(), std::size(params.positions));
        for (size_t i = 0; i < inlineCount; ++i) {
            params.positions[i]  = ordered[i].position;
            params.directions[i] = ordered[i].direction;
            params.colors[i]     = ordered[i].color;
            params.cones[i]      = ordered[i].cone;
        }
        const bool useClustered = ordered.size() > std::size(params.positions);
        params.lightCount       = {static_cast<float>(ordered.size()), useClustered ? 1.f : 0.f, static_cast<float>(out.directionalCount), 0.f};

        const uint32_t clusterCount = config.gridX * config.gridY * config.gridZ;
        const float    logRatio     = std::log(config.zFar / config.zNear);
        const float    logScale     = static_cast<float>(config.gridZ) / logRatio;
        const float    logBias      = -static_cast<float>(config.gridZ) * std::log(config.zNear) / logRatio;

        params.clusterGrid       = {static_cast<float>(config.gridX), static_cast<float>(config.gridY), static_cast<float>(config.gridZ),
                                    static_cast<float>(out.directionalCount)};
        params.clusterProjection = {config.zNear, config.zFar, logScale, logBias};
        params.clusterView       = view.view.view;

        std::vector<std::vector<uint32_t>> bins(clusterCount);
        const Matrix4                      viewProj = view.view.projection * view.view.view;
        for (uint32_t li = out.directionalCount; li < out.totalLights; ++li) {
            const auto &l = ordered[li];
            if (l.range <= 0.f)
                continue;
            const Vector3 vp    = TransformPoint(view.view.view, l.worldPos);
            const float   depth = std::abs(vp.z);
            const float   dMin  = std::max(config.zNear, depth - l.range);
            const float   dMax  = std::min(config.zFar, depth + l.range);
            if (dMin > config.zFar || dMax < config.zNear)
                continue;

            const int32_t z0 = std::clamp(static_cast<int32_t>(std::floor(std::log(dMin) * logScale + logBias)), 0,
                                          static_cast<int32_t>(config.gridZ) - 1);
            const int32_t z1 = std::clamp(static_cast<int32_t>(std::floor(std::log(dMax) * logScale + logBias)), 0,
                                          static_cast<int32_t>(config.gridZ) - 1);

            // Project 8 corners of the light AABB to NDC to compute conservative screen-tile bounds.
            float minNdcX = 1.f, maxNdcX = -1.f, minNdcY = 1.f, maxNdcY = -1.f;
            bool  anyBehindNear = false;
            for (uint32_t corner = 0; corner < 8; ++corner) {
                const Vector3 c{l.worldPos.x + ((corner & 1u) ? l.range : -l.range),
                                l.worldPos.y + ((corner & 2u) ? l.range : -l.range),
                                l.worldPos.z + ((corner & 4u) ? l.range : -l.range)};
                const Vector4 clip = viewProj * Vector4{c.x, c.y, c.z, 1.f};
                if (clip.w <= 1e-4f) {
                    anyBehindNear = true;
                    break;
                }
                const float nx = clip.x / clip.w;
                const float ny = clip.y / clip.w;
                minNdcX        = std::min(minNdcX, nx);
                maxNdcX        = std::max(maxNdcX, nx);
                minNdcY        = std::min(minNdcY, ny);
                maxNdcY        = std::max(maxNdcY, ny);
            }
            int32_t x0 = 0, x1 = static_cast<int32_t>(config.gridX) - 1;
            int32_t y0 = 0, y1 = static_cast<int32_t>(config.gridY) - 1;
            if (!anyBehindNear) {
                if (maxNdcX < -1.f || minNdcX > 1.f || maxNdcY < -1.f || minNdcY > 1.f)
                    continue;
                const float u0 = std::clamp(minNdcX * 0.5f + 0.5f, 0.f, 1.f);
                const float u1 = std::clamp(maxNdcX * 0.5f + 0.5f, 0.f, 1.f);
                const float v0 = std::clamp(minNdcY * 0.5f + 0.5f, 0.f, 1.f);
                const float v1 = std::clamp(maxNdcY * 0.5f + 0.5f, 0.f, 1.f);
                x0 = std::clamp(static_cast<int32_t>(std::floor(u0 * config.gridX)), 0, static_cast<int32_t>(config.gridX) - 1);
                x1 = std::clamp(static_cast<int32_t>(std::floor(u1 * config.gridX)), 0, static_cast<int32_t>(config.gridX) - 1);
                y0 = std::clamp(static_cast<int32_t>(std::floor(v0 * config.gridY)), 0, static_cast<int32_t>(config.gridY) - 1);
                y1 = std::clamp(static_cast<int32_t>(std::floor(v1 * config.gridY)), 0, static_cast<int32_t>(config.gridY) - 1);
            }

            for (int32_t cz = z0; cz <= z1; ++cz) {
                for (int32_t cy = y0; cy <= y1; ++cy) {
                    const uint32_t rowBase = (static_cast<uint32_t>(cz) * config.gridY + static_cast<uint32_t>(cy)) * config.gridX;
                    for (int32_t cx = x0; cx <= x1; ++cx) {
                        bins[rowBase + static_cast<uint32_t>(cx)].push_back(li);
                    }
                }
            }
        }

        // Pack headers + 4-index quads into gLightClusters.
        size_t totalIndexQuads = 0;
        for (const auto &bin : bins)
            totalIndexQuads += (bin.size() + 3u) / 4u;
        out.clusters.resize(clusterCount + std::max<size_t>(1, totalIndexQuads), Vector4{0.f, 0.f, 0.f, 0.f});
        uint32_t cursor = clusterCount;
        for (uint32_t ci = 0; ci < clusterCount; ++ci) {
            const auto &bin = bins[ci];
            out.clusters[ci] = {static_cast<float>(cursor), static_cast<float>(bin.size()), 0.f, 0.f};
            for (size_t k = 0; k < bin.size(); k += 4) {
                Vector4 quad{0.f, 0.f, 0.f, 0.f};
                for (size_t lane = 0; lane < 4 && (k + lane) < bin.size(); ++lane)
                    quad[lane] = static_cast<float>(bin[k + lane]);
                out.clusters[cursor++] = quad;
            }
        }
        return true;
    }
} // namespace sky::aurora
