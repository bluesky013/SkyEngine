#pragma once

#include <animation/core/AnimationPose.h>
#include <animation/core/AnimationStatus.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Transform.h>
#include <core/name/Name.h>
#include <core/template/ReferenceObject.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky {

    struct BoneData {
        Name      name;
        BoneIndex parentIndex = INVALID_BONE_ID;
    };

    // Named attachment point relative to a bone. Socket edits bump socketRevision
    // without changing boneTopologySignature (preserving Skin/Clip compatibility).
    struct SocketData {
        Name            name;
        Name            boneName;
        Transform       localOffset;
        SocketScaleRule scaleRule = SocketScaleRule::InheritBone;
    };

    enum class HumanoidBoneSlot : uint8_t {
        Hips = 0,
        Spine,
        Chest,
        Neck,
        Head,
        LeftShoulder,
        LeftUpperArm,
        LeftLowerArm,
        LeftHand,
        RightShoulder,
        RightUpperArm,
        RightLowerArm,
        RightHand,
        LeftUpperLeg,
        LeftLowerLeg,
        LeftFoot,
        LeftToes,
        RightUpperLeg,
        RightLowerLeg,
        RightFoot,
        RightToes,
        END
    };

    constexpr bool IsValidHumanoidBoneSlot(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(HumanoidBoneSlot::END);
    }

    const char *HumanoidBoneSlotToString(HumanoidBoneSlot slot) noexcept;
    bool        ParseHumanoidBoneSlot(std::string_view text, HumanoidBoneSlot &out) noexcept;

    struct HumanoidBoneMapping {
        HumanoidBoneSlot slot = HumanoidBoneSlot::Hips;
        Name             boneName;
    };

    struct SkeletonData {
        std::vector<BoneData>            boneData;
        std::vector<Transform>           refPos;
        std::vector<SocketData>          sockets;
        std::vector<HumanoidBoneMapping> humanoidMap;
    };

    class Skeleton;
    using SkeletonPtr = CounterPtr<Skeleton>;

    struct Bone {
        Name                   name;
        BoneIndex              index  = 0;
        BoneIndex              parent = INVALID_BONE_ID;
        std::vector<BoneIndex> children;
    };

    struct ResolvedSocket {
        Name            name;
        BoneIndex       boneIndex = INVALID_BONE_ID;
        Transform       localOffset;
        SocketScaleRule scaleRule = SocketScaleRule::InheritBone;
    };

    class Skeleton : public RefObject {
    public:
        Skeleton();
        ~Skeleton() override = default;

        static AnimationStatus Validate(const SkeletonData &data);
        static SkeletonPtr     BuildSkeleton(const SkeletonData &data, AnimationStatus *status = nullptr);

        FORCEINLINE const std::vector<Bone *> &GetRoots() const noexcept
        {
            return roots;
        }
        FORCEINLINE const Bone *GetBoneByIndex(BoneIndex index) const noexcept
        {
            return index < bones.size() ? bones[index].get() : nullptr;
        }
        FORCEINLINE const PoseSharedPtr &GetRefPos() const noexcept
        {
            return refPos;
        }
        const Bone *GetBoneByName(const Name &name) const noexcept;
        BoneIndex   FindBoneIndex(const Name &name) const noexcept;

        size_t GetNumBones() const noexcept
        {
            return bones.size();
        }
        // True when every bone satisfies parent < index (enables stack-free linear LocalToModel).
        bool IsParentFirstOrder() const noexcept
        {
            return parentFirstOrder;
        }
        // Deterministic topological order guaranteed parent-before-child.
        const std::vector<BoneIndex> &GetTopologicalOrder() const noexcept
        {
            return topologicalOrder;
        }
        // Hash of bone names, parent links, and ref local transforms only (excludes sockets).
        uint64_t GetLayoutSignature() const noexcept
        {
            return layoutSignature;
        }
        uint64_t GetSocketRevision() const noexcept
        {
            return socketRevision;
        }

        const std::vector<ResolvedSocket> &GetSockets() const noexcept
        {
            return sockets;
        }
        const ResolvedSocket *FindSocket(const Name &socketName) const noexcept;
        BoneIndex             FindHumanoidBone(HumanoidBoneSlot slot) const noexcept;

        // Evaluate a resolved socket matrix given precomputed model-space bone matrices.
        static Matrix4 EvaluateSocketMatrix(const ResolvedSocket &socket, const std::vector<Matrix4> &boneModels) noexcept;

    private:
        std::vector<Bone *>                 roots;
        std::vector<std::unique_ptr<Bone>>  bones;
        std::unordered_map<Name, BoneIndex> nameToIndexMap;
        std::vector<BoneIndex>              topologicalOrder;
        bool                                parentFirstOrder = false;

        std::vector<ResolvedSocket>        sockets;
        std::unordered_map<Name, uint32_t> socketNameMap;
        std::array<BoneIndex, static_cast<size_t>(HumanoidBoneSlot::END)> humanoidBones{};

        PoseSharedPtr refPos;
        uint64_t      layoutSignature = 0;
        uint64_t      socketRevision  = 0;
    };

} // namespace sky
