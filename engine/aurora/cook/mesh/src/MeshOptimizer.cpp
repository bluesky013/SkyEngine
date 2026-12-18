//
// MeshOptimizer (see MeshOptimizer.h).
//

#include <aurora/cook/mesh/MeshOptimizer.h>

#include <aurora/rhi/Core.h>
#include <core/logger/Logger.h>

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>

static const char *TAG = "AuroraMeshCook";

namespace sky::aurora::cook {

    MeshCookStatus MeshOptimizer::DoWork()
    {
        if (!payload.mesh) {
            return {MeshCookError::InvalidData, "missing mesh optimizer input"};
        }
        auto &mesh = *payload.mesh;
        if (const auto status = ValidateCookedMesh(mesh); !status) {
            return status;
        }
        const uint32_t srcVertexCount = mesh.vertexCount;

        const bool            srcU16     = mesh.indexType == static_cast<uint32_t>(IndexType::U16);
        const size_t          indexCount = mesh.indexCount;
        std::vector<uint32_t> indices(indexCount);
        if (srcU16) {
            const auto *src = reinterpret_cast<const uint16_t *>(mesh.indexData.data());
            for (size_t i = 0; i < indexCount; ++i) {
                indices[i] = src[i];
            }
        } else {
            std::memcpy(indices.data(), mesh.indexData.data(), indexCount * sizeof(uint32_t));
        }

        std::vector<uint32_t> optimized(indexCount);
        const float          *positions = reinterpret_cast<const float *>(mesh.vertexData.data());
        for (const auto &sub : mesh.subMeshes) {
            auto *destination = optimized.data() + sub.indexOffset;
            meshopt_optimizeVertexCache(destination, indices.data() + sub.indexOffset, sub.indexCount, mesh.vertexCount);
            meshopt_optimizeOverdraw(destination, destination, sub.indexCount, positions, mesh.vertexCount, mesh.vertexStride, 1.05f);
        }

        std::vector<uint8_t> vertices(mesh.vertexData.size());
        const size_t         vertexCount =
            meshopt_optimizeVertexFetch(vertices.data(), optimized.data(), indexCount, mesh.vertexData.data(), mesh.vertexCount, mesh.vertexStride);

        const bool dstU16 = vertexCount < 65536;
        mesh.vertexData   = std::move(vertices);
        mesh.vertexData.resize(vertexCount * mesh.vertexStride);
        mesh.vertexCount = static_cast<uint32_t>(vertexCount);
        mesh.indexType   = dstU16 ? static_cast<uint32_t>(IndexType::U16) : static_cast<uint32_t>(IndexType::U32);
        mesh.indexData.resize(indexCount * (dstU16 ? 2 : 4));
        if (dstU16) {
            auto *dst = reinterpret_cast<uint16_t *>(mesh.indexData.data());
            for (size_t i = 0; i < indexCount; ++i) {
                dst[i] = static_cast<uint16_t>(optimized[i]);
            }
        } else {
            std::memcpy(mesh.indexData.data(), optimized.data(), indexCount * sizeof(uint32_t));
        }

        LOG_I(TAG, "optimized mesh: %u -> %u vertices", srcVertexCount, mesh.vertexCount);
        if (const auto status = RefreshMeshBounds(mesh); !status) {
            return status;
        }
        mesh.extraLods.clear();
        if (payload.config && payload.config->lodLevels > 1 && payload.config->lodLevels <= MeshAssetData::MAX_EXTRA_LODS + 1) {
            const auto &cfg    = *payload.config;
            const auto  extent = (mesh.bounds.max - mesh.bounds.min) * 0.5f;
            const float radius = std::max(0.5f, std::sqrt(extent.x * extent.x + extent.y * extent.y + extent.z * extent.z));
            const float *optPos = reinterpret_cast<const float *>(mesh.vertexData.data());

            std::vector<uint32_t>        prevIndices = optimized;
            std::vector<MeshSubMeshData> prevSubs    = mesh.subMeshes;
            uint32_t                     prevTotal   = static_cast<uint32_t>(optimized.size());

            for (uint32_t level = 1; level < cfg.lodLevels; ++level) {
                const float ratio = std::pow(cfg.lodTargetRatio, static_cast<float>(level));
                const float error = std::min(1.0f, cfg.lodTargetError * static_cast<float>(level));

                std::vector<uint32_t>        lodIndices;
                std::vector<MeshSubMeshData> lodSubs;
                lodSubs.reserve(mesh.subMeshes.size());

                for (size_t s = 0; s < mesh.subMeshes.size(); ++s) {
                    const auto  &baseSub     = mesh.subMeshes[s];
                    const auto  &prevSub     = prevSubs[s];
                    const size_t targetTris  = std::max<size_t>(1, static_cast<size_t>(std::floor(double(baseSub.indexCount / 3) * double(ratio))));
                    const size_t targetCount = targetTris * 3;

                    std::vector<uint32_t> simplified(prevSub.indexCount);
                    size_t                resultCount = 0;
                    if (prevSub.indexCount > targetCount) {
                        resultCount = meshopt_simplify(simplified.data(), prevIndices.data() + prevSub.indexOffset, prevSub.indexCount, optPos,
                                                       mesh.vertexCount, mesh.vertexStride, targetCount, error);
                    }
                    if (resultCount < 3 || resultCount % 3 != 0) {
                        simplified.assign(prevIndices.begin() + prevSub.indexOffset, prevIndices.begin() + prevSub.indexOffset + prevSub.indexCount);
                        resultCount = prevSub.indexCount;
                    } else {
                        simplified.resize(resultCount);
                        std::vector<uint32_t> reordered(resultCount);
                        meshopt_optimizeVertexCache(reordered.data(), simplified.data(), resultCount, mesh.vertexCount);
                        meshopt_optimizeOverdraw(reordered.data(), reordered.data(), resultCount, optPos, mesh.vertexCount, mesh.vertexStride, 1.05f);
                        simplified = std::move(reordered);
                    }

                    MeshSubMeshData sub{};
                    sub.indexOffset   = static_cast<uint32_t>(lodIndices.size());
                    sub.indexCount    = static_cast<uint32_t>(resultCount);
                    sub.materialIndex = baseSub.materialIndex;
                    lodSubs.push_back(sub);
                    lodIndices.insert(lodIndices.end(), simplified.begin(), simplified.end());
                }

                if (lodIndices.size() >= prevTotal) {
                    break;
                }
                CookedMeshLod cookedLod;
                cookedLod.distance   = std::max(1.0f, radius * cfg.lodDistanceScale * std::pow(2.0f, static_cast<float>(level - 1)));
                cookedLod.indexCount = static_cast<uint32_t>(lodIndices.size());
                cookedLod.subMeshes  = lodSubs;
                cookedLod.indexData.resize(lodIndices.size() * (dstU16 ? 2 : 4));
                if (dstU16) {
                    auto *dst = reinterpret_cast<uint16_t *>(cookedLod.indexData.data());
                    for (size_t i = 0; i < lodIndices.size(); ++i) {
                        dst[i] = static_cast<uint16_t>(lodIndices[i]);
                    }
                } else {
                    std::memcpy(cookedLod.indexData.data(), lodIndices.data(), lodIndices.size() * sizeof(uint32_t));
                }
                LOG_I(TAG, "generated mesh LOD %u: %u -> %u tris (dist=%.1fm)", level, prevTotal / 3, cookedLod.indexCount / 3, cookedLod.distance);
                prevTotal   = cookedLod.indexCount;
                prevIndices = std::move(lodIndices);
                prevSubs    = std::move(lodSubs);
                mesh.extraLods.push_back(std::move(cookedLod));
            }
        }
        return ValidateCookedMesh(mesh);
    }

} // namespace sky::aurora::cook
