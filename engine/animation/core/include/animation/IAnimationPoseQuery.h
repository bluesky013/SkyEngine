#pragma once

#include <animation/core/AnimationStatus.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Matrix4.h>
#include <core/math/Transform.h>
#include <core/name/Name.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sky {

    class World;

    struct AnimationSocketTransformResult {
        AnimationStatus status;
        Matrix4         modelMatrix = Matrix4::Identity();
        Matrix4         worldMatrix = Matrix4::Identity();
        uint64_t        poseRevision = 0;
        bool            fromReferencePose = false;
    };

    struct AnimationSocketSummary {
        std::string     name;
        std::string     boneName;
        Transform       localOffset;
        SocketScaleRule scaleRule = SocketScaleRule::InheritBone;
        bool            dynamic   = false;
    };

    // Renderer-neutral bone and socket query interface consumed by Audio, Particle, Physics, Gameplay, and MCP.
    class IAnimationPoseQuery {
    public:
        virtual ~IAnimationPoseQuery() = default;

        virtual AnimationSocketTransformResult QueryBoneTransform(const World *world, const Uuid &actor, const Name &boneName) const = 0;
        virtual AnimationSocketTransformResult QuerySocketTransform(const World *world, const Uuid &actor, const Name &socketName) const = 0;
        virtual std::vector<std::string>       ListBones(const World *world, const Uuid &actor) const = 0;
        virtual std::vector<AnimationSocketSummary> ListSockets(const World *world, const Uuid &actor) const = 0;

        // Register or remove an instance-local dynamic socket at runtime without mutating Skeleton assets.
        virtual AnimationStatus AddDynamicSocket(const World     *world,
                                                 const Uuid      &actor,
                                                 const Name      &socketName,
                                                 const Name      &boneName,
                                                 const Transform &localOffset,
                                                 SocketScaleRule  scaleRule = SocketScaleRule::InheritBone) = 0;
        virtual AnimationStatus RemoveDynamicSocket(const World *world, const Uuid &actor, const Name &socketName) = 0;
    };

} // namespace sky
