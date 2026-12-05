//
// Created on 2026/11/28.
//

#pragma once

#include <core/shapes/Base.h>
#include <core/tree/Bvh.h>

namespace sky {
    struct RayTriangleHit {
        float   distance = 0;
        Vector2 barycentric;
        bool    frontFace = false;
    };
    // The ray parameter uses the supplied direction length; misses leave hit unchanged.
    bool IntersectRayTriangle(const Ray &, const Triangle &, float minDistance, float maxDistance, RayTriangleHit &hit);

    struct TrianglePrimitive {
        Triangle triangle;
        uint32_t userData = 0;
    };
    template <>
    struct BvhTraits<TrianglePrimitive> {
        static AABB GetBounds(const TrianglePrimitive &value)
        {
            return {Min(value.triangle.v[0], Min(value.triangle.v[1], value.triangle.v[2])),
                    Max(value.triangle.v[0], Max(value.triangle.v[1], value.triangle.v[2]))};
        }
    };
} // namespace sky
