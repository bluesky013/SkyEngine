#pragma once

#include <animation/assets/AnimationComponentData.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Matrix4.h>
#include <core/util/Uuid.h>
#include <framework/world/TransformComponent.h>

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky {
    class Actor;
    class IAnimationPoseQuery;
    class Skeleton;
    class World;
}

namespace sky::animation {

    class SocketAttachmentComponent;

    struct AttachmentTargetPoseView {
        const Skeleton             *skeleton               = nullptr;
        const std::vector<Matrix4> *models                 = nullptr;
        uint64_t                    skeletonLayout         = 0;
        uint64_t                    skeletonSocketRevision = 0;
        uint64_t                    dynamicSocketVersion   = 0;
        bool                        hasDynamicSockets      = false;
    };

    // Topological socket/bone attachment solver with persistent scratch, cached bone/socket indices,
    // and per-wave batched PreparedTransformUpdates commits.
    class SocketAttachmentResolver {
    public:
        using TargetPoseLookupFn = std::function<bool(const Uuid &targetActor, AttachmentTargetPoseView &out)>;

        uint32_t Resolve(World                     &world,
                         std::span<Actor *const>    attachedActors,
                         const TargetPoseLookupFn  &lookupPose,
                         const IAnimationPoseQuery &fallbackQuery);

        void Reset();

    private:
        struct Entry {
            Actor                     *actor              = nullptr;
            SocketAttachmentComponent *attachment         = nullptr;
            TransformComponent        *transform          = nullptr;
            Actor                     *target             = nullptr;
            bool                       isParentedToTarget = false;
        };

        struct CachedBinding {
            Uuid                 targetActor;
            AttachmentTargetKind targetKind             = AttachmentTargetKind::Socket;
            std::string          targetName;
            uint64_t             skeletonLayout         = 0;
            uint64_t             skeletonSocketRevision = 0;
            uint64_t             dynamicSocketVersion   = 0;
            BoneIndex            boneIndex              = INVALID_BONE_ID;
            uint32_t             socketIndex            = UINT32_MAX;
            uint64_t             seenStamp              = 0;
        };

        std::vector<Entry>                         entries;
        std::unordered_map<Uuid, size_t>           actorToEntry;
        std::vector<uint32_t>                      inDegree;
        std::vector<std::vector<size_t>>           dependents;
        std::vector<size_t>                        currentWave;
        std::vector<size_t>                        nextWave;
        std::vector<TransformUpdate>               waveUpdates;
        std::vector<size_t>                        waveEntryIndices;
        std::vector<Matrix4>                       refFallback;
        std::unordered_map<Uuid, CachedBinding>    bindingCache;
        uint64_t                                   cacheStamp = 0;
    };

} // namespace sky::animation
