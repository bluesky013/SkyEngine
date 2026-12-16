//
// Created on 2026/12/13.
//

#include <navigation/NavigationComponentData.h>

#include <framework/serialization/Any.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <navigation/NaviMeshTypes.h>

#include <cmath>
#include <string_view>

namespace sky::ai {
    namespace {
        bool IsFiniteVec3(const Vector3 &v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }
    } // namespace

    bool ValidateNavObstacleData(const NavObstacleData &data, std::string &error)
    {
        if (static_cast<uint8_t>(data.shape) >= static_cast<uint8_t>(NaviObstacleShape::END)) {
            error = "Invalid navigation obstacle shape";
            return false;
        }
        if (data.shape == NaviObstacleShape::Cylinder) {
            if (!std::isfinite(data.radius) || data.radius <= 0.f || data.radius > 1000.f || !std::isfinite(data.height) || data.height <= 0.f ||
                data.height > 1000.f) {
                error = "Invalid cylinder obstacle radius or height";
                return false;
            }
        } else {
            if (!IsFiniteVec3(data.halfExtents) || data.halfExtents.x <= 0.f || data.halfExtents.y <= 0.f || data.halfExtents.z <= 0.f ||
                data.halfExtents.x > 1000.f || data.halfExtents.y > 1000.f || data.halfExtents.z > 1000.f) {
                error = "Invalid box obstacle halfExtents";
                return false;
            }
        }
        error.clear();
        return true;
    }

    bool ValidateNavModifierVolumeData(const NavModifierVolumeData &data, std::string &error)
    {
        if (!IsValidNaviArea(data.area)) {
            error = "Invalid navigation modifier area";
            return false;
        }
        if (!IsFiniteVec3(data.halfExtents) || data.halfExtents.x <= 0.f || data.halfExtents.y <= 0.f || data.halfExtents.z <= 0.f ||
            data.halfExtents.x > 10000.f || data.halfExtents.y > 10000.f || data.halfExtents.z > 10000.f) {
            error = "Invalid navigation modifier volume halfExtents";
            return false;
        }
        error.clear();
        return true;
    }

    bool ValidateNavOffMeshLinkData(const NavOffMeshLinkData &data, std::string &error)
    {
        if (!IsValidNaviArea(data.area) || data.area == NaviAreaType::Blocked) {
            error = "Invalid off-mesh link area";
            return false;
        }
        if (!IsFiniteVec3(data.startOffset) || !IsFiniteVec3(data.endOffset) || !std::isfinite(data.radius) || data.radius <= 0.f ||
            data.radius > 100.f) {
            error = "Invalid off-mesh link offsets or radius";
            return false;
        }
        error.clear();
        return true;
    }

    bool ValidateNavAgentData(const NavAgentData &data, std::string &error)
    {
        if (!std::isfinite(data.radius) || data.radius <= 0.f || data.radius > 50.f || !std::isfinite(data.height) || data.height <= 0.f ||
            data.height > 50.f || !std::isfinite(data.maxSpeed) || data.maxSpeed < 0.f || data.maxSpeed > 500.f ||
            !std::isfinite(data.maxAcceleration) || data.maxAcceleration < 0.f || data.maxAcceleration > 500.f ||
            !std::isfinite(data.separationWeight) || data.separationWeight < 0.f || data.separationWeight > 100.f || data.avoidanceQuality > 3 ||
            !IsFiniteVec3(data.targetPosition)) {
            error = "Invalid navigation agent parameters";
            return false;
        }
        error.clear();
        return true;
    }

