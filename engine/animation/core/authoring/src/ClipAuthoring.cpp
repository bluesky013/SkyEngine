#include <animation/authoring/ClipAuthoring.h>

#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationPose.h>
#include <animation/rig/IkSolvers.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace sky::animation {

    namespace {
        constexpr float kTwoPi = 6.28318530717958647692f;

        BoneIndex ResolveHumanoidOrName(const Skeleton &skeleton, HumanoidBoneSlot slot, const char *fallbackName) noexcept
        {
            const BoneIndex mapped = skeleton.FindHumanoidBone(slot);
            if (mapped != INVALID_BONE_ID) {
                return mapped;
            }
            if (fallbackName != nullptr) {
                return skeleton.FindBoneIndex(Name(fallbackName));
            }
            return INVALID_BONE_ID;
        }

        template <typename T>
        void UpsertKey(AnimKeyTrack<T> &track, AnimTimeKey frame, const T &val)
        {
            track.inTangents.clear();
            track.outTangents.clear();
            const auto it = std::lower_bound(track.times.begin(), track.times.end(), frame);
            const size_t idx = static_cast<size_t>(it - track.times.begin());
            if (it != track.times.end() && *it == frame) {
                track.values[idx] = val;
            } else {
                track.times.insert(it, frame);
                track.values.insert(track.values.begin() + static_cast<ptrdiff_t>(idx), val);
            }
        }

        void EnforceQuatContinuity(AnimKeyTrack<Quaternion> &rotTrack) noexcept
        {
            for (size_t i = 0; i < rotTrack.values.size(); ++i) {
                rotTrack.values[i].Normalize();
                if (i > 0) {
                    rotTrack.values[i] = AlignHemisphere(rotTrack.values[i], rotTrack.values[i - 1]);
                }
            }
        }

        std::string MirrorName(const std::string &name)
        {
            auto replaceSuffix = [&](const char *from, const char *to, std::string &out) -> bool {
                const size_t fl = std::char_traits<char>::length(from);
                if (name.size() >= fl && name.compare(name.size() - fl, fl, from) == 0) {
                    out = name.substr(0, name.size() - fl) + to;
                    return true;
                }
                return false;
            };
            auto replacePrefix = [&](const char *from, const char *to, std::string &out) -> bool {
                const size_t fl = std::char_traits<char>::length(from);
                if (name.size() >= fl && name.compare(0, fl, from) == 0) {
                    out = std::string(to) + name.substr(fl);
                    return true;
                }
                return false;
            };
            std::string res;
            if (replacePrefix("Left", "Right", res) || replacePrefix("Right", "Left", res) ||
                replacePrefix("left", "right", res) || replacePrefix("right", "left", res) ||
                replacePrefix("L_", "R_", res) || replacePrefix("R_", "L_", res) ||
                replaceSuffix("_L", "_R", res) || replaceSuffix("_R", "_L", res) ||
                replaceSuffix(".L", ".R", res) || replaceSuffix(".R", ".L", res) ||
                replaceSuffix("_Left", "_Right", res) || replaceSuffix("_Right", "_Left", res) ||
                replaceSuffix("Left", "Right", res) || replaceSuffix("Right", "Left", res)) {
                return res;
            }
            return name;
        }
    } // namespace

    const char *ProceduralClipPresetToString(ProceduralClipPreset preset) noexcept
    {
        switch (preset) {
        case ProceduralClipPreset::IdleBreathe: return "idle_breathe";
        case ProceduralClipPreset::WalkCycle:   return "walk_cycle";
        case ProceduralClipPreset::RunCycle:    return "run_cycle";
        case ProceduralClipPreset::JumpArc:     return "jump_arc";
        case ProceduralClipPreset::SwingAttack: return "swing_attack";
        case ProceduralClipPreset::HitReact:    return "hit_react";
        case ProceduralClipPreset::END:         break;
        }
        return "unknown";
    }

    bool ParseProceduralClipPreset(std::string_view text, ProceduralClipPreset &out) noexcept
    {
        if (text == "idle_breathe" || text == "IdleBreathe") { out = ProceduralClipPreset::IdleBreathe; return true; }
        if (text == "walk_cycle"   || text == "WalkCycle")   { out = ProceduralClipPreset::WalkCycle;   return true; }
        if (text == "run_cycle"    || text == "RunCycle")    { out = ProceduralClipPreset::RunCycle;    return true; }
        if (text == "jump_arc"     || text == "JumpArc")     { out = ProceduralClipPreset::JumpArc;     return true; }
        if (text == "swing_attack" || text == "SwingAttack") { out = ProceduralClipPreset::SwingAttack; return true; }
        if (text == "hit_react"    || text == "HitReact")    { out = ProceduralClipPreset::HitReact;    return true; }
        return false;
    }

    SkeletonData BuildHumanoidSkeletonPreset(float totalHeight, bool includeDefaultSockets)
    {
        const float h = std::clamp(std::isfinite(totalHeight) ? totalHeight : 1.75f, 0.3f, 10.f);
        const float s = h / 1.75f;

        SkeletonData data;
        auto addBone = [&](const char *name, BoneIndex parent, const Vector3 &offset, HumanoidBoneSlot slot) -> BoneIndex {
            const auto idx = static_cast<BoneIndex>(data.boneData.size());
            data.boneData.push_back(BoneData{Name(name), parent});
            Transform tr;
            tr.translation = offset * s;
            data.refPos.push_back(tr);
            if (slot != HumanoidBoneSlot::END) {
                data.humanoidMap.push_back(HumanoidBoneMapping{slot, Name(name)});
            }
            return idx;
        };

        const BoneIndex root    = addBone("Root", INVALID_BONE_ID, {0.f, 0.f, 0.f}, HumanoidBoneSlot::END);
        const BoneIndex hips    = addBone("Hips", root, {0.f, 0.95f, 0.f}, HumanoidBoneSlot::Hips);
        const BoneIndex spine   = addBone("Spine", hips, {0.f, 0.14f, 0.f}, HumanoidBoneSlot::Spine);
        const BoneIndex chest   = addBone("Chest", spine, {0.f, 0.22f, 0.f}, HumanoidBoneSlot::Chest);
        const BoneIndex neck    = addBone("Neck", chest, {0.f, 0.16f, 0.f}, HumanoidBoneSlot::Neck);
        (void)addBone("Head", neck, {0.f, 0.12f, 0.f}, HumanoidBoneSlot::Head);

        const BoneIndex lShldr  = addBone("LeftShoulder", chest, {-0.10f, 0.12f, 0.f}, HumanoidBoneSlot::LeftShoulder);
        const BoneIndex lUArm   = addBone("LeftUpperArm", lShldr, {-0.10f, 0.f, 0.f}, HumanoidBoneSlot::LeftUpperArm);
        const BoneIndex lLArm   = addBone("LeftLowerArm", lUArm, {-0.28f, 0.f, 0.f}, HumanoidBoneSlot::LeftLowerArm);
        (void)addBone("LeftHand", lLArm, {-0.26f, 0.f, 0.f}, HumanoidBoneSlot::LeftHand);

        const BoneIndex rShldr  = addBone("RightShoulder", chest, {0.10f, 0.12f, 0.f}, HumanoidBoneSlot::RightShoulder);
        const BoneIndex rUArm   = addBone("RightUpperArm", rShldr, {0.10f, 0.f, 0.f}, HumanoidBoneSlot::RightUpperArm);
        const BoneIndex rLArm   = addBone("RightLowerArm", rUArm, {0.28f, 0.f, 0.f}, HumanoidBoneSlot::RightLowerArm);
        (void)addBone("RightHand", rLArm, {0.26f, 0.f, 0.f}, HumanoidBoneSlot::RightHand);

        const BoneIndex lULeg   = addBone("LeftUpperLeg", hips, {-0.10f, -0.05f, 0.f}, HumanoidBoneSlot::LeftUpperLeg);
        const BoneIndex lLLeg   = addBone("LeftLowerLeg", lULeg, {0.f, -0.44f, 0.f}, HumanoidBoneSlot::LeftLowerLeg);
        const BoneIndex lFoot   = addBone("LeftFoot", lLLeg, {0.f, -0.44f, 0.f}, HumanoidBoneSlot::LeftFoot);
        (void)addBone("LeftToes", lFoot, {0.f, -0.02f, 0.14f}, HumanoidBoneSlot::LeftToes);

        const BoneIndex rULeg   = addBone("RightUpperLeg", hips, {0.10f, -0.05f, 0.f}, HumanoidBoneSlot::RightUpperLeg);
        const BoneIndex rLLeg   = addBone("RightLowerLeg", rULeg, {0.f, -0.44f, 0.f}, HumanoidBoneSlot::RightLowerLeg);
        const BoneIndex rFoot   = addBone("RightFoot", rLLeg, {0.f, -0.44f, 0.f}, HumanoidBoneSlot::RightFoot);
        (void)addBone("RightToes", rFoot, {0.f, -0.02f, 0.14f}, HumanoidBoneSlot::RightToes);

        if (includeDefaultSockets) {
            SocketData rWeapon;
            rWeapon.name                    = Name("hand_r_weapon");
            rWeapon.boneName                = Name("RightHand");
            rWeapon.localOffset.translation = Vector3{0.05f * s, 0.f, 0.04f * s};
            data.sockets.push_back(rWeapon);

            SocketData lShield;
            lShield.name                    = Name("hand_l_shield");
            lShield.boneName                = Name("LeftHand");
            lShield.localOffset.translation = Vector3{-0.05f * s, 0.f, 0.04f * s};
            data.sockets.push_back(lShield);

            SocketData headHat;
            headHat.name                    = Name("head_hat");
            headHat.boneName                = Name("Head");
            headHat.localOffset.translation = Vector3{0.f, 0.16f * s, 0.f};
            data.sockets.push_back(headHat);

            SocketData backMount;
            backMount.name                    = Name("spine_back");
            backMount.boneName                = Name("Chest");
            backMount.localOffset.translation = Vector3{0.f, 0.05f * s, -0.14f * s};
            data.sockets.push_back(backMount);
        }

        return data;
    }

    AnimationStatus ApplyBoneKeyframeEdits(const Skeleton                      &skeleton,
                                           const std::vector<BoneKeyframeEdit> &edits,
                                           AnimationClip                       &clip)
    {
        if (!skeleton.GetRefPos()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton has no reference pose");
        }
        const auto &refPos = skeleton.GetRefPos()->transforms;

        for (const auto &e : edits) {
            if (e.frame < 0) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "keyframe index cannot be negative");
            }
            const BoneIndex bi = skeleton.FindBoneIndex(Name(e.boneName.c_str()));
            if (bi == INVALID_BONE_ID) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "keyframe references unknown bone: " + e.boneName);
            }
            AnimBoneTrack *track = clip.FindTrackMutable(Name(e.boneName.c_str()));
            if (track == nullptr) {
                AnimBoneTrack fresh;
                fresh.boneName = Name(e.boneName.c_str());
                if (const auto s = clip.AddTrack(std::move(fresh)); !s) {
                    return s;
                }
                track = clip.FindTrackMutable(Name(e.boneName.c_str()));
            }
            if (e.hasPos) {
                if (!IsFiniteVec3(e.posDelta)) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, "non-finite position key");
                }
                const Vector3 val = e.absolute ? e.posDelta : (refPos[bi].translation + e.posDelta);
                UpsertKey(track->position, e.frame, val);
            }
            if (e.hasEulerDeg) {
                if (!IsFiniteVec3(e.eulerDeg)) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, "non-finite rotation euler key");
                }
                Quaternion q;
                q.FromEulerYZX(e.eulerDeg);
                const Quaternion val = e.absolute ? q : (refPos[bi].rotation * q);
                UpsertKey(track->rotation, e.frame, val);
                EnforceQuatContinuity(track->rotation);
            }
            if (e.hasScale) {
                if (!IsFiniteVec3(e.scale)) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, "non-finite scale key");
                }
                const Vector3 val = e.absolute ? e.scale : (refPos[bi].scale * e.scale);
                UpsertKey(track->scale, e.frame, val);
            }
        }
        clip.GetCompressedPayloadMutable().Clear();
        return clip.Validate(skeleton);
    }

    AnimationStatus BakeSemanticPoseKeyframes(const Skeleton                          &skeleton,
                                              float                                    frameRate,
                                              uint32_t                                 frameCount,
                                              const std::vector<SemanticPoseKeyframe> &poseKeys,
                                              AnimationClip                           &outClip,
                                              bool                                     bakeDense)
    {
        if (!std::isfinite(frameRate) || frameRate <= 0.f || frameCount == 0 || frameCount > 36000u) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "invalid frameRate or frameCount (1..36000)");
        }
        if (poseKeys.empty()) {
            return AnimationStatus::Error(AnimationError::InvalidChannel, "poseKeys cannot be empty");
        }
        if (!skeleton.GetRefPos()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton missing refPos");
        }

        const size_t numBones = skeleton.GetNumBones();
        const auto  &refPos   = skeleton.GetRefPos()->transforms;

        // Sort pose keys by frame.
        std::map<AnimTimeKey, const SemanticPoseKeyframe *> sortedKeys;
        for (const auto &pk : poseKeys) {
            if (pk.frame < 0 || static_cast<uint32_t>(pk.frame) >= frameCount) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "pose keyframe outside [0, frameCount)");
            }
            sortedKeys[pk.frame] = &pk;
        }

        // Solve each authored keyframe pose (FK + IK + LookAt + FootPlantLock).
        std::vector<AnimTimeKey>            solvedFrames;
        std::vector<std::vector<Transform>> solvedPoses;
        std::vector<Matrix4>                scratchModels;
        solvedFrames.reserve(sortedKeys.size());
        solvedPoses.reserve(sortedKeys.size());

        for (const auto &[frame, pk] : sortedKeys) {
            std::vector<Transform> local = refPos;

            for (const auto &e : pk->fkEdits) {
                const BoneIndex bi = skeleton.FindBoneIndex(Name(e.boneName.c_str()));
                if (bi == INVALID_BONE_ID) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, "FK edit unknown bone: " + e.boneName);
                }
                if (e.hasPos) {
                    local[bi].translation = e.absolute ? e.posDelta : (refPos[bi].translation + e.posDelta);
                }
                if (e.hasEulerDeg) {
                    Quaternion q;
                    q.FromEulerYZX(e.eulerDeg);
                    local[bi].rotation = e.absolute ? q : (refPos[bi].rotation * q);
                    local[bi].rotation.Normalize();
                }
                if (e.hasScale) {
                    local[bi].scale = e.absolute ? e.scale : (refPos[bi].scale * e.scale);
                }
            }

            for (const auto &ik : pk->ikGoals) {
                TwoBoneIkRequest req;
                req.rootBone       = skeleton.FindBoneIndex(Name(ik.rootBone.c_str()));
                req.midBone        = skeleton.FindBoneIndex(Name(ik.midBone.c_str()));
                req.tipBone        = skeleton.FindBoneIndex(Name(ik.tipBone.c_str()));
                req.targetModelPos = ik.targetModelPos;
                req.poleModelPos   = ik.poleModelPos;
                req.usePoleVector  = ik.usePole;
                req.weight         = ik.weight;
                if (const auto s = SolveTwoBoneIK(skeleton, req, local, scratchModels); !s) {
                    return s;
                }
            }

            for (const auto &la : pk->lookAtGoals) {
                LookAtRequest req;
                req.bone           = skeleton.FindBoneIndex(Name(la.boneName.c_str()));
                req.targetModelPos = la.targetModelPos;
                req.forwardLocal   = la.forwardLocal;
                req.maxAngleRad    = la.maxAngleDeg * (3.14159265358979323846f / 180.f);
                req.weight         = la.weight;
                if (const auto s = SolveLookAt(skeleton, req, local, scratchModels); !s) {
                    return s;
                }
            }

            for (const auto &fl : pk->footLocks) {
                FootPlantRequest req;
                req.upperLegBone = skeleton.FindBoneIndex(Name(fl.upperLegBone.c_str()));
                req.lowerLegBone = skeleton.FindBoneIndex(Name(fl.lowerLegBone.c_str()));
                req.footBone     = skeleton.FindBoneIndex(Name(fl.footBone.c_str()));
                req.lockTarget   = fl.lockTarget;
                req.kneePolePos  = fl.kneePole;
                req.groundY      = fl.groundY;
                req.lockWeight   = fl.weight;
                if (const auto s = ApplyFootPlantLock(skeleton, req, local, scratchModels); !s) {
                    return s;
                }
            }

            solvedFrames.push_back(frame);
            solvedPoses.push_back(std::move(local));
        }

        // Write sparse or dense interpolated frames into outClip, emitting only animated bones.
        outClip.SetFrameRate(frameRate);
        outClip.SetSourceFrameCount(frameCount);
        outClip.GetTracksMutable().clear();

        auto writeSample = [&](size_t b, AnimBoneTrack &tr, AnimTimeKey f, const Transform &val) {
            UpsertKey(tr.position, f, val.translation);
            UpsertKey(tr.rotation, f, val.rotation);
            UpsertKey(tr.scale, f, val.scale);
        };

        for (size_t b = 0; b < numBones; ++b) {
            bool animated = false;
            for (const auto &pose : solvedPoses) {
                const Transform &t = pose[b];
                const Transform &r = refPos[b];
                const Quaternion qa = AlignHemisphere(t.rotation, r.rotation);
                if ((t.translation - r.translation).Length() > 1e-5f || (t.scale - r.scale).Length() > 1e-5f ||
                    std::abs(qa.x - r.rotation.x) > 1e-5f || std::abs(qa.y - r.rotation.y) > 1e-5f ||
                    std::abs(qa.z - r.rotation.z) > 1e-5f || std::abs(qa.w - r.rotation.w) > 1e-5f) {
                    animated = true;
                    break;
                }
            }
            if (!animated) {
                continue;
            }

            AnimBoneTrack track;
            track.boneName = skeleton.GetBoneByIndex(static_cast<BoneIndex>(b))->name;
            if (!bakeDense || solvedFrames.size() == 1) {
                for (size_t k = 0; k < solvedFrames.size(); ++k) {
                    writeSample(b, track, solvedFrames[k], solvedPoses[k][b]);
                }
            } else {
                for (uint32_t f = 0; f < frameCount; ++f) {
                    const auto keyF = static_cast<AnimTimeKey>(f);
                    const auto it   = std::upper_bound(solvedFrames.begin(), solvedFrames.end(), keyF);
                    Transform  val;
                    if (it == solvedFrames.begin()) {
                        val = solvedPoses.front()[b];
                    } else if (it == solvedFrames.end()) {
                        val = solvedPoses.back()[b];
                    } else {
                        const size_t i1    = static_cast<size_t>(it - solvedFrames.begin());
                        const size_t i0    = i1 - 1;
                        const float  span  = static_cast<float>(solvedFrames[i1] - solvedFrames[i0]);
                        const float  alpha = span > 0.f ? static_cast<float>(keyF - solvedFrames[i0]) / span : 0.f;
                        val                = BlendTransformOverride(solvedPoses[i0][b], solvedPoses[i1][b], alpha);
                    }
                    writeSample(b, track, keyF, val);
                }
            }
            EnforceQuatContinuity(track.rotation);
            track.CompressPlateau(1e-5f);
            if (const auto s = outClip.AddTrack(std::move(track)); !s) {
                return s;
            }
        }
        return outClip.Validate(skeleton);
    }

    AnimationStatus GenerateProceduralClipPreset(const Skeleton               &skeleton,
                                                 const ProceduralPresetParams &params,
                                                 AnimationClip                &outClip)
    {
        if (!IsValidProceduralClipPreset(static_cast<uint32_t>(params.preset))) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "invalid procedural clip preset");
        }
        if (skeleton.GetNumBones() == 0 || !skeleton.GetRefPos()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "skeleton has no bones");
        }
        if (!std::isfinite(params.frameRate) || params.frameRate <= 0.f || params.frameCount < 2 || params.frameCount > 36000u ||
            !std::isfinite(params.amplitude)) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "frameRate/frameCount/amplitude invalid");
        }

        const BoneIndex hips  = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::Hips, "Hips");
        const BoneIndex spine = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::Spine, "Spine");
        const BoneIndex chest = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::Chest, "Chest");
        const BoneIndex head  = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::Head, "Head");
        const BoneIndex lUArm = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::LeftUpperArm, "LeftUpperArm");
        const BoneIndex lLArm = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::LeftLowerArm, "LeftLowerArm");
        const BoneIndex rUArm = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::RightUpperArm, "RightUpperArm");
        const BoneIndex rLArm = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::RightLowerArm, "RightLowerArm");
        const BoneIndex lULeg = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::LeftUpperLeg, "LeftUpperLeg");
        const BoneIndex lLLeg = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::LeftLowerLeg, "LeftLowerLeg");
        const BoneIndex rULeg = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::RightUpperLeg, "RightUpperLeg");
        const BoneIndex rLLeg = ResolveHumanoidOrName(skeleton, HumanoidBoneSlot::RightLowerLeg, "RightLowerLeg");

        // Fallback to root bone if skeleton is non-humanoid so every valid skeleton can generate motion.
        const BoneIndex primaryRoot = !skeleton.GetRoots().empty() ? skeleton.GetRoots().front()->index : 0;

        AnimationClip built(Name(ProceduralClipPresetToString(params.preset)));
        built.SetFrameRate(params.frameRate);
        built.SetSourceFrameCount(params.frameCount);

        const float amp = std::clamp(params.amplitude, 0.05f, 3.0f);
        std::vector<BoneKeyframeEdit> edits;

        auto pushDelta = [&](BoneIndex bi, AnimTimeKey f, bool hasP, Vector3 dp, bool hasR, Vector3 deg) {
            if (bi == INVALID_BONE_ID) {
                return;
            }
            BoneKeyframeEdit e;
            e.boneName    = std::string(skeleton.GetBoneByIndex(bi)->name.GetStr());
            e.frame       = f;
            e.hasPos      = hasP;
            e.posDelta    = dp;
            e.hasEulerDeg = hasR;
            e.eulerDeg    = deg;
            edits.push_back(std::move(e));
        };

        const uint32_t N = params.frameCount;
        for (uint32_t f = 0; f < N; ++f) {
            const float u     = static_cast<float>(f) / static_cast<float>(N - 1);
            const float phase = u * kTwoPi;
            const auto  kf    = static_cast<AnimTimeKey>(f);

            switch (params.preset) {
            case ProceduralClipPreset::IdleBreathe: {
                const float breath = std::sin(phase);
                pushDelta(hips != INVALID_BONE_ID ? hips : primaryRoot, kf, true, {0.f, 0.012f * amp * breath, 0.f}, false, VEC3_ZERO);
                pushDelta(spine, kf, false, VEC3_ZERO, true, {2.0f * amp * breath, 0.f, 0.f});
                pushDelta(chest, kf, false, VEC3_ZERO, true, {2.5f * amp * breath, 0.f, 0.f});
                pushDelta(head, kf, false, VEC3_ZERO, true, {-1.5f * amp * breath, 2.0f * amp * std::sin(phase * 0.5f), 0.f});
                pushDelta(lUArm, kf, false, VEC3_ZERO, true, {0.f, 0.f, -68.f - 2.f * amp * breath});
                pushDelta(rUArm, kf, false, VEC3_ZERO, true, {0.f, 0.f, 68.f + 2.f * amp * breath});
                break;
            }
            case ProceduralClipPreset::WalkCycle:
            case ProceduralClipPreset::RunCycle: {
                const bool  isRun   = (params.preset == ProceduralClipPreset::RunCycle);
                const float legSw   = (isRun ? 48.f : 28.f) * amp;
                const float kneeMax = (isRun ? 65.f : 38.f) * amp;
                const float armSw   = (isRun ? 42.f : 22.f) * amp;
                const float bob     = (isRun ? 0.06f : 0.025f) * amp;
                const float s1      = std::sin(phase);
                const float c2      = std::cos(phase * 2.f);

                pushDelta(hips != INVALID_BONE_ID ? hips : primaryRoot, kf, true, {0.f, -bob * 0.5f * (1.f - c2), 0.f}, true,
                          {isRun ? 8.f * amp : 2.f * amp, 5.f * amp * s1, 0.f});
                pushDelta(spine, kf, false, VEC3_ZERO, true, {isRun ? 6.f * amp : 2.f * amp, -6.f * amp * s1, 0.f});
                pushDelta(lULeg, kf, false, VEC3_ZERO, true, {legSw * s1, 0.f, 0.f});
                pushDelta(rULeg, kf, false, VEC3_ZERO, true, {-legSw * s1, 0.f, 0.f});
                pushDelta(lLLeg, kf, false, VEC3_ZERO, true, {-kneeMax * std::max(0.f, -std::cos(phase)), 0.f, 0.f});
                pushDelta(rLLeg, kf, false, VEC3_ZERO, true, {-kneeMax * std::max(0.f, std::cos(phase)), 0.f, 0.f});
                pushDelta(lUArm, kf, false, VEC3_ZERO, true, {-armSw * s1, 0.f, -65.f});
                pushDelta(rUArm, kf, false, VEC3_ZERO, true, {armSw * s1, 0.f, 65.f});
                pushDelta(lLArm, kf, false, VEC3_ZERO, true, {isRun ? 55.f : 18.f, 0.f, 0.f});
                pushDelta(rLArm, kf, false, VEC3_ZERO, true, {isRun ? 55.f : 18.f, 0.f, 0.f});
                break;
            }
            case ProceduralClipPreset::JumpArc: {
                const float arc = 4.f * u * (1.f - u);
                const float crouch = (u < 0.2f) ? -0.14f * std::sin(u / 0.2f * 3.1415926f)
                                   : (u > 0.8f) ? -0.12f * std::sin((u - 0.8f) / 0.2f * 3.1415926f)
                                                : 0.f;
                const float lift = std::max(0.f, arc) * (0.45f * amp) + crouch * amp;
                pushDelta(hips != INVALID_BONE_ID ? hips : primaryRoot, kf, true, {0.f, lift, 0.f}, false, VEC3_ZERO);
                pushDelta(lULeg, kf, false, VEC3_ZERO, true, {25.f * arc * amp, 0.f, 0.f});
                pushDelta(rULeg, kf, false, VEC3_ZERO, true, {25.f * arc * amp, 0.f, 0.f});
                pushDelta(lLLeg, kf, false, VEC3_ZERO, true, {-45.f * arc * amp, 0.f, 0.f});
                pushDelta(rLLeg, kf, false, VEC3_ZERO, true, {-45.f * arc * amp, 0.f, 0.f});
                pushDelta(lUArm, kf, false, VEC3_ZERO, true, {0.f, 0.f, -65.f + 95.f * arc * amp});
                pushDelta(rUArm, kf, false, VEC3_ZERO, true, {0.f, 0.f, 65.f - 95.f * arc * amp});
                break;
            }
            case ProceduralClipPreset::SwingAttack: {
                // Wind-up (0..0.35), fast strike (0.35..0.55), follow-through & recovery (0.55..1.0).
                float yaw = 0.f;
                float armPitch = 0.f;
                if (u < 0.35f) {
                    const float t = u / 0.35f;
                    yaw           = -35.f * t * amp;
                    armPitch      = -75.f * t * amp;
                } else if (u < 0.55f) {
                    const float t = (u - 0.35f) / 0.20f;
                    yaw           = (-35.f + 90.f * t) * amp;
                    armPitch      = (-75.f + 160.f * t) * amp;
                } else {
                    const float t = (u - 0.55f) / 0.45f;
                    yaw           = (55.f * (1.f - t)) * amp;
                    armPitch      = (85.f * (1.f - t)) * amp;
                }
                pushDelta(spine != INVALID_BONE_ID ? spine : primaryRoot, kf, false, VEC3_ZERO, true, {0.f, yaw * 0.5f, 0.f});
                pushDelta(chest, kf, false, VEC3_ZERO, true, {0.f, yaw * 0.5f, 0.f});
                pushDelta(rUArm, kf, false, VEC3_ZERO, true, {armPitch, yaw * 0.4f, 35.f});
                pushDelta(rLArm, kf, false, VEC3_ZERO, true, {25.f, 0.f, 0.f});
                break;
            }
            case ProceduralClipPreset::HitReact: {
                const float recoil = std::sin(std::min(1.f, u * 2.5f) * 3.1415926f) * (1.f - u * 0.6f);
                pushDelta(hips != INVALID_BONE_ID ? hips : primaryRoot, kf, true, {0.f, 0.f, -0.10f * recoil * amp}, true,
                          {-18.f * recoil * amp, 0.f, 0.f});
                pushDelta(spine, kf, false, VEC3_ZERO, true, {-16.f * recoil * amp, 0.f, 0.f});
                pushDelta(head, kf, false, VEC3_ZERO, true, {-12.f * recoil * amp, 0.f, 0.f});
                break;
            }
            case ProceduralClipPreset::END:
                break;
            }
        }

        if (const auto s = ApplyBoneKeyframeEdits(skeleton, edits, built); !s) {
            return s;
        }
        built.CompressAllPlateaus(1e-5f);

        // Emit helpful default gameplay event markers.
        const float dur = built.GetDuration();
        if (params.preset == ProceduralClipPreset::WalkCycle || params.preset == ProceduralClipPreset::RunCycle) {
            (void)built.AddEvent({dur * 0.25f, Name("FootstepLeft"), "{\"foot\":\"left\"}"});
            (void)built.AddEvent({dur * 0.75f, Name("FootstepRight"), "{\"foot\":\"right\"}"});
        } else if (params.preset == ProceduralClipPreset::SwingAttack) {
            (void)built.AddEvent({dur * 0.45f, Name("AttackHitWindow"), "{\"phase\":\"impact\"}"});
        }
        outClip.MoveContentsFrom(std::move(built));
        return AnimationStatus::Ok();
    }

    AnimationStatus TrimClip(const AnimationClip &src, AnimTimeKey startFrame, AnimTimeKey endFrame, AnimationClip &out)
    {
        if (startFrame < 0 || endFrame < startFrame) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "invalid trim frame range");
        }
        const int64_t spanFrames = static_cast<int64_t>(endFrame) - static_cast<int64_t>(startFrame) + 1;
        if (spanFrames <= 0 || spanFrames > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "trim frame count out of range");
        }
        AnimationClip built(src.GetName());
        built.SetFrameRate(src.GetFrameRate());
        built.SetSourceFrameCount(static_cast<uint32_t>(spanFrames));

        auto trimKeyTrack = [&](const auto &inT, auto &outT) {
            outT.interpolation = inT.interpolation;
            for (size_t i = 0; i < inT.times.size(); ++i) {
                if (inT.times[i] >= startFrame && inT.times[i] <= endFrame) {
                    outT.times.push_back(inT.times[i] - startFrame);
                    outT.values.push_back(inT.values[i]);
                }
            }
        };

        for (const auto &t : src.GetTracks()) {
            AnimBoneTrack nt;
            nt.boneName = t.boneName;
            trimKeyTrack(t.position, nt.position);
            trimKeyTrack(t.scale, nt.scale);
            trimKeyTrack(t.rotation, nt.rotation);
            if (!nt.position.Empty() || !nt.scale.Empty() || !nt.rotation.Empty()) {
                if (const auto s = built.AddTrack(std::move(nt)); !s) {
                    return s;
                }
            }
        }
        const float t0 = src.GetFrameRate() > 0.f ? static_cast<float>(startFrame) / src.GetFrameRate() : 0.f;
        const float t1 = src.GetFrameRate() > 0.f ? static_cast<float>(endFrame) / src.GetFrameRate() : 0.f;
        for (const auto &e : src.GetEvents()) {
            if (e.time >= t0 && e.time <= t1) {
                if (const auto s = built.AddEvent({e.time - t0, e.name, e.payloadJson}); !s) {
                    return s;
                }
            }
        }
        if (const auto s = built.Validate(); !s) {
            return s;
        }
        out.MoveContentsFrom(std::move(built));
        return AnimationStatus::Ok();
    }

    AnimationStatus ResampleClip(const AnimationClip &src, const Skeleton &skeleton, float newFrameRate, AnimationClip &out)
    {
        if (!std::isfinite(newFrameRate) || newFrameRate <= 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "newFrameRate must be positive");
        }
        BoundClipLayout layout;
        if (const auto s = src.BindToSkeleton(skeleton, layout); !s) {
            return s;
        }
        const float    dur      = src.GetDuration();
        const uint32_t newCount = std::max(1u, static_cast<uint32_t>(std::round(dur * newFrameRate)));
        AnimationClip  built(src.GetName());
        built.SetFrameRate(newFrameRate);
        built.SetSourceFrameCount(newCount);

        const size_t               numBones = skeleton.GetNumBones();
        std::vector<Transform>     pose(numBones);
        std::vector<AnimBoneTrack> newTracks(numBones);
        for (size_t b = 0; b < numBones; ++b) {
            newTracks[b].boneName = skeleton.GetBoneByIndex(static_cast<BoneIndex>(b))->name;
        }
        for (uint32_t f = 0; f < newCount; ++f) {
            const float t = static_cast<float>(f) / newFrameRate;
            if (const auto s = src.SampleBound(skeleton, layout, t, pose); !s) {
                return s;
            }
            for (size_t b = 0; b < numBones; ++b) {
                newTracks[b].position.times.push_back(static_cast<AnimTimeKey>(f));
                newTracks[b].position.values.push_back(pose[b].translation);
                newTracks[b].scale.times.push_back(static_cast<AnimTimeKey>(f));
                newTracks[b].scale.values.push_back(pose[b].scale);
                newTracks[b].rotation.times.push_back(static_cast<AnimTimeKey>(f));
                newTracks[b].rotation.values.push_back(pose[b].rotation);
            }
        }
        for (auto &tr : newTracks) {
            EnforceQuatContinuity(tr.rotation);
            tr.CompressPlateau(1e-5f);
            if (const auto s = built.AddTrack(std::move(tr)); !s) {
                return s;
            }
        }
        built.SetEvents(src.GetEvents());
        if (const auto s = built.Validate(skeleton); !s) {
            return s;
        }
        out.MoveContentsFrom(std::move(built));
        return AnimationStatus::Ok();
    }

    AnimationStatus MirrorClip(const AnimationClip &src, const Skeleton &skeleton, AnimationClip &out)
    {
        if (const auto s = src.Validate(skeleton); !s) {
            return s;
        }
        AnimationClip built(src.GetName());
        built.SetFrameRate(src.GetFrameRate());
        built.SetSourceFrameCount(src.GetFrameCount());

        for (const auto &t : src.GetTracks()) {
            const std::string mirroredName = MirrorName(std::string(t.boneName.GetStr()));
            const Name        dstName      = skeleton.FindBoneIndex(Name(mirroredName.c_str())) != INVALID_BONE_ID ? Name(mirroredName.c_str()) : t.boneName;
            AnimBoneTrack     nt           = t;
            nt.boneName                    = dstName;
            for (auto &p : nt.position.values) {
                p.x = -p.x;
            }
            for (auto &q : nt.rotation.values) {
                // Mirror across YZ plane (flip X): negate Y and Z quaternion components.
                q = Quaternion{q.w, q.x, -q.y, -q.z};
                q.Normalize();
            }
            EnforceQuatContinuity(nt.rotation);
            if (built.FindTrack(dstName) == nullptr) {
                if (const auto s = built.AddTrack(std::move(nt)); !s) {
                    return s;
                }
            }
        }
        built.SetEvents(src.GetEvents());
        if (const auto s = built.Validate(skeleton); !s) {
            return s;
        }
        out.MoveContentsFrom(std::move(built));
        return AnimationStatus::Ok();
    }

    AnimationStatus MakeClipLoopable(AnimationClip &clip, const Skeleton &skeleton, uint32_t blendFrames)
    {
        if (const auto s = clip.Validate(skeleton); !s) {
            return s;
        }
        const uint32_t n = clip.GetFrameCount();
        if (n < 3 || blendFrames == 0) {
            return AnimationStatus::Ok();
        }
        const uint32_t span = std::min(blendFrames, n - 1);
        for (auto &t : clip.GetTracksMutable()) {
            const BoneIndex bi = skeleton.FindBoneIndex(t.boneName);
            const Transform &ref = skeleton.GetRefPos()->transforms[bi];
            const Transform first = t.SampleAt({0, 0.f}, ref);
            for (uint32_t k = 0; k < span; ++k) {
                const AnimTimeKey frame = static_cast<AnimTimeKey>(n - span + k);
                const float       w     = static_cast<float>(k + 1) / static_cast<float>(span);
                const Transform   curr  = t.SampleAt({frame, 0.f}, ref);
                const Transform   blended = BlendTransformOverride(curr, first, w);
                if (!t.position.Empty()) {
                    UpsertKey(t.position, frame, blended.translation);
                }
                if (!t.rotation.Empty()) {
                    UpsertKey(t.rotation, frame, blended.rotation);
                }
                if (!t.scale.Empty()) {
                    UpsertKey(t.scale, frame, blended.scale);
                }
            }
            EnforceQuatContinuity(t.rotation);
        }
        clip.GetCompressedPayloadMutable().Clear();
        return clip.Validate(skeleton);
    }

    // Outputs local additive delta clip (zero translation/scale delta, identity rotation delta) for AnimPose::BlendPose(..., LocalAdditive).
    AnimationStatus BakeAdditiveClip(const AnimationClip &src, const Skeleton &skeleton, AnimationClip &out)
    {
        if (const auto s = src.Validate(skeleton); !s) {
            return s;
        }
        AnimationClip built(src.GetName());
        built.SetFrameRate(src.GetFrameRate());
        built.SetSourceFrameCount(src.GetFrameCount());

        const auto &refPos = skeleton.GetRefPos()->transforms;
        for (const auto &t : src.GetTracks()) {
            const BoneIndex  bi  = skeleton.FindBoneIndex(t.boneName);
            const Transform &ref = refPos[bi];
            AnimBoneTrack    nt  = t;
            for (auto &p : nt.position.values) {
                p = p - ref.translation;
            }
            if (nt.position.Empty()) {
                nt.position.times.push_back(0);
                nt.position.values.push_back(VEC3_ZERO);
            }
            for (auto &sc : nt.scale.values) {
                sc = sc - ref.scale;
            }
            if (nt.scale.Empty()) {
                nt.scale.times.push_back(0);
                nt.scale.values.push_back(VEC3_ZERO);
            }
            Quaternion refInv = ref.rotation;
            refInv.Normalize();
            refInv = refInv.Conjugate();
            for (auto &q : nt.rotation.values) {
                q = refInv * q;
                q.Normalize();
            }
            if (nt.rotation.Empty()) {
                nt.rotation.times.push_back(0);
                nt.rotation.values.push_back(Quaternion{1.f, 0.f, 0.f, 0.f});
            }
            EnforceQuatContinuity(nt.rotation);
            if (const auto s = built.AddTrack(std::move(nt)); !s) {
                return s;
            }
        }
        if (const auto s = built.Validate(skeleton); !s) {
            return s;
        }
        out.MoveContentsFrom(std::move(built));
        return AnimationStatus::Ok();
    }

} // namespace sky::animation
