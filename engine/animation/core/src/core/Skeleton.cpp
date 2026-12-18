#include <animation/core/Skeleton.h>

#include <animation/core/AnimationMath.h>

#include <array>
#include <cmath>
#include <string_view>
#include <unordered_set>

namespace sky {

    namespace {
        constexpr std::array<const char *, static_cast<size_t>(HumanoidBoneSlot::END)> kHumanoidSlotNames = {
            "Hips",         "Spine",         "Chest",        "Neck",         "Head",
            "LeftShoulder", "LeftUpperArm",  "LeftLowerArm", "LeftHand",
            "RightShoulder","RightUpperArm", "RightLowerArm","RightHand",
            "LeftUpperLeg", "LeftLowerLeg",  "LeftFoot",     "LeftToes",
            "RightUpperLeg","RightLowerLeg", "RightFoot",    "RightToes",
        };

        AnimationStatus ValidateTransformFinite(const Transform &t, const char *label)
        {
            if (!animation::IsFiniteTransform(t)) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, std::string(label) + " contains non-finite values");
            }
            constexpr float kMinScale = 1e-6f;
            if (std::abs(t.scale.x) < kMinScale || std::abs(t.scale.y) < kMinScale || std::abs(t.scale.z) < kMinScale) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, std::string(label) + " scale is singular");
            }
            const float qLenSq = t.rotation.Dot(t.rotation);
            if (!std::isfinite(qLenSq) || std::abs(qLenSq - 1.f) > 1e-3f) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, std::string(label) + " rotation must be unit-length");
            }
            return AnimationStatus::Ok();
        }

        uint64_t ComputeTopologySignature(const SkeletonData &data) noexcept
        {
            uint64_t h = animation::HashInit();
            h          = animation::HashU32(h, static_cast<uint32_t>(data.boneData.size()));
            for (size_t i = 0; i < data.boneData.size(); ++i) {
                const auto name = data.boneData[i].name.GetStr();
                h               = animation::HashU32(h, static_cast<uint32_t>(name.size()));
                h               = animation::HashBytes(h, name.data(), name.size());
                h               = animation::HashU32(h, static_cast<uint32_t>(data.boneData[i].parentIndex));
                const auto &t   = data.refPos[i];
                h               = animation::HashFloat(h, t.translation.x);
                h               = animation::HashFloat(h, t.translation.y);
                h               = animation::HashFloat(h, t.translation.z);
                h               = animation::HashFloat(h, t.scale.x);
                h               = animation::HashFloat(h, t.scale.y);
                h               = animation::HashFloat(h, t.scale.z);
                h               = animation::HashFloat(h, t.rotation.x);
                h               = animation::HashFloat(h, t.rotation.y);
                h               = animation::HashFloat(h, t.rotation.z);
                h               = animation::HashFloat(h, t.rotation.w);
            }
            return h;
        }

        uint64_t ComputeSocketRevision(const std::vector<SocketData> &sockets) noexcept
        {
            uint64_t h = animation::HashInit();
            h          = animation::HashU32(h, static_cast<uint32_t>(sockets.size()));
            for (const auto &s : sockets) {
                const auto sName = s.name.GetStr();
                const auto bName = s.boneName.GetStr();
                h                = animation::HashU32(h, static_cast<uint32_t>(sName.size()));
                h                = animation::HashBytes(h, sName.data(), sName.size());
                h                = animation::HashU32(h, static_cast<uint32_t>(bName.size()));
                h                = animation::HashBytes(h, bName.data(), bName.size());
                h                = animation::HashU32(h, static_cast<uint32_t>(s.scaleRule));
                h                = animation::HashFloat(h, s.localOffset.translation.x);
                h                = animation::HashFloat(h, s.localOffset.translation.y);
                h                = animation::HashFloat(h, s.localOffset.translation.z);
                h                = animation::HashFloat(h, s.localOffset.scale.x);
                h                = animation::HashFloat(h, s.localOffset.scale.y);
                h                = animation::HashFloat(h, s.localOffset.scale.z);
                h                = animation::HashFloat(h, s.localOffset.rotation.x);
                h                = animation::HashFloat(h, s.localOffset.rotation.y);
                h                = animation::HashFloat(h, s.localOffset.rotation.z);
                h                = animation::HashFloat(h, s.localOffset.rotation.w);
            }
            return h;
        }
    } // namespace

    const char *HumanoidBoneSlotToString(HumanoidBoneSlot slot) noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(slot);
        return idx < kHumanoidSlotNames.size() ? kHumanoidSlotNames[idx] : "Unknown";
    }

    bool ParseHumanoidBoneSlot(std::string_view text, HumanoidBoneSlot &out) noexcept
    {
        for (size_t i = 0; i < kHumanoidSlotNames.size(); ++i) {
            if (text == kHumanoidSlotNames[i]) {
                out = static_cast<HumanoidBoneSlot>(i);
                return true;
            }
        }
        return false;
    }

    AnimationStatus Skeleton::Validate(const SkeletonData &data)
    {
        if (data.boneData.empty() || data.boneData.size() > ANIM_MAX_BONE) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton requires 1..256 bones");
        }
        if (data.refPos.size() != data.boneData.size()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton reference pose count must match bone count");
        }

        const size_t count = data.boneData.size();
        std::unordered_set<Name> boneNames;
        boneNames.reserve(count);

        for (size_t i = 0; i < count; ++i) {
            const auto &b = data.boneData[i];
            if (b.name.GetStr().empty()) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone name cannot be empty");
            }
            if (!boneNames.insert(b.name).second) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "duplicate bone name: " + std::string(b.name.GetStr()));
            }
            if (b.parentIndex != INVALID_BONE_ID) {
                if (b.parentIndex >= count) {
                    return AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone parent index out of range");
                }
                if (b.parentIndex == static_cast<BoneIndex>(i)) {
                    return AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone cannot parent itself");
                }
            }
            if (const auto status = ValidateTransformFinite(data.refPos[i], "bone reference transform"); !status) {
                return status;
            }
        }

        // Cycle check via 3-color traversal (0=unvisited, 1=visiting, 2=visited).
        std::array<uint8_t, ANIM_MAX_BONE> state{};
        for (size_t i = 0; i < count; ++i) {
            if (state[i] == 2) {
                continue;
            }
            size_t curr = i;
            while (curr != INVALID_BONE_ID && state[curr] == 0) {
                state[curr] = 1;
                curr        = data.boneData[curr].parentIndex;
            }
            if (curr != INVALID_BONE_ID && state[curr] == 1) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton hierarchy contains a cycle");
            }
            curr = i;
            while (curr != INVALID_BONE_ID && state[curr] == 1) {
                state[curr] = 2;
                curr        = data.boneData[curr].parentIndex;
            }
        }

        // Validate sockets.
        std::unordered_set<Name> socketNames;
        socketNames.reserve(data.sockets.size());
        for (const auto &socket : data.sockets) {
            if (socket.name.GetStr().empty()) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "socket name cannot be empty");
            }
            if (!socketNames.insert(socket.name).second) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "duplicate socket name: " + std::string(socket.name.GetStr()));
            }
            if (!boneNames.contains(socket.boneName)) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "socket references unknown bone: " + std::string(socket.boneName.GetStr()));
            }
            if (!IsValidSocketScaleRule(static_cast<uint32_t>(socket.scaleRule))) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "invalid socket scale rule");
            }
            if (const auto status = ValidateTransformFinite(socket.localOffset, "socket localOffset"); !status) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, status.message);
            }
        }

        // Validate optional humanoid mappings.
        std::array<bool, static_cast<size_t>(HumanoidBoneSlot::END)> seenSlots{};
        for (const auto &m : data.humanoidMap) {
            if (!IsValidHumanoidBoneSlot(static_cast<uint32_t>(m.slot))) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "invalid humanoid bone slot");
            }
            if (seenSlots[static_cast<size_t>(m.slot)]) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "duplicate humanoid bone slot mapping");
            }
            seenSlots[static_cast<size_t>(m.slot)] = true;
            if (!boneNames.contains(m.boneName)) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "humanoid mapping references unknown bone");
            }
        }

        return AnimationStatus::Ok();
    }

    SkeletonPtr Skeleton::BuildSkeleton(const SkeletonData &data, AnimationStatus *status)
    {
        const auto validation = Validate(data);
        if (status != nullptr) {
            *status = validation;
        }
        if (!validation) {
            return {};
        }

        auto *skeleton = new Skeleton();
        skeleton->humanoidBones.fill(INVALID_BONE_ID);

        const size_t count = data.boneData.size();
        skeleton->bones.reserve(count);
        skeleton->nameToIndexMap.reserve(count);
        skeleton->parentFirstOrder = true;

        for (size_t i = 0; i < count; ++i) {
            auto bone    = std::make_unique<Bone>();
            bone->name   = data.boneData[i].name;
            bone->index  = static_cast<BoneIndex>(i);
            bone->parent = data.boneData[i].parentIndex;
            if (bone->parent != INVALID_BONE_ID && bone->parent >= bone->index) {
                skeleton->parentFirstOrder = false;
            }
            skeleton->nameToIndexMap.emplace(bone->name, bone->index);
            skeleton->bones.emplace_back(std::move(bone));
        }

        for (size_t i = 0; i < count; ++i) {
            Bone *bone = skeleton->bones[i].get();
            if (bone->parent == INVALID_BONE_ID) {
                skeleton->roots.push_back(bone);
            } else {
                skeleton->bones[bone->parent]->children.push_back(bone->index);
            }
        }

        // Compute parent-before-child deterministic DFS topological order.
        skeleton->topologicalOrder.reserve(count);
        std::array<BoneIndex, ANIM_MAX_BONE> stack{};
        size_t                               sp = 0;
        for (auto it = skeleton->roots.rbegin(); it != skeleton->roots.rend(); ++it) {
            stack[sp++] = (*it)->index;
        }
        while (sp > 0) {
            const BoneIndex idx = stack[--sp];
            skeleton->topologicalOrder.push_back(idx);
            const auto &children = skeleton->bones[idx]->children;
            for (auto it = children.rbegin(); it != children.rend(); ++it) {
                stack[sp++] = *it;
            }
        }

        skeleton->refPos             = std::make_shared<AnimPose>();
        skeleton->refPos->skeleton   = skeleton;
        skeleton->refPos->transforms = data.refPos;
        for (auto &t : skeleton->refPos->transforms) {
            t.rotation.Normalize();
        }

        skeleton->sockets.reserve(data.sockets.size());
        skeleton->socketNameMap.reserve(data.sockets.size());
        for (const auto &s : data.sockets) {
            ResolvedSocket rs;
            rs.name        = s.name;
            rs.boneIndex   = skeleton->FindBoneIndex(s.boneName);
            rs.localOffset = s.localOffset;
            rs.localOffset.rotation.Normalize();
            rs.scaleRule = s.scaleRule;
            skeleton->socketNameMap.emplace(rs.name, static_cast<uint32_t>(skeleton->sockets.size()));
            skeleton->sockets.push_back(rs);
        }

        for (const auto &m : data.humanoidMap) {
            skeleton->humanoidBones[static_cast<size_t>(m.slot)] = skeleton->FindBoneIndex(m.boneName);
        }

        skeleton->layoutSignature = ComputeTopologySignature(data);
        skeleton->socketRevision  = ComputeSocketRevision(data.sockets);
        return skeleton;
    }

    Skeleton::Skeleton()
    {
        humanoidBones.fill(INVALID_BONE_ID);
    }

    const Bone *Skeleton::GetBoneByName(const Name &name) const noexcept
    {
        const auto it = nameToIndexMap.find(name);
        return it != nameToIndexMap.end() ? bones[it->second].get() : nullptr;
    }

    BoneIndex Skeleton::FindBoneIndex(const Name &name) const noexcept
    {
        const auto it = nameToIndexMap.find(name);
        return it != nameToIndexMap.end() ? it->second : INVALID_BONE_ID;
    }

    const ResolvedSocket *Skeleton::FindSocket(const Name &socketName) const noexcept
    {
        const auto it = socketNameMap.find(socketName);
        return it != socketNameMap.end() ? &sockets[it->second] : nullptr;
    }

    BoneIndex Skeleton::FindHumanoidBone(HumanoidBoneSlot slot) const noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(slot);
        return idx < humanoidBones.size() ? humanoidBones[idx] : INVALID_BONE_ID;
    }

    Matrix4 Skeleton::EvaluateSocketMatrix(const ResolvedSocket &socket, const std::vector<Matrix4> &boneModels) noexcept
    {
        Transform localOffset = socket.localOffset;
        if (socket.scaleRule == SocketScaleRule::UnitScale) {
            localOffset.scale = VEC3_ONE;
        }
        if (socket.boneIndex >= boneModels.size()) {
            return localOffset.ToMatrix();
        }
        const Matrix4 base = animation::ApplySocketScaleRule(boneModels[socket.boneIndex], socket.scaleRule);
        return base * localOffset.ToMatrix();
    }

} // namespace sky
