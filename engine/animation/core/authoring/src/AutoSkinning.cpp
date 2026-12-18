#include <animation/authoring/AutoSkinning.h>

#include <animation/core/AnimationMath.h>
#include <animation/core/Skeleton.h>
#include <animation/core/AnimationPose.h>
#include <core/async/ThreadPool.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <queue>
#include <unordered_map>

namespace sky::animation {

    namespace {
        constexpr uint32_t kMaxAutoSkinVertices = 250000u;

        struct BoneSegment {
            Vector3 start  = VEC3_ZERO;
            Vector3 end    = VEC3_ZERO;
            float   radius = 0.15f;
            float   power  = 2.5f;
            bool    hasLen = false;
        };

        float DistPointToSegmentSq(const Vector3 &p, const Vector3 &a, const Vector3 &b) noexcept
        {
            const Vector3 ab    = b - a;
            const float   lenSq = ab.Dot(ab);
            if (lenSq < 1e-10f) {
                const Vector3 d = p - a;
                return d.Dot(d);
            }
            const float   t = std::clamp((p - a).Dot(ab) / lenSq, 0.f, 1.f);
            const Vector3 c = a + ab * t;
            const Vector3 d = p - c;
            return d.Dot(d);
        }

        void TruncateAndNormalize4(const std::vector<std::pair<uint8_t, float>> &raw, VertexSkinInfluence &out, uint8_t fallbackBone) noexcept
        {
            std::array<std::pair<uint8_t, float>, 4> top{{{0, 0.f}, {0, 0.f}, {0, 0.f}, {0, 0.f}}};
            for (const auto &[bone, w] : raw) {
                if (!std::isfinite(w) || w <= 1e-6f) {
                    continue;
                }
                for (size_t k = 0; k < 4; ++k) {
                    if (w > top[k].second) {
                        for (size_t s = 3; s > k; --s) {
                            top[s] = top[s - 1];
                        }
                        top[k] = {bone, w};
                        break;
                    }
                }
            }

            float sum = top[0].second + top[1].second + top[2].second + top[3].second;
            if (sum <= 1e-6f) {
                out.joints  = {fallbackBone, 0, 0, 0};
                out.weights = {1.f, 0.f, 0.f, 0.f};
                return;
            }
            for (size_t k = 0; k < 4; ++k) {
                const float nw = top[k].second / sum;
                if (nw > 1e-6f) {
                    out.joints[k]  = top[k].first;
                    out.weights[k] = nw;
                } else {
                    out.joints[k]  = 0;
                    out.weights[k] = 0.f;
                }
            }
            // Re-normalize after dropping tiny lanes.
            const float finalSum = out.weights[0] + out.weights[1] + out.weights[2] + out.weights[3];
            if (finalSum > 1e-6f) {
                for (float &w : out.weights) {
                    w /= finalSum;
                }
            } else {
                out.joints  = {fallbackBone, 0, 0, 0};
                out.weights = {1.f, 0.f, 0.f, 0.f};
            }
        }

        std::string FindMirrorBoneName(const std::string &name)
        {
            auto replaceSuffix = [&](const char *from, const char *to, std::string &out) -> bool {
                const size_t flen = std::char_traits<char>::length(from);
                if (name.size() >= flen && name.compare(name.size() - flen, flen, from) == 0) {
                    out = name.substr(0, name.size() - flen) + to;
                    return true;
                }
                return false;
            };
            auto replacePrefix = [&](const char *from, const char *to, std::string &out) -> bool {
                const size_t flen = std::char_traits<char>::length(from);
                if (name.size() >= flen && name.compare(0, flen, from) == 0) {
                    out = std::string(to) + name.substr(flen);
                    return true;
                }
                return false;
            };
            std::string mirrored;
            if (replaceSuffix("_L", "_R", mirrored) || replaceSuffix("_R", "_L", mirrored) ||
                replaceSuffix(".L", ".R", mirrored) || replaceSuffix(".R", ".L", mirrored) ||
                replacePrefix("Left", "Right", mirrored) || replacePrefix("Right", "Left", mirrored)) {
                return mirrored;
            }
            return name;
        }
    } // namespace

