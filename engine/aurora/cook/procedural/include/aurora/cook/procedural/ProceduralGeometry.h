//
// Pure-math procedural 3D modeling kernel built on top of GeometryStreams (Core-only deps).
//

#pragma once

#include <core/math/GeometryGenerator.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>

#include <cstdint>
#include <vector>

namespace sky::aurora::cook {

    // Axis selector for modifiers (exclusive END sentinel).
    enum class GeometryAxis : uint8_t {
        X = 0,
        Y = 1,
        Z = 2,
        END
    };

    constexpr bool IsValidGeometryAxis(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(GeometryAxis::END);
    }

    // Layer 1: Parametric primitives beyond GeometryGenerator.h.
    GeometryStreams GenerateBox(const Vector3 &size, uint32_t segX = 1, uint32_t segY = 1, uint32_t segZ = 1);
    GeometryStreams GenerateTorus(float majorRadius, float minorRadius, uint32_t majorSegments = 24, uint32_t minorSegments = 12);
    GeometryStreams GenerateStairs(float width, float height, float depth, uint32_t stepCount);
    GeometryStreams GenerateArch(float width, float height, float depth, float thickness, uint32_t segments = 12);

    // Layer 2: 2D profile to 3D modeling operators.
    GeometryStreams GenerateExtrude(const std::vector<Vector2> &polygon, float height, bool capTop = true, bool capBottom = true);
    GeometryStreams GenerateLathe(const std::vector<Vector2> &profile, uint32_t segments = 24);
    GeometryStreams GenerateSweep(const std::vector<Vector2> &profile,
                                  const std::vector<Vector3> &path,
                                  const std::vector<float>   &scales        = {},
                                  bool                        closedProfile = true,
                                  bool                        capEnds       = true);

    // Layer 4: Raw mesh assembly with automatic missing-attribute synthesis.
    GeometryStreams BuildRawMesh(std::vector<Vector3>  positions,
                                 std::vector<uint32_t> indices,
                                 std::vector<Vector3>  normals       = {},
                                 std::vector<Vector2>  uvs           = {},
                                 bool                  smoothNormals = false);

    // Layer 3: Mesh utilities, transforms, symmetry, and spatial modifiers.
    void AppendGeometry(GeometryStreams &dst, const GeometryStreams &src);
    void TransformGeometry(GeometryStreams &streams, const Matrix4 &matrix);
    void GenerateBoxUVs(GeometryStreams &streams, float tileScale = 1.0f);
    void ComputeNormalsAndTangents(GeometryStreams &streams, bool smooth = false);
    bool ComputeGeometryBounds(const GeometryStreams &streams, Vector3 &outMin, Vector3 &outMax);

    GeometryStreams MirrorGeometry(const GeometryStreams &src,
                                   bool                   mirrorX,
                                   bool                   mirrorY,
                                   bool                   mirrorZ,
                                   bool                   keepOriginal = true);

    void ApplyTaperModifier(GeometryStreams &streams, float factor, GeometryAxis axis = GeometryAxis::Y);
    void ApplyTwistModifier(GeometryStreams &streams, float angleRadians, GeometryAxis axis = GeometryAxis::Y);
    void ApplyBendModifier(GeometryStreams &streams, float angleRadians, GeometryAxis axis = GeometryAxis::Y);
    void ApplyNoiseDisplaceModifier(GeometryStreams &streams, float amplitude, float frequency, uint32_t seed = 1337u);

} // namespace sky::aurora::cook
