#include "SocketAttachmentResolver.h"

#include <animation/IAnimationPoseQuery.h>
#include <animation/core/AnimationMath.h>
#include <animation/core/Skeleton.h>
#include <animation/world/SocketAttachmentComponent.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace sky::animation {

    void SocketAttachmentResolver::Reset()
    {
        entries.clear();
        actorToEntry.clear();
        inDegree.clear();
        dependents.clear();
        currentWave.clear();
        nextWave.clear();
        waveUpdates.clear();
        waveEntryIndices.clear();
        refFallback.clear();
        bindingCache.clear();
        cacheStamp = 0;
    }

    uint32_t SocketAttachmentResolver::Resolve(World                     &world,
                                               std::span<Actor *const>    attachedActors,
                                               const TargetPoseLookupFn  &lookupPose,
                                               const IAnimationPoseQuery &fallbackQuery)
    {
        if (attachedActors.empty()) {
            if (!bindingCache.empty()) {
                bindingCache.clear();
            }
            return 0u;
        }

        entries.clear();
        actorToEntry.clear();
        entries.reserve(attachedActors.size());
        ++cacheStamp;

        for (Actor *actor : attachedActors) {
            if (actor == nullptr) {
                continue;
            }
            auto *att = actor->GetComponent<SocketAttachmentComponent>();
            if (att == nullptr || !att->IsEnabled()) {
                continue;
            }
            auto *tr = actor->GetComponent<TransformComponent>();
            if (tr == nullptr) {
                att->SetLastDiagnostic(AnimationStatus::Error(AnimationError::InvalidSocket, "attached actor has no TransformComponent"));
                continue;
            }

            Actor *target = nullptr;
            if (att->GetTargetActor()) {
                target = world.GetActorByUuid(att->GetTargetActor());
            } else if (auto *parentTr = tr->GetParent()) {
                target = parentTr->GetActor();
            }

            if (target == nullptr) {
                att->SetLastDiagnostic(AnimationStatus::Error(AnimationError::InvalidSocket, "attachment target actor not found"));
                continue;
            }
            if (target == actor) {
                att->SetLastDiagnostic(AnimationStatus::Error(AnimationError::CycleDetected, "actor cannot attach to itself"));
                continue;
            }

            Entry e;
            e.actor              = actor;
            e.attachment         = att;
            e.transform          = tr;
            e.target             = target;
            e.isParentedToTarget = (tr->GetParent() != nullptr && tr->GetParent()->GetActor() == target);
            actorToEntry[actor->GetUuid()] = entries.size();
            entries.push_back(e);
        }

        if (entries.empty()) {
            return 0u;
        }

        // Kahn's topological sort grouped into BFS depth waves so all independent attachments in a wave
        // commit via one batched PreparedTransformUpdates while chained attachments observe updated parents.
        const size_t n = entries.size();
        inDegree.assign(n, 0u);
        if (dependents.size() < n) {
            dependents.resize(n);
        }
        for (size_t i = 0; i < n; ++i) {
            dependents[i].clear();
        }

        auto addDepEdge = [&](size_t prereqIdx, size_t childIdx) {
            if (prereqIdx == childIdx) {
                return;
            }
            auto &list = dependents[prereqIdx];
            if (std::find(list.begin(), list.end(), childIdx) == list.end()) {
                list.push_back(childIdx);
                ++inDegree[childIdx];
            }
        };

        for (size_t i = 0; i < n; ++i) {
            // Walk target actor and its transform ancestors so world-matrix reads always see committed parents.
            const Actor *walkTarget = entries[i].target;
            uint32_t     hops       = 0;
            while (walkTarget != nullptr && hops < 64u) {
                const auto it = actorToEntry.find(walkTarget->GetUuid());
                if (it != actorToEntry.end()) {
                    addDepEdge(it->second, i);
                }
                const auto *tTr = walkTarget->GetComponent<TransformComponent>();
                const auto *pTr = tTr ? tTr->GetParent() : nullptr;
                walkTarget      = pTr ? pTr->GetActor() : nullptr;
                ++hops;
            }
            // Also depend on any attached transform ancestor of entries[i].actor when computing parentInvW.
            const auto *pTr = entries[i].transform ? entries[i].transform->GetParent() : nullptr;
            hops            = 0;
            while (pTr != nullptr && hops < 64u) {
                const Actor *pActor = pTr->GetActor();
                if (pActor != nullptr) {
                    const auto it = actorToEntry.find(pActor->GetUuid());
                    if (it != actorToEntry.end()) {
                        addDepEdge(it->second, i);
                    }
                }
                pTr = pTr->GetParent();
                ++hops;
            }
        }

        currentWave.clear();
        for (size_t i = 0; i < n; ++i) {
            if (inDegree[i] == 0u) {
                currentWave.push_back(i);
            }
        }

        auto resolveModelMatrix = [&](const Entry &e, Matrix4 &outModel, AnimationStatus &outStatus) -> bool {
            const std::string &targetNameStr = e.attachment->GetTargetName();
            if (targetNameStr.empty()) {
                outStatus = AnimationStatus::Error(AnimationError::InvalidSocket, "attachment targetName is empty");
                return false;
            }

            AttachmentTargetPoseView view;
            const Uuid               targetId = e.target->GetUuid();
            const AttachmentTargetKind kind   = e.attachment->GetTargetKind();
            if (lookupPose && lookupPose(targetId, view) && view.skeleton != nullptr) {
                const bool useFastPath = (kind == AttachmentTargetKind::Bone) || !view.hasDynamicSockets;
                if (useFastPath) {
                    const std::vector<Matrix4> *models = view.models;
                    if (models == nullptr || models->size() != view.skeleton->GetNumBones()) {
                        view.skeleton->GetRefPos()->ToModelMatrices(refFallback, Transform::GetIdentity());
                        models = &refFallback;
                    }

                    const Uuid cacheKey = e.attachment->GetAttachmentId() ? e.attachment->GetAttachmentId() : e.actor->GetUuid();
                    auto      &cached   = bindingCache[cacheKey];
                    const bool cacheHit = (cached.targetActor == targetId && cached.targetKind == kind &&
                                           cached.skeletonLayout == view.skeletonLayout &&
                                           cached.skeletonSocketRevision == view.skeletonSocketRevision &&
                                           cached.dynamicSocketVersion == view.dynamicSocketVersion &&
                                           cached.targetName == targetNameStr);
                    cached.seenStamp = cacheStamp;

                    if (!cacheHit) {
                        cached.targetActor            = targetId;
                        cached.targetKind             = kind;
                        cached.targetName             = targetNameStr;
                        cached.skeletonLayout         = view.skeletonLayout;
                        cached.skeletonSocketRevision = view.skeletonSocketRevision;
                        cached.dynamicSocketVersion   = view.dynamicSocketVersion;
                        cached.boneIndex              = INVALID_BONE_ID;
                        cached.socketIndex            = UINT32_MAX;

                        const Name nm(targetNameStr.c_str());
                        if (kind == AttachmentTargetKind::Bone) {
                            cached.boneIndex = view.skeleton->FindBoneIndex(nm);
                        } else {
                            const auto &sockets = view.skeleton->GetSockets();
                            for (uint32_t si = 0; si < static_cast<uint32_t>(sockets.size()); ++si) {
                                if (sockets[si].name == nm) {
                                    cached.socketIndex = si;
                                    break;
                                }
                            }
                        }
                    }

                    if (kind == AttachmentTargetKind::Bone) {
                        if (cached.boneIndex != INVALID_BONE_ID && cached.boneIndex < models->size()) {
                            outModel  = (*models)[cached.boneIndex];
                            outStatus = AnimationStatus::Ok();
                            return true;
                        }
                        outStatus = AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone not found: " + targetNameStr);
                        return false;
                    }
                    const auto &sockets = view.skeleton->GetSockets();
                    if (cached.socketIndex < sockets.size()) {
                        outModel  = Skeleton::EvaluateSocketMatrix(sockets[cached.socketIndex], *models);
                        outStatus = AnimationStatus::Ok();
                        return true;
                    }
                    outStatus = AnimationStatus::Error(AnimationError::InvalidSocket, "socket not found: " + targetNameStr);
                    return false;
                }
            }

            // Fallback path for dynamic sockets or missing target bindings.
            const Name targetName(targetNameStr.c_str());
            const AnimationSocketTransformResult query =
                (kind == AttachmentTargetKind::Socket)
                    ? fallbackQuery.QuerySocketTransform(&world, targetId, targetName)
                    : fallbackQuery.QueryBoneTransform(&world, targetId, targetName);
            outStatus = query.status;
            if (!query.status) {
                return false;
            }
            outModel = query.modelMatrix;
            return true;
        };

        uint32_t resolvedCount = 0;
        size_t   visitedCount  = 0;

        while (!currentWave.empty()) {
            waveUpdates.clear();
            waveEntryIndices.clear();
            waveUpdates.reserve(currentWave.size());
            waveEntryIndices.reserve(currentWave.size());
            nextWave.clear();

            for (const size_t idx : currentWave) {
                ++visitedCount;
                for (const size_t dep : dependents[idx]) {
                    if (--inDegree[dep] == 0u) {
                        nextWave.push_back(dep);
                    }
                }

                const auto &e = entries[idx];
                Matrix4         modelMat = Matrix4::Identity();
                AnimationStatus queryStatus;
                Matrix4         desiredLocalMat = Matrix4::Identity();
                if (!resolveModelMatrix(e, modelMat, queryStatus)) {
                    e.attachment->SetLastDiagnostic(queryStatus);
                    if (e.attachment->GetMissingPolicy() == AttachmentMissingPolicy::SnapToTargetRoot) {
                        desiredLocalMat = e.attachment->GetLocalOffset().ToMatrix();
                    } else {
                        continue;
                    }
                } else {
                    e.attachment->SetLastDiagnostic(AnimationStatus::Ok());
                    const Matrix4 baseModel = ApplySocketScaleRule(modelMat, e.attachment->GetScaleRule());
                    desiredLocalMat         = baseModel * e.attachment->GetLocalOffset().ToMatrix();
                }

                Transform localTarget;
                if (e.isParentedToTarget) {
                    if (!DecomposeModelMatrix(desiredLocalMat, localTarget)) {
                        e.attachment->SetLastDiagnostic(
                            AnimationStatus::Error(AnimationError::InvalidSocket, "singular socket matrix cannot decompose to Transform"));
                        continue;
                    }
                } else {
                    const auto   *targetTr   = e.target->GetComponent<TransformComponent>();
                    const Matrix4 targetW    = targetTr ? targetTr->GetWorldMatrix() : Matrix4::Identity();
                    const Matrix4 desiredW   = targetW * desiredLocalMat;
                    Matrix4       parentInvW = Matrix4::Identity();
                    if (auto *pTr = e.transform->GetParent()) {
                        const Matrix4 pw = pTr->GetWorldMatrix();
                        if (std::abs(pw.Determinant()) <= 1e-8f) {
                            e.attachment->SetLastDiagnostic(
                                AnimationStatus::Error(AnimationError::InvalidSocket, "singular parent world matrix"));
                            continue;
                        }
                        parentInvW = pw.Inverse();
                    }
                    if (!DecomposeModelMatrix(parentInvW * desiredW, localTarget)) {
                        e.attachment->SetLastDiagnostic(
                            AnimationStatus::Error(AnimationError::InvalidSocket, "singular world attachment matrix"));
                        continue;
                    }
                }

                waveUpdates.push_back(TransformUpdate{e.transform, localTarget});
                waveEntryIndices.push_back(idx);
            }

            if (!waveUpdates.empty()) {
                PreparedTransformUpdates prepared;
                std::string              err;
                if (PreparedTransformUpdates::Prepare(waveUpdates, prepared, err) && prepared.Check(err)) {
                    prepared.Commit();
                    prepared.Notify();
                    resolvedCount += static_cast<uint32_t>(waveUpdates.size());
                } else {
                    // Isolate any single failing transform so healthy peers in the same wave still commit.
                    for (size_t k = 0; k < waveUpdates.size(); ++k) {
                        PreparedTransformUpdates single;
                        std::string              singleErr;
                        if (PreparedTransformUpdates::Prepare(std::span<const TransformUpdate>(&waveUpdates[k], 1), single, singleErr) &&
                            single.Check(singleErr)) {
                            single.Commit();
                            single.Notify();
                            ++resolvedCount;
                        } else {
                            entries[waveEntryIndices[k]].attachment->SetLastDiagnostic(
                                AnimationStatus::Error(AnimationError::InvalidSocket, singleErr));
                        }
                    }
                }
            }

            currentWave.swap(nextWave);
        }

        // Mark any cyclic attachment nodes explicitly.
        if (visitedCount < n) {
            for (size_t i = 0; i < n; ++i) {
                if (inDegree[i] > 0u) {
                    entries[i].attachment->SetLastDiagnostic(
                        AnimationStatus::Error(AnimationError::CycleDetected, "socket attachment cycle detected"));
                }
            }
        }

        // Prune stale cache entries from detached attachments.
        if (bindingCache.size() > entries.size() + 32u) {
            for (auto it = bindingCache.begin(); it != bindingCache.end();) {
                if (it->second.seenStamp != cacheStamp) {
                    it = bindingCache.erase(it);
                } else {
                    ++it;
                }
            }
        }

        return resolvedCount;
    }

} // namespace sky::animation
