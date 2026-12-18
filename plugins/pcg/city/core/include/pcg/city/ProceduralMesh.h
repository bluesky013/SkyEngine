//
// Created on 2026/12/16.
//

#pragma once

#include <array>
#include <core/math/PlanarGeometry.h>
#include <core/math/SpatialPath.h>
#include <cstdint>
#include <map>
#include <pcg/city/CityTypes.h>
#include <span>
#include <string>
#include <vector>

namespace sky::pcg::city::v2 {

    // Full PBR-ready vertex layout (matches Aurora LitPbr POSITION/NORMAL/TANGENT/TEXCOORD0).
    struct ProcVertex {
        double pos[3]{0.0, 0.0, 0.0};
        double normal[3]{0.0, 1.0, 0.0};
        double tangent[4]{1.0, 0.0, 0.0, 1.0};
        double uv[2]{0.0, 0.0};
    };

    struct ProcMesh {
        // Material token -> flat triangle list (3 vertices per triangle).
        std::map<std::string, std::vector<ProcVertex>> primitives;

        size_t TriangleCount() const noexcept
        {
            size_t total = 0;
            for (const auto &[mat, verts] : primitives) {
                total += verts.size() / 3;
            }
            return total;
        }
    };

    struct FacadeGridSpec {
        double      floorHeight    = 3.4;
        double      groundHeight   = 4.6;
        double      bayWidth       = 3.2;
        double      windowWidth    = 2.0;
        double      windowHeight   = 2.1;
        double      windowRecess   = 0.22;
        double      mullionWidth   = 0.14;
        double      mullionDepth   = 0.12;
        double      ledgeDepth     = 0.25;
        double      ledgeHeight    = 0.18;
        double      parapetHeight  = 0.9;
        double      parapetWidth   = 0.35;
        bool        addBalconies   = false;
        double      balconyDepth   = 1.1;
        std::string wallMaterial   = "concrete_panel";
        std::string glassMaterial  = "glass_tower";
        std::string trimMaterial   = "steel_facade";
        std::string roofMaterial   = "roof";
    };

    struct BridgeSpec {
        std::vector<path::Point> centerline;
        double                   deckWidth     = 14.0;
        double                   deckThickness = 1.2;
        double                   railingHeight = 1.1;
        double                   railingWidth  = 0.25;
        double                   pierSpacing   = 24.0;
        double                   pierRadius    = 1.1;
        double                   groundY       = -2.0;
        std::string              deckMaterial  = "asphalt";
        std::string              girderMaterial = "concrete_panel";
        std::string              railingMaterial = "steel_facade";
    };

    struct RooftopScatterSpec {
        double      edgeClearance  = 2.2;
        double      densityPer100M2 = 1.4;
        uint32_t    maxUnits       = 16;
        std::string hvacMaterial   = "steel_facade";
        std::string towerMaterial  = "concrete_panel";
    };

    // Computes orthonormal per-triangle tangents with handedness (w = +/-1) for normal mapping.
    void ComputeMeshTangents(ProcMesh &mesh);

    // Converts ProcMesh triangles into a CityCell (position, normal, UV) for GLB/World export.
    void AppendProcMeshToCityCell(const ProcMesh              &mesh,
                                  CityCell                    &cell,
                                  const std::string           &entity,
                                  const std::array<double, 3> &origin = {0.0, 0.0, 0.0});

    // Extrudes an arbitrary simple 2D polygon (convex or concave) from yBottom to yTop.
    bool ExtrudePolygon(const geometry::Ring &ring,
                        double                yBottom,
                        double                yTop,
                        const std::string    &wallMaterial,
                        const std::string    &capMaterial,
                        double                uvScale,
                        ProcMesh             &out);

    // Inward miter-clamped polygon offset (positive distance shrinks inward).
    bool InsetPolygon(const geometry::Ring &ring, double distance, geometry::Ring &out);

    // Rounds sharp polygon vertices into circular bevel arcs.
    bool BevelPolygonCorners(const geometry::Ring &ring, double radius, uint32_t segments, geometry::Ring &out);

    // Sweeps a 2D cross-section profile (x = right, y = up) along a 3D centerline path.
    bool SweepProfileAlongPath(std::span<const path::Point>             centerline,
                               std::span<const std::array<double, 2>>   profile2D,
                               const std::string                       &material,
                               bool                                     closedProfile,
                               double                                   uvScaleU,
                               double                                   uvScaleV,
                               ProcMesh                                &out);

    // Generates architectural facade relief (recessed windows, mullions, spandrel ledges, balconies, parapet).
    bool BuildFacadeGridMesh(const geometry::Ring &footprint,
                             double                yBottom,
                             double                yTop,
                             const FacadeGridSpec &spec,
                             ProcMesh             &out);

    // Generates a complete 3D bridge/viaduct (deck, girder, piers, guardrails) along spec.centerline.
    bool BuildBridgeStructure(const BridgeSpec &spec, ProcMesh &out);

    // Scatters deterministic rooftop mechanical units (HVAC, penthouses, antennas) within roofRing.
    uint32_t ScatterRooftopEquipment(const geometry::Ring     &roofRing,
                                     double                    roofY,
                                     uint64_t                  seed,
                                     const RooftopScatterSpec &spec,
                                     ProcMesh                 &out);

} // namespace sky::pcg::city::v2
