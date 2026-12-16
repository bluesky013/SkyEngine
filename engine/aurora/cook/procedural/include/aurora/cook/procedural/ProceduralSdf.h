//
// Core-only Signed Distance Field (SDF) organic sculpting kernel (Surface Nets + Taubin smoothing).
//

#pragma once

#include <aurora/cook/procedural/ProceduralGeometry.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sky::aurora::cook {

    inline constexpr uint32_t kMaxSdfPrimitives = 512u;
    inline constexpr uint32_t kMaxSdfDetails    = 32u;

    // SDF primitive shape types (exclusive END sentinel).
    enum class SdfPrimitiveKind : uint8_t {
        SPHERE = 0,
        ELLIPSOID,
        CAPSULE,
        ROUND_CONE,
        BOX,
        TORUS,
        END
    };

    // SDF boolean / material painting operators (exclusive END sentinel).
    enum class SdfBooleanOp : uint8_t {
        UNION = 0,
        SMOOTH_UNION,
        SUBTRACT,
        SMOOTH_SUBTRACT,
        INTERSECT,
        SMOOTH_INTERSECT,
        PAINT,
        END
    };

    // Post-extraction analytical surface relief detail modes (exclusive END sentinel).
    enum class SdfDetailKind : uint8_t {
        FBM = 0,
        FUR,
        RIDGED,
        END
    };

    constexpr bool IsValidSdfPrimitiveKind(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(SdfPrimitiveKind::END);
    }

    constexpr bool IsValidSdfBooleanOp(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(SdfBooleanOp::END);
    }

    constexpr bool IsValidSdfDetailKind(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(SdfDetailKind::END);
    }

    struct SdfPrimitive {
        SdfPrimitiveKind kind           = SdfPrimitiveKind::SPHERE;
        SdfBooleanOp     op             = SdfBooleanOp::SMOOTH_UNION;
        Vector3          center         = VEC3_ZERO;
        Vector3          rotationDeg    = VEC3_ZERO;
        Vector3          radii          = {0.5f, 0.5f, 0.5f};
        Vector3          pointA         = VEC3_ZERO;
        Vector3          pointB         = {0.0f, 1.0f, 0.0f};
        float            radiusA        = 0.2f;
        float            radiusB        = 0.2f;
        float            roundness      = 0.0f;
        float            smoothness     = 0.04f;
        bool             mirrorX        = false;
        uint32_t         materialSlot   = 0;
        bool             assignMaterial = true;
    };

    struct SdfDetailLayer {
        SdfDetailKind kind           = SdfDetailKind::FBM;
        float         amplitude      = 0.005f;
        float         frequency      = 24.0f;
        uint32_t      octaves        = 3;
        uint32_t      seed           = 1337u;
        Vector3       flowDirection  = {0.0f, -1.0f, 0.0f};
        float         flowStretch    = 4.5f;
        bool          filterMaterial = false;
        uint32_t      materialSlot   = 0;
        bool          useRegion      = false;
        Vector3       regionCenter   = VEC3_ZERO;
        float         regionRadius   = 1.0f;
        float         regionFalloff  = 0.1f;
    };

    struct SdfSculptDesc {
        std::vector<SdfPrimitive>   primitives;
        std::vector<SdfDetailLayer> details;
        Vector3                     boundsMin        = VEC3_ZERO;
        Vector3                     boundsMax        = VEC3_ZERO;
        bool                        autoBounds       = true;
        uint32_t                    resolution       = 96;
        uint32_t                    smoothIterations = 6;
        bool                        projectToSurface = true;
        uint64_t                    maxVertices      = 250000;
        uint64_t                    maxTriangles     = 240000;
    };

    struct SdfSculptPart {
        uint32_t        materialSlot = 0;
        GeometryStreams streams;
    };

    // Evaluates an SDF clay sculpt into watertight, outward-wound multi-material mesh parts.
    bool GenerateSdfSculpt(const SdfSculptDesc &desc, std::vector<SdfSculptPart> &outParts, std::string &outError);

} // namespace sky::aurora::cook
