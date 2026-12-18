#include "SceneShadow.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sky::aurora {
    namespace {
        Vector3 SafeNormalize(Vector3 v, Vector3 fallback) noexcept
        {
            const float lenSq = v.x * v.x + v.y * v.y + v.z * v.z;
            if (!std::isfinite(lenSq) || lenSq < 1e-10f) {
                return fallback;
            }
            const float inv = 1.f / std::sqrt(lenSq);
            return {v.x * inv, v.y * inv, v.z * inv};
        }

        uint32_t SnapShadowResolution(uint32_t requested) noexcept
        {
            if (requested <= 512u)
                return 512u;
            if (requested <= 1024u)
                return 1024u;
            if (requested <= 2048u)
                return 2048u;
            return 4096u;
        }

        float NextPowerOfTwo(float value) noexcept
        {
            float p = 16.f;
            while (p < value && p < 65536.f) {
                p *= 2.f;
            }
            return p;
        }

        struct CameraFrustumInfo {
            Vector3 position{0.f, 0.f, 0.f};
            Vector3 right{1.f, 0.f, 0.f};
            Vector3 up{0.f, 1.f, 0.f};
            Vector3 forward{0.f, 0.f, -1.f};
            bool    perspective = true;
            float   tanHalfFovX = 1.f;
            float   tanHalfFovY = 1.f;
            float   orthoHalfW  = 10.f;
            float   orthoHalfH  = 10.f;
            float   nearPlane   = 0.1f;
            float   farPlane    = 1000.f;
        };

        CameraFrustumInfo ExtractCameraFrustum(const ViewDesc &viewDesc) noexcept
        {
            CameraFrustumInfo info;
            info.position = viewDesc.cameraPosition;
            const auto &V = viewDesc.view;
            const auto &P = viewDesc.projection;

            info.perspective = std::abs(P.v[11]) > 0.5f;
            float dirSign    = -1.f;
            if (info.perspective) {
                dirSign = (P.v[11] > 0.5f) ? 1.f : -1.f;
            } else {
                const bool positiveViewZForward =
                    (viewDesc.depthMode == RenderDepthMode::FORWARD) ? (P.v[10] > 0.f) : (P.v[10] < 0.f);
                dirSign = positiveViewZForward ? 1.f : -1.f;
            }

            // Column-major view matrix: row 0 = right, row 1 = up, row 2 = dirSign * forward.
            info.forward        = SafeNormalize({dirSign * V.v[2], dirSign * V.v[6], dirSign * V.v[10]}, {0.f, 0.f, dirSign});
            const Vector3 rawUp = SafeNormalize({V.v[1], V.v[5], V.v[9]}, {0.f, 1.f, 0.f});
            info.right          = SafeNormalize(info.forward.Cross(rawUp), {1.f, 0.f, 0.f});
            info.up             = SafeNormalize(info.right.Cross(info.forward), {0.f, 1.f, 0.f});

            if (info.perspective) {
                info.tanHalfFovX = (std::isfinite(P.v[0]) && std::abs(P.v[0]) > 1e-4f) ? std::clamp(1.f / std::abs(P.v[0]), 0.05f, 4.f) : 1.f;
                info.tanHalfFovY = (std::isfinite(P.v[5]) && std::abs(P.v[5]) > 1e-4f) ? std::clamp(1.f / std::abs(P.v[5]), 0.05f, 4.f) : 1.f;

                float nearZ = 0.1f;
                float farZ  = 10000.f;
                if (viewDesc.depthMode == RenderDepthMode::REVERSE) {
                    // Reverse-Z perspective: z_ndc = 1 at near, 0 at far (or P[10]==0 for infinite far).
                    if (std::abs(P.v[10] + 1.f) > 1e-6f) {
                        nearZ = P.v[14] / (P.v[10] + 1.f);
                    } else {
                        nearZ = P.v[14];
                    }
                    if (std::abs(P.v[10]) > 1e-6f) {
                        farZ = P.v[14] / P.v[10];
                    }
                } else {
                    // Standard-Z perspective: z_ndc = 0 at near, 1 at far.
                    if (std::abs(P.v[10]) > 1e-6f) {
                        nearZ = P.v[14] / P.v[10];
                    }
                    if (std::abs(P.v[10] + 1.f) > 1e-6f) {
                        farZ = P.v[14] / (P.v[10] + 1.f);
                    }
                }
                info.nearPlane = (std::isfinite(nearZ) && nearZ > 0.f) ? std::clamp(nearZ, 0.05f, 100.f) : 0.1f;
                info.farPlane  = (std::isfinite(farZ) && farZ > info.nearPlane) ? std::min(farZ, 100000.f) : 10000.f;
            } else {
                info.orthoHalfW = (std::isfinite(P.v[0]) && std::abs(P.v[0]) > 1e-5f) ? std::clamp(1.f / std::abs(P.v[0]), 0.5f, 5000.f) : 10.f;
                info.orthoHalfH = (std::isfinite(P.v[5]) && std::abs(P.v[5]) > 1e-5f) ? std::clamp(1.f / std::abs(P.v[5]), 0.5f, 5000.f) : 10.f;
                info.nearPlane  = 0.1f;
                info.farPlane   = 1000.f;
                if (std::abs(P.v[10]) > 1e-6f) {
                    const float eyeViewZ = V.v[2] * info.position.x + V.v[6] * info.position.y + V.v[10] * info.position.z + V.v[14];
                    const float d0       = (-P.v[14] / P.v[10] - eyeViewZ) * dirSign;
                    const float d1       = ((1.f - P.v[14]) / P.v[10] - eyeViewZ) * dirSign;
                    const float nearZ    = std::min(d0, d1);
                    const float farZ     = std::max(d0, d1);
                    if (std::isfinite(nearZ) && std::isfinite(farZ) && farZ > nearZ && farZ > 0.f) {
                        info.nearPlane = std::clamp(nearZ, 0.05f, 100.f);
                        info.farPlane  = std::min(std::max(farZ, info.nearPlane + 0.5f), 100000.f);
                    }
                }
            }
            return info;
        }

        // Exact analytical minimal bounding sphere for a camera frustum slice [z0, z1]:
        // radius depends only on (z0, z1, fovX, fovY) -> strictly invariant under camera rotation and translation.
        void ComputeSliceBoundingSphere(const CameraFrustumInfo &cam,
                                        float                    z0,
                                        float                    z1,
                                        Vector3                 &outCenterWorld,
                                        float                   &outRadius) noexcept
        {
            const float dz = std::max(z1 - z0, 0.05f);
            float       centerZ = 0.5f * (z0 + z1);
            float       radius  = 1.f;
            if (cam.perspective) {
                const float w0   = z0 * cam.tanHalfFovX;
                const float h0   = z0 * cam.tanHalfFovY;
                const float w1   = z1 * cam.tanHalfFovX;
                const float h1   = z1 * cam.tanHalfFovY;
                const float r0Sq = w0 * w0 + h0 * h0;
                const float r1Sq = w1 * w1 + h1 * h1;
                if (r1Sq >= r0Sq + dz * dz) {
                    centerZ = z1;
                    radius  = std::sqrt(r1Sq);
                } else {
                    centerZ = 0.5f * (z0 + z1) + (r1Sq - r0Sq) / (2.f * dz);
                    const float df = z1 - centerZ;
                    radius         = std::sqrt(df * df + r1Sq);
                }
            } else {
                const float halfDz = 0.5f * dz;
                radius             = std::sqrt(cam.orthoHalfW * cam.orthoHalfW + cam.orthoHalfH * cam.orthoHalfH + halfDz * halfDz);
            }
            // Quantize radius slightly upward so floating-point noise never shifts world texel size.
            outRadius      = std::max(0.5f, std::ceil(radius * 16.f) / 16.f);
            outCenterWorld = cam.position + cam.forward * centerZ;
        }

        void ProjectAabbOnAxes(const AABB    &bounds,
                               const Vector3 &right,
                               const Vector3 &up,
                               const Vector3 &forward,
                               float         &cx,
                               float         &ex,
                               float         &cy,
                               float         &ey,
                               float         &cz,
                               float         &ez) noexcept
        {
            const Vector3 center  = (bounds.min + bounds.max) * 0.5f;
            const Vector3 extents = (bounds.max - bounds.min) * 0.5f;
            cx = right.Dot(center);
            ex = std::abs(right.x) * extents.x + std::abs(right.y) * extents.y + std::abs(right.z) * extents.z;
            cy = up.Dot(center);
            ey = std::abs(up.x) * extents.x + std::abs(up.y) * extents.y + std::abs(up.z) * extents.z;
            cz = forward.Dot(center);
            ez = std::abs(forward.x) * extents.x + std::abs(forward.y) * extents.y + std::abs(forward.z) * extents.z;
        }
    } // namespace

    DirectionalShadowConfig SanitizeDirectionalShadowConfig(const RenderLightDesc &light) noexcept
    {
        DirectionalShadowConfig cfg;
        cfg.maxDistance        = (std::isfinite(light.shadowDistance) && light.shadowDistance > 0.f) ? std::clamp(light.shadowDistance, 10.f, 4000.f) : 600.f;
        cfg.cascadeCount       = std::clamp(light.shadowCascadeCount, 1u, ShadowCascadePlan::MAX_CASCADES);
        cfg.resolution         = SnapShadowResolution(light.shadowResolution);
        cfg.splitLambda        = std::isfinite(light.shadowSplitLambda) ? std::clamp(light.shadowSplitLambda, 0.f, 1.f) : 0.75f;
        cfg.transitionFraction = std::isfinite(light.shadowTransitionFraction) ? std::clamp(light.shadowTransitionFraction, 0.f, 0.35f) : 0.10f;
        cfg.fadeFraction       = std::isfinite(light.shadowFadeFraction) ? std::clamp(light.shadowFadeFraction, 0.f, 0.5f) : 0.15f;
        cfg.depthBiasTexels    = (std::isfinite(light.shadowDepthBias) && light.shadowDepthBias >= 0.f) ? std::min(light.shadowDepthBias, 16.f) : 0.5f;
        cfg.slopeBiasScale     = (std::isfinite(light.shadowSlopeBias) && light.shadowSlopeBias >= 0.f) ? std::min(light.shadowSlopeBias, 16.f) : 1.5f;
        cfg.normalBiasTexels   = (std::isfinite(light.shadowNormalBias) && light.shadowNormalBias >= 0.f) ? std::min(light.shadowNormalBias, 16.f) : 1.5f;
        return cfg;
    }

    std::variant<FrameError, ShadowCascadePlan>
    BuildDirectionalShadowCascades(const PreparedViewData &view, const RenderLightDesc &light)
    {
        const DirectionalShadowConfig cfg = SanitizeDirectionalShadowConfig(light);
        const CameraFrustumInfo       cam = ExtractCameraFrustum(view.view);

        const Vector3 forward = SafeNormalize(light.direction, {0.f, -1.f, 0.f});
        const Vector3 upRef   = (std::abs(forward.y) > 0.95f) ? Vector3{1.f, 0.f, 0.f} : Vector3{0.f, 1.f, 0.f};
        const Vector3 right   = SafeNormalize(upRef.Cross(forward), {1.f, 0.f, 0.f});
        const Vector3 up      = SafeNormalize(forward.Cross(right), {0.f, 1.f, 0.f});

        // Validate mesh bounds and measure scene extent along camera forward for automatic small-scene tightening.
        bool  anyBounds          = false;
        float maxReceiverViewZ   = 0.f;
        float maxSceneDistFromCam = 0.f;
        for (const auto *list : {&view.draws, &view.shadowCasters}) {
            for (const auto &draw : *list) {
                if (!draw.worldBounds) {
                    return FrameError{.code = FrameErrorCode::UNSUPPORTED, .message = "Directional shadows require mesh bounds"};
                }
                anyBounds = true;
                const auto   &b      = *draw.worldBounds;
                const Vector3 center = (b.min + b.max) * 0.5f;
                const Vector3 ext    = (b.max - b.min) * 0.5f;
                const Vector3 rel    = center - cam.position;
                const float   fwd    = rel.Dot(cam.forward);
                const float   extFwd = std::abs(cam.forward.x) * ext.x + std::abs(cam.forward.y) * ext.y + std::abs(cam.forward.z) * ext.z;
                maxReceiverViewZ     = std::max(maxReceiverViewZ, fwd + extFwd);
                const float diag     = std::sqrt(ext.x * ext.x + ext.y * ext.y + ext.z * ext.z);
                const float dist     = std::sqrt(rel.x * rel.x + rel.y * rel.y + rel.z * rel.z) + diag;
                maxSceneDistFromCam  = std::max(maxSceneDistFromCam, dist);
            }
        }

        ShadowCascadePlan plan;
        plan.cameraForward      = cam.forward;
        plan.lightRight         = right;
        plan.lightUp            = up;
        plan.lightForward       = forward;
        plan.cascadeCount       = cfg.cascadeCount;
        plan.resolution         = cfg.resolution;
        plan.transitionFraction = cfg.transitionFraction;
        plan.fadeFraction       = cfg.fadeFraction;
        plan.depthBiasTexels    = cfg.depthBiasTexels;
        plan.slopeBiasScale     = cfg.slopeBiasScale;
        plan.normalBiasTexels   = cfg.normalBiasTexels;

        if (!anyBounds) {
            plan.maxShadowDistance = cfg.maxDistance;
            return plan;
        }

        const float nearD = std::max(cam.nearPlane, 0.2f);
        float       farD  = std::min(cam.farPlane, cfg.maxDistance);
        // For small scenes whose entire extent is much closer than shadowDistance, quantize farD to a stable
        // power-of-two ceiling so small rooms retain high texel density without per-frame radius jitter.
        const float sceneExtent = std::max(maxReceiverViewZ, maxSceneDistFromCam * 0.75f);
        bool        tightened   = false;
        if (sceneExtent > 0.f && sceneExtent < farD * 0.5f) {
            const float tightenedFar = NextPowerOfTwo(sceneExtent + 2.f);
            if (tightenedFar < farD) {
                farD      = tightenedFar;
                tightened = true;
            }
        }
        farD = std::max(farD, nearD * 4.f);
        // Apply far-distance shadow fade only at the configured shadowDistance ceiling, not inside tight scenes or short ortho cameras.
        plan.maxShadowDistance = (tightened || cam.farPlane < cfg.maxDistance) ? std::max(cfg.maxDistance, farD) : farD;

        // PSSM practical log/linear cascade split distribution.
        std::array<float, ShadowCascadePlan::MAX_CASCADES> splitFars{};
        const uint32_t                                     count = cfg.cascadeCount;
        for (uint32_t c = 0; c < count; ++c) {
            const float frac = static_cast<float>(c + 1u) / static_cast<float>(count);
            const float logS = nearD * std::pow(farD / nearD, frac);
            const float uniS = nearD + (farD - nearD) * frac;
            splitFars[c]     = cfg.splitLambda * logS + (1.f - cfg.splitLambda) * uniS;
        }
        splitFars[count - 1u] = farD;
        for (uint32_t c = count; c < ShadowCascadePlan::MAX_CASCADES; ++c) {
            splitFars[c] = farD;
        }

        // Pre-project shadow casters once into light space for fast per-cascade SAT culling & tight Z fitting.
        struct LightSpaceCaster {
            float minX, maxX, minY, maxY, minZ, maxZ;
        };
        std::vector<LightSpaceCaster> projectedCasters;
        projectedCasters.reserve(view.shadowCasters.size());
        for (const auto &caster : view.shadowCasters) {
            float cx, ex, cy, ey, cz, ez;
            ProjectAabbOnAxes(*caster.worldBounds, right, up, forward, cx, ex, cy, ey, cz, ez);
            projectedCasters.push_back({cx - ex, cx + ex, cy - ey, cy + ey, cz - ez, cz + ez});
        }

        const float resF = static_cast<float>(cfg.resolution);
        for (uint32_t c = 0; c < count; ++c) {
            const float z1 = splitFars[c];
            // Extend cascade near plane slightly into the previous cascade so transition-band blending always stays in-bounds.
            const float prevFar = (c == 0u) ? cam.nearPlane : splitFars[c - 1u];
            const float z0      = (c == 0u) ? cam.nearPlane : std::max(cam.nearPlane, prevFar * (1.f - cfg.transitionFraction));

            Vector3 sphereCenter;
            float   sphereRadius = 1.f;
            ComputeSliceBoundingSphere(cam, z0, z1, sphereCenter, sphereRadius);

            const float texelSize = (2.f * sphereRadius) / resF;
            const float cx        = right.Dot(sphereCenter);
            const float cy        = up.Dot(sphereCenter);
            const float cz        = forward.Dot(sphereCenter);

            // Lock ortho bounds to an exact world-space texel grid to eliminate shadow edge swimming.
            const float snappedX = std::floor(cx / texelSize) * texelSize;
            const float snappedY = std::floor(cy / texelSize) * texelSize;

            auto &cascade      = plan.cascades[c];
            cascade.splitNear  = z0;
            cascade.splitFar   = z1;
            cascade.minX       = snappedX - sphereRadius;
            cascade.maxX       = snappedX + sphereRadius;
            cascade.minY       = snappedY - sphereRadius;
            cascade.maxY       = snappedY + sphereRadius;
            cascade.texelSize  = texelSize;

            // Compute exact receiver light-space Z span from the 8 frustum slice corners.
            float sliceMinZ = cz - sphereRadius;
            float sliceMaxZ = cz + sphereRadius;
            {
                const float w0 = cam.perspective ? z0 * cam.tanHalfFovX : cam.orthoHalfW;
                const float h0 = cam.perspective ? z0 * cam.tanHalfFovY : cam.orthoHalfH;
                const float w1 = cam.perspective ? z1 * cam.tanHalfFovX : cam.orthoHalfW;
                const float h1 = cam.perspective ? z1 * cam.tanHalfFovY : cam.orthoHalfH;
                sliceMinZ      = std::numeric_limits<float>::max();
                sliceMaxZ      = -std::numeric_limits<float>::max();
                for (int plane = 0; plane < 2; ++plane) {
                    const float z = (plane == 0) ? z0 : z1;
                    const float w = (plane == 0) ? w0 : w1;
                    const float h = (plane == 0) ? h0 : h1;
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            const Vector3 corner = cam.position + cam.forward * z + cam.right * (w * float(sx)) + cam.up * (h * float(sy));
                            const float   lz     = forward.Dot(corner);
                            sliceMinZ            = std::min(sliceMinZ, lz);
                            sliceMaxZ            = std::max(sliceMaxZ, lz);
                        }
                    }
                }
            }

            // Tighten light-space Z range to casters actually intersecting this cascade's XY prism.
            float casterMinZ = sliceMinZ;
            bool  hasCasters = false;
            for (const auto &caster : projectedCasters) {
                if (caster.maxX < cascade.minX || caster.minX > cascade.maxX || caster.maxY < cascade.minY || caster.minY > cascade.maxY) {
                    continue;
                }
                if (caster.minZ > sliceMaxZ) {
                    continue;
                }
                hasCasters = true;
                casterMinZ = std::min(casterMinZ, caster.minZ);
            }

            // Include small upstream/downstream margin; vertex-shader depth pancaking protects any caster further upstream.
            const float zMargin = std::max(1.f, texelSize * 4.f);
            cascade.minZ        = std::min(sliceMinZ, casterMinZ) - zMargin;
            cascade.maxZ        = std::max(sliceMaxZ + zMargin, cascade.minZ + 1.f);
            cascade.depthRange  = cascade.maxZ - cascade.minZ;
            cascade.hasCasters  = hasCasters;

            const float sizeX = cascade.maxX - cascade.minX;
            const float sizeY = cascade.maxY - cascade.minY;
            const float sizeZ = cascade.depthRange;

            Matrix4 proj{};
            for (uint32_t axis = 0; axis < 3; ++axis) {
                proj.v[axis * 4]       = right[axis] * 2.f / sizeX;
                proj.v[(axis * 4) + 1] = up[axis] * 2.f / sizeY;
                proj.v[(axis * 4) + 2] = forward[axis] / sizeZ;
                proj.v[(axis * 4) + 3] = 0.f;
            }
            proj.v[12] = -(cascade.maxX + cascade.minX) / sizeX;
            proj.v[13] = -(cascade.maxY + cascade.minY) / sizeY;
            proj.v[14] = -cascade.minZ / sizeZ;
            proj.v[15] = 1.f;

            if (!std::ranges::all_of(proj.v, [](float v) { return std::isfinite(v); })) {
                return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Shadow projection exceeds the finite coordinate range"};
            }
            cascade.projection = proj;
        }

        // Fill unused cascade slots with the last valid cascade to keep shader parameters finite.
        for (uint32_t c = count; c < ShadowCascadePlan::MAX_CASCADES; ++c) {
            plan.cascades[c]            = plan.cascades[count - 1u];
            plan.cascades[c].hasCasters = false;
        }

        plan.splits      = {splitFars[0], splitFars[1], splitFars[2], splitFars[3]};
        plan.texelSizes  = {plan.cascades[0].texelSize, plan.cascades[1].texelSize, plan.cascades[2].texelSize, plan.cascades[3].texelSize};
        plan.depthRanges = {plan.cascades[0].depthRange, plan.cascades[1].depthRange, plan.cascades[2].depthRange, plan.cascades[3].depthRange};
        return plan;
    }

    bool CasterIntersectsShadowCascade(const ShadowCascadePlan &plan, uint32_t cascadeIndex, const AABB &worldBounds) noexcept
    {
        if (cascadeIndex >= plan.cascadeCount) {
            return false;
        }
        const auto &cascade = plan.cascades[cascadeIndex];
        float       cx, ex, cy, ey, cz, ez;
        ProjectAabbOnAxes(worldBounds, plan.lightRight, plan.lightUp, plan.lightForward, cx, ex, cy, ey, cz, ez);
        if (cx + ex < cascade.minX || cx - ex > cascade.maxX) {
            return false;
        }
        if (cy + ey < cascade.minY || cy - ey > cascade.maxY) {
            return false;
        }
        // Only cull casters strictly downstream of the cascade's furthest receiver along the light rays.
        if (cz - ez > cascade.maxZ) {
            return false;
        }
        return true;
    }

} // namespace sky::aurora