    const char *SkinSolverModeToString(SkinSolverMode mode) noexcept
    {
        switch (mode) {
        case SkinSolverMode::RigidPart:     return "rigid_parts";
        case SkinSolverMode::BoneCapsule:   return "bone_capsule";
        case SkinSolverMode::GeodesicVoxel: return "geodesic_voxel";
        case SkinSolverMode::END:           break;
        }
        return "unknown";
    }

    bool ParseSkinSolverMode(std::string_view text, SkinSolverMode &out) noexcept
    {
        if (text == "rigid_parts" || text == "RigidPart") {
            out = SkinSolverMode::RigidPart;
            return true;
        }
        if (text == "bone_capsule" || text == "BoneCapsule") {
            out = SkinSolverMode::BoneCapsule;
            return true;
        }
        if (text == "geodesic_voxel" || text == "GeodesicVoxel") {
            out = SkinSolverMode::GeodesicVoxel;
            return true;
        }
        return false;
    }

    AnimationStatus ComputeAutoSkinning(const AutoSkinningInput    &mesh,
                                        const Skeleton             &skeleton,
                                        const AutoSkinningSettings &settings,
                                        AutoSkinningResult         &out,
                                        ThreadPool                 *pool)
    {
        if (!IsValidSkinSolverMode(static_cast<uint32_t>(settings.mode))) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid AutoSkinning solver mode");
        }
        if (!std::isfinite(settings.defaultRadius) || settings.defaultRadius <= 0.f ||
            !std::isfinite(settings.falloffPower) || settings.falloffPower <= 0.f ||
            !std::isfinite(settings.smoothingStrength) || settings.smoothingStrength < 0.f || settings.smoothingStrength > 1.f) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, "AutoSkinning settings contain invalid radius/falloff/smoothing");
        }
        const size_t numVerts = mesh.positions.size();
        const size_t numBones = skeleton.GetNumBones();
        if (numVerts == 0 || numVerts > kMaxAutoSkinVertices) {
            return AnimationStatus::Error(AnimationError::BudgetExceeded, "AutoSkinning requires 1..250000 vertices");
        }
        if (numBones == 0 || numBones > ANIM_MAX_BONE || !skeleton.GetRefPos()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "AutoSkinning requires 1..256 bones");
        }
        for (const auto &p : mesh.positions) {
            if (!IsFiniteVec3(p)) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "mesh vertex position is non-finite");
            }
        }
        if (!mesh.vertexPartIds.empty() && mesh.vertexPartIds.size() != numVerts) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, "vertexPartIds count must match vertex count");
        }

        // Compute model-space reference bone matrices and exact inverse bind matrices.
        AutoSkinningResult   result;
        std::vector<Matrix4> refModels;
        if (const auto s = skeleton.GetRefPos()->ToModelMatrices(refModels, Transform::GetIdentity()); !s) {
            return s;
        }
        result.inverseBindMatrices.resize(numBones);
        for (size_t b = 0; b < numBones; ++b) {
            if (std::abs(refModels[b].Determinant()) < 1e-8f) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "singular reference bone matrix");
            }
            result.inverseBindMatrices[b] = refModels[b].Inverse();
        }

        // Build bone segments (start = joint position, end = average child position or explicit tip).
        std::unordered_map<BoneIndex, const SkinBoneEnvelope *> envByBone;
        for (const auto &env : settings.envelopes) {
            if (!std::isfinite(env.radius) || env.radius <= 0.f ||
                !std::isfinite(env.falloff) || env.falloff <= 0.f || !IsFiniteVec3(env.tipOffset)) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "envelope contains non-finite or non-positive parameters");
            }
            const BoneIndex bi = skeleton.FindBoneIndex(Name(env.boneName.c_str()));
            if (bi == INVALID_BONE_ID) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "envelope references unknown bone: " + env.boneName);
            }
            envByBone[bi] = &env;
        }

        std::vector<BoneSegment> segments(numBones);
        for (size_t b = 0; b < numBones; ++b) {
            const Bone *bone = skeleton.GetBoneByIndex(static_cast<BoneIndex>(b));
            Vector3     head{refModels[b][3][0], refModels[b][3][1], refModels[b][3][2]};
            Vector3     tail = head;
            bool        hasLen = false;

            const auto envIt = envByBone.find(static_cast<BoneIndex>(b));
            if (envIt != envByBone.end() && envIt->second->tipOffset.Length() > 1e-5f) {
                const Vector4 worldTip = refModels[b] * Vector4(envIt->second->tipOffset.x, envIt->second->tipOffset.y, envIt->second->tipOffset.z, 1.f);
                tail                   = Vector3{worldTip.x, worldTip.y, worldTip.z};
                hasLen                 = true;
            } else if (!bone->children.empty()) {
                Vector3 avg = VEC3_ZERO;
                for (const BoneIndex ch : bone->children) {
                    avg = avg + Vector3{refModels[ch][3][0], refModels[ch][3][1], refModels[ch][3][2]};
                }
                tail   = avg / static_cast<float>(bone->children.size());
                hasLen = ((tail - head).Length() > 1e-5f);
            } else if (bone->parent != INVALID_BONE_ID) {
                const Vector3 pPos = Vector3{refModels[bone->parent][3][0], refModels[bone->parent][3][1], refModels[bone->parent][3][2]};
                const Vector3 ext  = head - pPos;
                if (ext.Length() > 1e-5f) {
                    tail   = head + ext * 0.35f;
                    hasLen = true;
                }
            }

            segments[b].start  = head;
            segments[b].end    = tail;
            segments[b].hasLen = hasLen;
            segments[b].radius = std::max(1e-4f, envIt != envByBone.end() ? envIt->second->radius : settings.defaultRadius);
            segments[b].power  = std::max(0.25f, envIt != envByBone.end() ? envIt->second->falloff : settings.falloffPower);
        }

        // Resolve partName -> boneIndex map.
        std::vector<BoneIndex> partToBone(mesh.partNames.size(), INVALID_BONE_ID);
        for (const auto &pb : settings.partBindings) {
            const BoneIndex bi = skeleton.FindBoneIndex(Name(pb.boneName.c_str()));
            if (bi == INVALID_BONE_ID) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "partBinding references unknown bone: " + pb.boneName);
            }
            for (size_t p = 0; p < mesh.partNames.size(); ++p) {
                if (mesh.partNames[p] == pb.partName) {
                    partToBone[p] = bi;
                }
            }
        }
        // Implicit exact partName == boneName matching when not explicitly mapped.
        for (size_t p = 0; p < mesh.partNames.size(); ++p) {
            if (partToBone[p] == INVALID_BONE_ID) {
                const BoneIndex bi = skeleton.FindBoneIndex(Name(mesh.partNames[p].c_str()));
                if (bi != INVALID_BONE_ID) {
                    partToBone[p] = bi;
                }
            }
        }

        // Build vertex adjacency graph for GeodesicVoxel heat diffusion and Laplacian smoothing.
        std::vector<std::vector<uint32_t>> adjacency;
        const bool needAdjacency = (settings.mode == SkinSolverMode::GeodesicVoxel || settings.smoothingIterations > 0) && mesh.indices.size() >= 3;
        if (needAdjacency) {
            adjacency.resize(numVerts);
            auto addEdge = [&](uint32_t u, uint32_t v) {
                if (u < numVerts && v < numVerts && u != v) {
                    adjacency[u].push_back(v);
                    adjacency[v].push_back(u);
                }
            };
            for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                const uint32_t i0 = mesh.indices[i];
                const uint32_t i1 = mesh.indices[i + 1];
                const uint32_t i2 = mesh.indices[i + 2];
                addEdge(i0, i1);
                addEdge(i1, i2);
                addEdge(i2, i0);
            }
            for (auto &nbrs : adjacency) {
                std::sort(nbrs.begin(), nbrs.end());
                nbrs.erase(std::unique(nbrs.begin(), nbrs.end()), nbrs.end());
            }
        }

        result.influences.resize(numVerts);
        std::vector<uint8_t> fallbackFlags(numVerts, 0);

        // Geodesic topological distance per bone (prevents cross-limb air-gap bleeding between legs/arms).
        std::vector<std::vector<float>> geodesicDists;
        if (settings.mode == SkinSolverMode::GeodesicVoxel && needAdjacency) {
            geodesicDists.assign(numBones, std::vector<float>(numVerts, std::numeric_limits<float>::infinity()));
            auto solveBoneGeodesic = [&](size_t b) {
                auto &dist = geodesicDists[b];
                // Seed vertices closest to bone segment (top seeds within capsule radius or single closest vertex).
                using QueueItem = std::pair<float, uint32_t>;
                std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> pq;
                uint32_t closestVert = 0;
                float    closestDist = std::numeric_limits<float>::infinity();
                const float seedThresh = segments[b].radius * 1.15f;
                for (uint32_t v = 0; v < static_cast<uint32_t>(numVerts); ++v) {
                    const float d = std::sqrt(DistPointToSegmentSq(mesh.positions[v], segments[b].start, segments[b].end));
                    if (d < closestDist) {
                        closestDist = d;
                        closestVert = v;
                    }
                    if (d <= seedThresh) {
                        dist[v] = d;
                        pq.emplace(d, v);
                    }
                }
                if (pq.empty()) {
                    dist[closestVert] = closestDist;
                    pq.emplace(closestDist, closestVert);
                }
                while (!pq.empty()) {
                    const auto [curD, u] = pq.top();
                    pq.pop();
                    if (curD > dist[u]) {
                        continue;
                    }
                    for (const uint32_t w : adjacency[u]) {
                        const float edgeLen = (mesh.positions[w] - mesh.positions[u]).Length();
                        const float nd      = curD + edgeLen;
                        if (nd < dist[w]) {
                            dist[w] = nd;
                            pq.emplace(nd, w);
                        }
                    }
                }
            };

            if (pool != nullptr && numBones > 2) {
                pool->Parallel(static_cast<uint32_t>(numBones), [&](uint32_t b, uint32_t, ThreadContext &) { solveBoneGeodesic(b); }).wait();
            } else {
                for (size_t b = 0; b < numBones; ++b) {
                    solveBoneGeodesic(b);
                }
            }
        }

        // Per-vertex weight computation (parallelizable across vertex chunks).
        auto evaluateVertexRange = [&](size_t beginV, size_t endV) {
            std::vector<std::pair<uint8_t, float>> accum;
            accum.reserve(numBones);

            for (size_t v = beginV; v < endV; ++v) {
                // 1. Rigid part match takes priority when bound.
                if (!mesh.vertexPartIds.empty()) {
                    const uint32_t pid = mesh.vertexPartIds[v];
                    if (pid < partToBone.size() && partToBone[pid] != INVALID_BONE_ID) {
                        result.influences[v].joints  = {static_cast<uint8_t>(partToBone[pid]), 0, 0, 0};
                        result.influences[v].weights = {1.f, 0.f, 0.f, 0.f};
                        continue;
                    }
                }

                // 2. Find nearest bone and compute mode-specific soft weights.
                accum.clear();
                uint8_t nearestBone = 0;
                float   nearestD    = std::numeric_limits<float>::infinity();
                const Vector3 &pos  = mesh.positions[v];

                for (size_t b = 0; b < numBones; ++b) {
                    const float euclidD = std::sqrt(DistPointToSegmentSq(pos, segments[b].start, segments[b].end));
                    const float d = (!geodesicDists.empty() && std::isfinite(geodesicDists[b][v])) ? geodesicDists[b][v] : euclidD;
                    if (d < nearestD) {
                        nearestD    = d;
                        nearestBone = static_cast<uint8_t>(b);
                    }
                    if (settings.mode != SkinSolverMode::RigidPart) {
                        const float normD = d / segments[b].radius;
                        const float w     = 1.f / (std::pow(normD + 0.05f, segments[b].power));
                        accum.emplace_back(static_cast<uint8_t>(b), w);
                    }
                }

                if (settings.mode == SkinSolverMode::RigidPart) {
                    result.influences[v].joints  = {nearestBone, 0, 0, 0};
                    result.influences[v].weights = {1.f, 0.f, 0.f, 0.f};
                    fallbackFlags[v]             = 1;
                } else {
                    TruncateAndNormalize4(accum, result.influences[v], nearestBone);
                }
            }
        };

        if (pool != nullptr && numVerts >= 1024) {
            constexpr size_t kChunk    = 512;
            const uint32_t   numChunks = static_cast<uint32_t>((numVerts + kChunk - 1) / kChunk);
            pool->Parallel(numChunks, [&](uint32_t chunkIdx, uint32_t, ThreadContext &) {
                    const size_t start = static_cast<size_t>(chunkIdx) * kChunk;
                    const size_t end   = std::min(numVerts, start + kChunk);
                    evaluateVertexRange(start, end);
                })
                .wait();
        } else {
            evaluateVertexRange(0, numVerts);
        }

        // Laplacian mesh weight smoothing (skip for RigidPart mode).
        if (settings.mode != SkinSolverMode::RigidPart && settings.smoothingIterations > 0 && needAdjacency) {
            const float                            strength = std::clamp(settings.smoothingStrength, 0.f, 1.f);
            std::vector<VertexSkinInfluence>       next(numVerts);
            std::vector<float>                     dense(numBones, 0.f);
            std::vector<std::pair<uint8_t, float>> sparse;
            sparse.reserve(16);

            for (uint32_t iter = 0; iter < std::min(settings.smoothingIterations, 16u); ++iter) {
                for (size_t v = 0; v < numVerts; ++v) {
                    if (adjacency[v].empty()) {
                        next[v] = result.influences[v];
                        continue;
                    }
                    std::fill(dense.begin(), dense.end(), 0.f);
                    for (size_t k = 0; k < 4; ++k) {
                        if (result.influences[v].weights[k] > 0.f) {
                            dense[result.influences[v].joints[k]] += result.influences[v].weights[k] * (1.f - strength);
                        }
                    }
                    const float nbrScale = strength / static_cast<float>(adjacency[v].size());
                    for (const uint32_t nIdx : adjacency[v]) {
                        for (size_t k = 0; k < 4; ++k) {
                            if (result.influences[nIdx].weights[k] > 0.f) {
                                dense[result.influences[nIdx].joints[k]] += result.influences[nIdx].weights[k] * nbrScale;
                            }
                        }
                    }
                    sparse.clear();
                    for (size_t b = 0; b < numBones; ++b) {
                        if (dense[b] > 1e-5f) {
                            sparse.emplace_back(static_cast<uint8_t>(b), dense[b]);
                        }
                    }
                    TruncateAndNormalize4(sparse, next[v], result.influences[v].joints[0]);
                }
                result.influences.swap(next);
            }
        }

        // Optional mirrorX symmetry using sorted +X sweep (O(V log V)) with mirrored bone names.
        if (settings.mirrorX) {
            std::vector<uint8_t> mirrorBone(numBones);
            for (size_t b = 0; b < numBones; ++b) {
                const std::string mirrored = FindMirrorBoneName(std::string(skeleton.GetBoneByIndex(static_cast<BoneIndex>(b))->name.GetStr()));
                const BoneIndex   mi       = skeleton.FindBoneIndex(Name(mirrored.c_str()));
                mirrorBone[b]              = static_cast<uint8_t>(mi != INVALID_BONE_ID ? mi : b);
            }
            std::vector<std::pair<float, uint32_t>> posVerts;
            posVerts.reserve(numVerts);
            for (uint32_t u = 0; u < static_cast<uint32_t>(numVerts); ++u) {
                if (mesh.positions[u].x >= -1e-4f) {
                    posVerts.emplace_back(mesh.positions[u].x, u);
                }
            }
            std::sort(posVerts.begin(), posVerts.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
            constexpr float kMirrorRadius   = 0.1f;
            constexpr float kMirrorRadiusSq = 1e-2f;
            for (size_t v = 0; v < numVerts; ++v) {
                if (mesh.positions[v].x >= -1e-4f) {
                    continue;
                }
                const Vector3 target{-mesh.positions[v].x, mesh.positions[v].y, mesh.positions[v].z};
                const auto    loIt = std::lower_bound(
                    posVerts.begin(), posVerts.end(), target.x - kMirrorRadius,
                    [](const auto &entry, float x) { return entry.first < x; });
                size_t bestSrc = v;
                float  bestSq  = kMirrorRadiusSq;
                for (auto it = loIt; it != posVerts.end() && it->first <= target.x + kMirrorRadius; ++it) {
                    const uint32_t u   = it->second;
                    const Vector3  d   = mesh.positions[u] - target;
                    const float    dSq = d.Dot(d);
                    if (dSq < bestSq) {
                        bestSq  = dSq;
                        bestSrc = u;
                    }
                }
                if (bestSrc != v && bestSq < kMirrorRadiusSq) {
                    VertexSkinInfluence inf = result.influences[bestSrc];
                    for (size_t k = 0; k < 4; ++k) {
                        if (inf.weights[k] > 0.f) {
                            inf.joints[k] = mirrorBone[inf.joints[k]];
                        }
                    }
                    result.influences[v] = inf;
                }
            }
        }

        // Apply explicit spatial / vertex-index overrides last so smoothing and mirroring never dilute authored pins.
        for (const auto &ov : settings.overrides) {
            if (!IsValidSkinOverrideKind(static_cast<uint32_t>(ov.kind))) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid weight override kind");
            }
            if (!std::isfinite(ov.weight) || ov.weight < 0.f || ov.weight > 1.f) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "weight override weight must be finite in [0, 1]");
            }
            if (ov.kind == SkinOverrideKind::SphereZone && (!IsFiniteVec3(ov.center) || !std::isfinite(ov.radius) || ov.radius < 0.f)) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "SphereZone override center/radius invalid");
            }
            const BoneIndex bi = skeleton.FindBoneIndex(Name(ov.boneName.c_str()));
            if (bi == INVALID_BONE_ID) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "weight override references unknown bone: " + ov.boneName);
            }
            const float ow = std::clamp(ov.weight, 0.f, 1.f);
            auto applyToVertex = [&](uint32_t v) {
                if (v >= numVerts) {
                    return;
                }
                std::vector<std::pair<uint8_t, float>> merged;
                if (ow > 1e-6f) {
                    merged.emplace_back(static_cast<uint8_t>(bi), ow);
                }
                uint8_t     fallbackBone = result.influences[v].joints[0];
                const float remScale     = 1.f - ow;
                if (remScale > 1e-5f) {
                    for (size_t k = 0; k < 4; ++k) {
                        if (result.influences[v].weights[k] > 1e-6f && result.influences[v].joints[k] != static_cast<uint8_t>(bi)) {
                            merged.emplace_back(result.influences[v].joints[k], result.influences[v].weights[k] * remScale);
                            if (fallbackBone == static_cast<uint8_t>(bi)) {
                                fallbackBone = result.influences[v].joints[k];
                            }
                        }
                    }
                }
                if (ow > 1e-6f) {
                    fallbackBone = static_cast<uint8_t>(bi);
                }
                TruncateAndNormalize4(merged, result.influences[v], fallbackBone);
                fallbackFlags[v] = 0;
            };
            if (ov.kind == SkinOverrideKind::SphereZone) {
                const float rSq = ov.radius * ov.radius;
                for (uint32_t v = 0; v < static_cast<uint32_t>(numVerts); ++v) {
                    const Vector3 d = mesh.positions[v] - ov.center;
                    if (d.Dot(d) <= rSq) {
                        applyToVertex(v);
                    }
                }
            } else {
                for (const uint32_t v : ov.vertices) {
                    applyToVertex(v);
                }
            }
        }

        // Populate diagnostics.
        result.diagnostics.vertexCount = static_cast<uint32_t>(numVerts);
        result.diagnostics.boneCount   = static_cast<uint32_t>(numBones);
        result.diagnostics.perBoneVertexCounts.assign(numBones, 0u);
        for (size_t v = 0; v < numVerts; ++v) {
            if (fallbackFlags[v]) {
                ++result.diagnostics.fallbackVertices;
            }
            const auto &inf     = result.influences[v];
            uint32_t    nonZero = 0;
            float       sumW    = 0.f;
            for (size_t k = 0; k < 4; ++k) {
                if (inf.weights[k] > 1e-6f) {
                    ++nonZero;
                    sumW += inf.weights[k];
                    ++result.diagnostics.perBoneVertexCounts[inf.joints[k]];
                }
            }
            if (nonZero > 1) {
                ++result.diagnostics.multiInfluenceVertices;
            }
            result.diagnostics.maxWeightSumError = std::max(result.diagnostics.maxWeightSumError, std::abs(sumW - 1.f));
        }

        out = std::move(result);
        return AnimationStatus::Ok();
    }

} // namespace sky::animation
