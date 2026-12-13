//
// Created on 2026/11/28.
//

#include <core/shapes/RayQuery.h>

#include <cmath>
#include <limits>

namespace sky {
    bool IntersectRayTriangle(const Ray &ray, const Triangle &triangle, float minDistance, float maxDistance, RayTriangleHit &hit)
    {
        if (!std::isfinite(minDistance) || !std::isfinite(maxDistance) || minDistance < 0 || maxDistance < minDistance)
            return false;
        for (const auto &v : {ray.origin, ray.dir, triangle.v[0], triangle.v[1], triangle.v[2]})
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                return false;
        const auto   a           = triangle.v[1] - triangle.v[0];
        const auto   b           = triangle.v[2] - triangle.v[0];
        const auto   p           = ray.dir.Cross(b);
        const double determinant = double(a.x) * p.x + double(a.y) * p.y + double(a.z) * p.z;
        const double magnitude   = std::abs(double(a.x) * p.x) + std::abs(double(a.y) * p.y) + std::abs(double(a.z) * p.z);
        if (!std::isfinite(determinant) || std::abs(determinant) <= 4 * std::numeric_limits<float>::epsilon() * magnitude)
            return false;
        const auto   delta = ray.origin - triangle.v[0];
        const double u     = (double(delta.x) * p.x + double(delta.y) * p.y + double(delta.z) * p.z) / determinant;
        if (u < 0 || u > 1)
            return false;
        const auto   q        = delta.Cross(a);
        const double v        = (double(ray.dir.x) * q.x + double(ray.dir.y) * q.y + double(ray.dir.z) * q.z) / determinant;
        const double distance = (double(b.x) * q.x + double(b.y) * q.y + double(b.z) * q.z) / determinant;
        if (!std::isfinite(u) || !std::isfinite(v) || !std::isfinite(distance) || v < 0 || u + v > 1 || distance < minDistance ||
            distance > maxDistance)
            return false;
        hit = {static_cast<float>(distance), {static_cast<float>(u), static_cast<float>(v)}, determinant > 0};
        return true;
    }
} // namespace sky