    void RegisterNavigationSharedMeta(SerializationContext *context)
    {
        constexpr auto label   = static_cast<uint32_t>(CommonPropertyKey::LABEL);
        constexpr auto tooltip = static_cast<uint32_t>(CommonPropertyKey::TOOLTIP);
        constexpr auto order   = static_cast<uint32_t>(CommonPropertyKey::ORDER);
        constexpr auto minKey  = static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN);
        constexpr auto maxKey  = static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX);
        constexpr auto stepKey = static_cast<uint32_t>(CommonPropertyKey::RANGE_STEP);

        context->Register<NaviAreaType>("NaviAreaType")
            .EnumRange(NaviAreaType::Ground, NaviAreaType::END)
            .Enum(NaviAreaType::Ground, "Ground")
            .Enum(NaviAreaType::Water, "Water")
            .Enum(NaviAreaType::Road, "Road")
            .Enum(NaviAreaType::Door, "Door")
            .Enum(NaviAreaType::Grass, "Grass")
            .Enum(NaviAreaType::Jump, "Jump")
            .Enum(NaviAreaType::Blocked, "Blocked");

        context->Register<NaviObstacleShape>("NaviObstacleShape")
            .EnumRange(NaviObstacleShape::Cylinder, NaviObstacleShape::END)
            .Enum(NaviObstacleShape::Cylinder, "Cylinder")
            .Enum(NaviObstacleShape::Box, "Box");

        context->Register<NaviMeshExportMode>("NaviMeshExportMode")
            .EnumRange(NaviMeshExportMode::Tiled, NaviMeshExportMode::END)
            .Enum(NaviMeshExportMode::Tiled, "Tiled")
            .Enum(NaviMeshExportMode::Full, "Full");

        context->Register<NavObstacleData>("NavObstacleData")
            .Member<&NavObstacleData::shape>("shape")
            .Property(label, Any(std::string_view("Shape")))
            .Property(order, Any(0))
            .Member<&NavObstacleData::radius>("radius")
            .Property(label, Any(std::string_view("Radius (m)")))
            .Property(minKey, Any(0.05f))
            .Property(maxKey, Any(100.f))
            .Property(stepKey, Any(0.1f))
            .Property(order, Any(1))
            .Member<&NavObstacleData::height>("height")
            .Property(label, Any(std::string_view("Height (m)")))
            .Property(minKey, Any(0.1f))
            .Property(maxKey, Any(100.f))
            .Property(stepKey, Any(0.1f))
            .Property(order, Any(2))
            .Member<&NavObstacleData::halfExtents>("halfExtents")
            .Property(label, Any(std::string_view("Box Half Extents")))
            .Property(order, Any(3))
            .Member<&NavObstacleData::enabled>("enabled")
            .Property(label, Any(std::string_view("Enabled")))
            .Property(order, Any(4));

        context->Register<NavModifierVolumeData>("NavModifierVolumeData")
            .Member<&NavModifierVolumeData::halfExtents>("halfExtents")
            .Property(label, Any(std::string_view("Volume Half Extents")))
            .Property(order, Any(0))
            .Member<&NavModifierVolumeData::area>("area")
            .Property(label, Any(std::string_view("Area Type")))
            .Property(tooltip, Any(std::string_view("Surface area override applied to voxels inside this volume")))
            .Property(order, Any(1))
            .Member<&NavModifierVolumeData::enabled>("enabled")
            .Property(label, Any(std::string_view("Enabled")))
            .Property(order, Any(2));

        context->Register<NavOffMeshLinkData>("NavOffMeshLinkData")
            .Member<&NavOffMeshLinkData::startOffset>("startOffset")
            .Property(label, Any(std::string_view("Start Offset")))
            .Property(order, Any(0))
            .Member<&NavOffMeshLinkData::endOffset>("endOffset")
            .Property(label, Any(std::string_view("End Offset")))
            .Property(order, Any(1))
            .Member<&NavOffMeshLinkData::radius>("radius")
            .Property(label, Any(std::string_view("Link Radius (m)")))
            .Property(minKey, Any(0.1f))
            .Property(maxKey, Any(20.f))
            .Property(stepKey, Any(0.1f))
            .Property(order, Any(2))
            .Member<&NavOffMeshLinkData::bidirectional>("bidirectional")
            .Property(label, Any(std::string_view("Bidirectional")))
            .Property(order, Any(3))
            .Member<&NavOffMeshLinkData::area>("area")
            .Property(label, Any(std::string_view("Area Type")))
            .Property(order, Any(4))
            .Member<&NavOffMeshLinkData::enabled>("enabled")
            .Property(label, Any(std::string_view("Enabled")))
            .Property(order, Any(5));

        context->Register<NavAgentData>("NavAgentData")
            .Member<&NavAgentData::radius>("radius")
            .Property(label, Any(std::string_view("Agent Radius (m)")))
            .Property(minKey, Any(0.1f))
            .Property(maxKey, Any(10.f))
            .Property(stepKey, Any(0.05f))
            .Property(order, Any(0))
            .Member<&NavAgentData::height>("height")
            .Property(label, Any(std::string_view("Agent Height (m)")))
            .Property(minKey, Any(0.2f))
            .Property(maxKey, Any(10.f))
            .Property(stepKey, Any(0.1f))
            .Property(order, Any(1))
            .Member<&NavAgentData::maxSpeed>("maxSpeed")
            .Property(label, Any(std::string_view("Max Speed (m/s)")))
            .Property(minKey, Any(0.f))
            .Property(maxKey, Any(100.f))
            .Property(stepKey, Any(0.5f))
            .Property(order, Any(2))
            .Member<&NavAgentData::maxAcceleration>("maxAcceleration")
            .Property(label, Any(std::string_view("Max Acceleration (m/s2)")))
            .Property(minKey, Any(0.f))
            .Property(maxKey, Any(100.f))
            .Property(stepKey, Any(0.5f))
            .Property(order, Any(3))
            .Member<&NavAgentData::separationWeight>("separationWeight")
            .Property(label, Any(std::string_view("Separation Weight")))
            .Property(minKey, Any(0.f))
            .Property(maxKey, Any(20.f))
            .Property(stepKey, Any(0.25f))
            .Property(order, Any(4))
            .Member<&NavAgentData::avoidanceQuality>("avoidanceQuality")
            .Property(label, Any(std::string_view("Avoidance Quality (0-3)")))
            .Property(minKey, Any(uint8_t{0}))
            .Property(maxKey, Any(uint8_t{3}))
            .Property(stepKey, Any(uint8_t{1}))
            .Property(order, Any(5))
            .Member<&NavAgentData::autoMove>("autoMove")
            .Property(label, Any(std::string_view("Auto Move To Target")))
            .Property(order, Any(6))
            .Member<&NavAgentData::targetPosition>("targetPosition")
            .Property(label, Any(std::string_view("Target Position")))
            .Property(order, Any(7));
    }
} // namespace sky::ai
