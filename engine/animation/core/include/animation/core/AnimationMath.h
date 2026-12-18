#pragma once

#include <animation/core/AnimationTypes.h>
#include <core/math/Matrix4.h>
#include <core/math/Quaternion.h>
#include <core/math/Transform.h>
#include <core/math/Vector3.h>

#include <cmath>
#include <cstddef>

namespace sky::animation {

    inline bool IsFiniteFloat(float v) noexcept
    {
        return std::isfinite(v);
    }

    inline bool IsFiniteVec3(const Vector3 &v) noexcept
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    inline bool IsFiniteQuat(const Quaternion &q) noexcept
    {
        return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
    }

    inline bool IsFiniteTransform(const Transform &t) noexcept
    {
        return IsFiniteVec3(t.translation) && IsFiniteVec3(t.scale) && IsFiniteQuat(t.rotation);
    }

    inline bool IsFullWeight(float weight) noexcept
    {
        return weight >= ANIM_INV_BLEND_WEIGHT_THRESHOLD;
    }

    inline bool IsRelevantWeight(float weight) noexcept
    {
        return weight > ANIM_BLEND_WEIGHT_THRESHOLD;
    }

    AnimFrameTime ConvertTimeToFrame(float timeSeconds, float frameRate) noexcept;

    // Shortest-arc normalized spherical linear interpolation (clamped against NaN).
    Quaternion SlerpShortest(const Quaternion &a, const Quaternion &b, float alpha) noexcept;

    // Fast hemisphere-aligned normalized linear interpolation for real-time pose blending.
    Quaternion NLerpShortest(const Quaternion &a, const Quaternion &b, float alpha) noexcept;

    // Shortest-arc hemisphere alignment so q aligns with reference.
    Quaternion AlignHemisphere(const Quaternion &q, const Quaternion &reference) noexcept;

    // Cubic Hermite scalar/vector interpolation on [0, 1] with scaled tangents.
    float   CubicHermiteFloat(float p0, float m0, float p1, float m1, float t, float dt) noexcept;
    Vector3 CubicHermiteVec3(const Vector3 &p0, const Vector3 &m0, const Vector3 &p1, const Vector3 &m1, float t, float dt) noexcept;

    // Smooth transition easing curves.
    float EvaluateEaseCurve(float alpha, uint8_t curveKind) noexcept;

    // Build rotation quaternion rotating unit vector `from` onto unit vector `to`.
    Quaternion QuatFromTo(const Vector3 &from, const Vector3 &to) noexcept;

    // Decompose orthonormal upper-3x3 + scale + translation from a bone model matrix.
    bool DecomposeModelMatrix(const Matrix4 &mat, Transform &out) noexcept;

    // Blend TRS transforms (override and additive).
    Transform BlendTransformOverride(const Transform &dst, const Transform &src, float weight) noexcept;
    Transform BlendTransformAdditiveLocal(const Transform &dst, const Transform &delta, float weight) noexcept;

    // Compute additive delta (pose relative to reference): delta.t = p.t - r.t, delta.s = p.s - r.s, delta.r = r.r^-1 * p.r.
    Transform MakeAdditiveDeltaLocal(const Transform &pose, const Transform &refPose) noexcept;

    // Apply SocketScaleRule to a bone model matrix before multiplying socket localOffset.
    Matrix4 ApplySocketScaleRule(const Matrix4 &boneModel, SocketScaleRule rule) noexcept;

    // FNV-1a 64-bit deterministic hash helpers.
    uint64_t HashInit() noexcept;
    uint64_t HashBytes(uint64_t h, const void *data, size_t size) noexcept;
    uint64_t HashFloat(uint64_t h, float v) noexcept;
    uint64_t HashU32(uint64_t h, uint32_t v) noexcept;

} // namespace sky::animation
