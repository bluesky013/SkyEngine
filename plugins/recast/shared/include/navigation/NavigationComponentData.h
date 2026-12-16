//
// Created on 2026/12/13.
//

#pragma once

#include <core/math/Vector3.h>
#include <navigation/NaviQueryTypes.h>

#include <cstdint>
#include <string>

namespace sky {
    class SerializationContext;
} // namespace sky

namespace sky::ai {

    struct NavObstacleData {
        NaviObstacleShape shape       = NaviObstacleShape::Cylinder;
        float             radius      = 1.0f;
        float             height      = 2.0f;
        Vector3           halfExtents = {1.0f, 1.0f, 1.0f};
        bool              enabled     = true;
    };

    struct NavModifierVolumeData {
        Vector3      halfExtents = {2.0f, 2.0f, 2.0f};
        NaviAreaType area        = NaviAreaType::Blocked;
        bool         enabled     = true;
    };

    struct NavOffMeshLinkData {
        Vector3      startOffset   = {0.f, 0.f, 0.f};
        Vector3      endOffset     = {0.f, 0.f, 4.f};
        float        radius        = 0.5f;
        bool         bidirectional = true;
        NaviAreaType area          = NaviAreaType::Jump;
        bool         enabled       = true;
    };

    struct NavAgentData {
        float   radius           = NaviDefaults::AGENT_RADIUS;
        float   height           = NaviDefaults::AGENT_HEIGHT;
        float   maxSpeed         = 3.5f;
        float   maxAcceleration  = 8.0f;
        float   separationWeight = 2.0f;
        uint8_t avoidanceQuality = 2;
        bool    autoMove         = false;
        Vector3 targetPosition   = VEC3_ZERO;
    };

    bool ValidateNavObstacleData(const NavObstacleData &data, std::string &error);
    bool ValidateNavModifierVolumeData(const NavModifierVolumeData &data, std::string &error);
    bool ValidateNavOffMeshLinkData(const NavOffMeshLinkData &data, std::string &error);
    bool ValidateNavAgentData(const NavAgentData &data, std::string &error);

    void RegisterNavigationSharedMeta(SerializationContext *context);

} // namespace sky::ai
