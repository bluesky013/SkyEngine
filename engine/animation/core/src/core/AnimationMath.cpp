#include <animation/core/AnimationMath.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace sky::animation {

    namespace {
        inline float ClampUnit(float v) noexcept
        {
            return std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 0.f;
        }
    } // namespace

    AnimFrameTime ConvertTimeToFrame(float timeSeconds, float frameRate) noexcept
    {
        if (!std::isfinite(timeSeconds) || !std::isfinite(frameRate) || frameRate <= 0.f || timeSeconds <= 0.f) {
            return {0, 0.f};
        }
        const double scaled  = static_cast<double>(timeSeconds) * static_cast<double>(frameRate);
        const double maxKey  = static_cast<double>(std::numeric_limits<AnimTimeKey>::max());
        const double clamped = std::min(scaled, maxKey);
        const auto   frame   = static_cast<AnimTimeKey>(std::floor(clamped));
        const float  sub     = std::clamp(static_cast<float>(clamped - static_cast<double>(frame)), 0.f, 1.f);
        return {frame, sub};
    }

    Quaternion AlignHemisphere(const Quaternion &q, const Quaternion &reference) noexcept
    {
        if (q.Dot(reference) < 0.f) {
            return Quaternion{-q.w, -q.x, -q.y, -q.z};
        }
        return q;
    }

    Quaternion SlerpShortest(const Quaternion &a, const Quaternion &b, float alpha) noexcept
    {
        Quaternion qa = a;
        Quaternion qb = b;
        qa.Normalize();
        qb.Normalize();

        float dot = qa.Dot(qb);
        if (dot < 0.f) {
            qb  = Quaternion{-qb.w, -qb.x, -qb.y, -qb.z};
            dot = -dot;
        }
        const float t = ClampUnit(alpha);
        if (dot > 0.9995f) {
            Quaternion res{
                qa.w + (qb.w - qa.w) * t,
                qa.x + (qb.x - qa.x) * t,
                qa.y + (qb.y - qa.y) * t,
                qa.z + (qb.z - qa.z) * t,
            };
            res.Normalize();
            return res;
        }

        const float clampedDot = std::clamp(dot, -1.f, 1.f);
        const float theta      = std::acos(clampedDot);
        const float sinTheta   = std::sin(theta);
        if (std::abs(sinTheta) < 1e-6f) {
            return qa;
        }
        const float w0 = std::sin((1.f - t) * theta) / sinTheta;
        const float w1 = std::sin(t * theta) / sinTheta;
        Quaternion  res{
            qa.w * w0 + qb.w * w1,
            qa.x * w0 + qb.x * w1,
            qa.y * w0 + qb.y * w1,
            qa.z * w0 + qb.z * w1,
        };
        res.Normalize();
        return res;
    }

    Quaternion NLerpShortest(const Quaternion &a, const Quaternion &b, float alpha) noexcept
    {
        const float t         = ClampUnit(alpha);
        const float sign      = (a.Dot(b) < 0.f) ? -1.f : 1.f;
        const float oneMinusT = 1.f - t;
        const float wb        = sign * t;
        Quaternion  res{
            a.w * oneMinusT + b.w * wb,
            a.x * oneMinusT + b.x * wb,
            a.y * oneMinusT + b.y * wb,
            a.z * oneMinusT + b.z * wb,
        };
        const float lenSq = res.w * res.w + res.x * res.x + res.y * res.y + res.z * res.z;
        if (lenSq > 1e-12f) {
            const float invLen = 1.f / std::sqrt(lenSq);
            res.w *= invLen;
            res.x *= invLen;
            res.y *= invLen;
            res.z *= invLen;
            return res;
        }
        res = a;
        res.Normalize();
        return res;
    }

    float CubicHermiteFloat(float p0, float m0, float p1, float m1, float t, float dt) noexcept
    {
        const float u  = ClampUnit(t);
        const float u2 = u * u;
        const float u3 = u2 * u;
        const float h00 = 2.f * u3 - 3.f * u2 + 1.f;
        const float h10 = u3 - 2.f * u2 + u;
        const float h01 = -2.f * u3 + 3.f * u2;
        const float h11 = u3 - u2;
        return h00 * p0 + h10 * dt * m0 + h01 * p1 + h11 * dt * m1;
    }

    Vector3 CubicHermiteVec3(const Vector3 &p0, const Vector3 &m0, const Vector3 &p1, const Vector3 &m1, float t, float dt) noexcept
    {
        return Vector3{
            CubicHermiteFloat(p0.x, m0.x, p1.x, m1.x, t, dt),
            CubicHermiteFloat(p0.y, m0.y, p1.y, m1.y, t, dt),
            CubicHermiteFloat(p0.z, m0.z, p1.z, m1.z, t, dt),
        };
    }

    float EvaluateEaseCurve(float alpha, uint8_t curveKind) noexcept
    {
        const float t = ClampUnit(alpha);
        switch (curveKind) {
        case 1: // SmoothStep
            return t * t * (3.f - 2.f * t);
        case 2: // CubicEaseInOut
            return t < 0.5f ? 4.f * t * t * t : 1.f - std::pow(-2.f * t + 2.f, 3.f) * 0.5f;
        default: // Linear
            return t;
        }
    }

    Quaternion QuatFromTo(const Vector3 &from, const Vector3 &to) noexcept
    {
        Vector3 u = from;
        Vector3 v = to;
        const float lenU = u.Length();
        const float lenV = v.Length();
        if (lenU < 1e-6f || lenV < 1e-6f) {
            return Quaternion{1.f, 0.f, 0.f, 0.f};
        }
        u /= lenU;
        v /= lenV;

        const float dot = std::clamp(u.Dot(v), -1.f, 1.f);
        if (dot > 0.99999f) {
            return Quaternion{1.f, 0.f, 0.f, 0.f};
        }
        if (dot < -0.99999f) {
            Vector3 ortho = std::abs(u.x) < 0.9f ? Vector3{1.f, 0.f, 0.f} : Vector3{0.f, 1.f, 0.f};
            Vector3 axis  = u.Cross(ortho);
            axis.Normalize();
            return Quaternion{0.f, axis.x, axis.y, axis.z};
        }
        const Vector3 c = u.Cross(v);
        Quaternion    q{1.f + dot, c.x, c.y, c.z};
        q.Normalize();
        return q;
    }

    bool DecomposeModelMatrix(const Matrix4 &mat, Transform &out) noexcept
    {
        for (int i = 0; i < 16; ++i) {
            if (!std::isfinite(mat.v[i])) {
                return false;
            }
        }
        Transform tmp;
        tmp.translation = Vector3{mat[3][0], mat[3][1], mat[3][2]};
        Vector3 c0{mat[0][0], mat[0][1], mat[0][2]};
        Vector3 c1{mat[1][0], mat[1][1], mat[1][2]};
        Vector3 c2{mat[2][0], mat[2][1], mat[2][2]};

        float sx = c0.Length();
        float sy = c1.Length();
        float sz = c2.Length();
        if (sx < 1e-6f || sy < 1e-6f || sz < 1e-6f) {
            return false;
        }
        Vector3 r0 = c0 / sx;
        Vector3 r1 = c1 / sy;
        Vector3 r2 = c2 / sz;
        if (r0.Cross(r1).Dot(r2) < 0.f) {
            sx = -sx;
            r0 = -r0;
        }
        tmp.scale = Vector3{sx, sy, sz};

        // Rotation matrix R has columns r0, r1, r2 -> m[col][row].
        const float trace = r0.x + r1.y + r2.z;
        Quaternion  q;
        if (trace > 0.f) {
            const float s = std::sqrt(trace + 1.f) * 2.f;
            q.w           = 0.25f * s;
            q.x           = (r1.z - r2.y) / s;
            q.y           = (r2.x - r0.z) / s;
            q.z           = (r0.y - r1.x) / s;
        } else if (r0.x > r1.y && r0.x > r2.z) {
            const float s = std::sqrt(std::max(1e-8f, 1.f + r0.x - r1.y - r2.z)) * 2.f;
            q.w           = (r1.z - r2.y) / s;
            q.x           = 0.25f * s;
            q.y           = (r1.x + r0.y) / s;
            q.z           = (r2.x + r0.z) / s;
        } else if (r1.y > r2.z) {
            const float s = std::sqrt(std::max(1e-8f, 1.f + r1.y - r0.x - r2.z)) * 2.f;
            q.w           = (r2.x - r0.z) / s;
            q.x           = (r1.x + r0.y) / s;
            q.y           = 0.25f * s;
            q.z           = (r2.y + r1.z) / s;
        } else {
            const float s = std::sqrt(std::max(1e-8f, 1.f + r2.z - r0.x - r1.y)) * 2.f;
            q.w           = (r0.y - r1.x) / s;
            q.x           = (r2.x + r0.z) / s;
            q.y           = (r2.y + r1.z) / s;
            q.z           = 0.25f * s;
        }
        q.Normalize();
        tmp.rotation = q;
        out          = tmp;
        return true;
    }

    Transform BlendTransformOverride(const Transform &dst, const Transform &src, float weight) noexcept
    {
        const float w = ClampUnit(weight);
        if (w <= ANIM_BLEND_WEIGHT_THRESHOLD) {
            return dst;
        }
        if (w >= ANIM_INV_BLEND_WEIGHT_THRESHOLD) {
            Transform out = src;
            out.rotation.Normalize();
            return out;
        }
        Transform out;
        out.translation = dst.translation + (src.translation - dst.translation) * w;
        out.scale       = dst.scale + (src.scale - dst.scale) * w;
        out.rotation    = NLerpShortest(dst.rotation, src.rotation, w);
        return out;
    }

    Transform BlendTransformAdditiveLocal(const Transform &dst, const Transform &delta, float weight) noexcept
    {
        const float w = ClampUnit(weight);
        if (w <= ANIM_BLEND_WEIGHT_THRESHOLD) {
            return dst;
        }
        Transform out;
        out.translation = dst.translation + delta.translation * w;
        out.scale       = dst.scale + delta.scale * w;
        const Quaternion scaledRot = NLerpShortest(Quaternion{1.f, 0.f, 0.f, 0.f}, delta.rotation, w);
        out.rotation               = dst.rotation * scaledRot;
        out.rotation.Normalize();
        return out;
    }

    Transform MakeAdditiveDeltaLocal(const Transform &pose, const Transform &refPose) noexcept
    {
        Transform delta;
        delta.translation = pose.translation - refPose.translation;
        delta.scale       = pose.scale - refPose.scale;
        Quaternion refInv = refPose.rotation;
        refInv.Normalize();
        delta.rotation = refInv.Conjugate() * pose.rotation;
        delta.rotation.Normalize();
        return delta;
    }

    Matrix4 ApplySocketScaleRule(const Matrix4 &boneModel, SocketScaleRule rule) noexcept
    {
        if (rule == SocketScaleRule::InheritBone) {
            return boneModel;
        }
        Transform decomposed;
        if (!DecomposeModelMatrix(boneModel, decomposed)) {
            return boneModel;
        }
        decomposed.scale = VEC3_ONE;
        return decomposed.ToMatrix();
    }

    uint64_t HashInit() noexcept
    {
        return 14695981039346656037ull;
    }

    uint64_t HashBytes(uint64_t h, const void *data, size_t size) noexcept
    {
        const auto *bytes = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < size; ++i) {
            h ^= static_cast<uint64_t>(bytes[i]);
            h *= 1099511628211ull;
        }
        return h;
    }

    uint64_t HashFloat(uint64_t h, float v) noexcept
    {
        const float canonical = (v == 0.f) ? 0.f : v;
        uint32_t    bits      = 0;
        std::memcpy(&bits, &canonical, sizeof(bits));
        return HashBytes(h, &bits, sizeof(bits));
    }

    uint64_t HashU32(uint64_t h, uint32_t v) noexcept
    {
        return HashBytes(h, &v, sizeof(v));
    }

} // namespace sky::animation
