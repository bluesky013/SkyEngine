//
// HlodClusterBuilder (see HlodClusterBuilder.h).
//

#include <aurora/cook/lodgroup/HlodClusterBuilder.h>

#include <aurora/cook/mesh/MeshAssembler.h>
#include <aurora/cook/mesh/MeshAssetWriter.h>
#include <aurora/cook/mesh/MeshBuildConfig.h>
#include <aurora/cook/mesh/MeshOptimizer.h>
#include <aurora/rhi/Core.h>
#include <aurora/rhi/VertexSemantic.h>
#include <core/logger/Logger.h>

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <utility>

static const char *TAG = "AuroraHlodCook";

namespace sky::aurora::cook {

    namespace {

        bool IsFiniteVec3(const Vector3 &v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsFiniteMatrix(const Matrix4 &m)
        {
            for (const float v : m.v) {
                if (!std::isfinite(v)) {
                    return false;
                }
            }
            return std::isfinite(m.Determinant()) && m.Determinant() != 0.f;
        }

        Vector3 TransformPoint(const Matrix4 &m, const Vector3 &p)
        {
            const Vector4 r = m * Vector4{p.x, p.y, p.z, 1.f};
            return {r.x, r.y, r.z};
        }

        Matrix4 TransposeMatrix4(const Matrix4 &m)
        {
            Matrix4 r{};
            for (uint32_t c = 0; c < 4; ++c) {
                for (uint32_t row = 0; row < 4; ++row) {
                    r[c][row] = m[row][c];
                }
            }
            return r;
        }

        Vector3 TransformNormal(const Matrix4 &normalMatrix, const Vector3 &n)
        {
            const Vector4 r = normalMatrix * Vector4{n.x, n.y, n.z, 0.f};
            Vector3       out{r.x, r.y, r.z};
            const float   lenSq = out.x * out.x + out.y * out.y + out.z * out.z;
            if (std::isfinite(lenSq) && lenSq > 1e-12f) {
                out /= std::sqrt(lenSq);
                return out;
            }
            return {0.f, 1.f, 0.f};
        }

        struct ProxyVertex {
            float px, py, pz;
            float nx, ny, nz;
            float u, v;
            float r, g, b, a;
        };
        static_assert(sizeof(ProxyVertex) == 48);

        MeshCookStatus BuildSingleCluster(int32_t                           gridX,
                                          int32_t                           gridZ,
                                          std::span<const HlodSourceMesh>   allItems,
                                          std::span<const size_t>           itemIndices,
                                          const AABB                       &worldBounds,
                                          const HlodBuildConfig            &config,
                                          HlodClusterProxy                 &outProxy)
        {
            const Vector3 origin = (worldBounds.min + worldBounds.max) * 0.5f;

            // Group merged triangles by material slot (1 merged slot when mergeMaterials=true).
            struct Bucket {
                Uuid                     material;
                std::vector<ProxyVertex> vertices;
                std::vector<uint32_t>    indices;
            };
            std::vector<Bucket>   buckets;
            std::map<Uuid, size_t> materialToBucket;
            uint32_t              totalSourceTris = 0;

            const auto getBucket = [&](const Uuid &mat) -> Bucket & {
                const Uuid key = config.mergeMaterials ? config.proxyMaterial : mat;
                if (const auto it = materialToBucket.find(key); it != materialToBucket.end()) {
                    return buckets[it->second];
                }
                const size_t idx = buckets.size();
                materialToBucket.emplace(key, idx);
                buckets.push_back({key, {}, {}});
                return buckets.back();
            };

            for (const size_t itemIdx : itemIndices) {
                const auto   &item         = allItems[itemIdx];
                const Matrix4 normalMatrix = TransposeMatrix4(item.worldTransform.Inverse());
                auto         &bucket       = getBucket(item.material);
                const bool    hasNormals   = item.normals.size() == item.positions.size();
                const bool    hasUvs       = item.uvs.size() == item.positions.size();
                const auto    baseVertex   = static_cast<uint32_t>(bucket.vertices.size());

                bucket.vertices.reserve(bucket.vertices.size() + item.positions.size());
                for (size_t i = 0; i < item.positions.size(); ++i) {
                    const Vector3 wp = TransformPoint(item.worldTransform, item.positions[i]) - origin;
                    const Vector3 wn = hasNormals ? TransformNormal(normalMatrix, item.normals[i]) : Vector3{0.f, 1.f, 0.f};
                    const Vector2 uv = hasUvs ? item.uvs[i] : Vector2{0.f, 0.f};
                    bucket.vertices.push_back(
                        {wp.x, wp.y, wp.z, wn.x, wn.y, wn.z, uv.x, uv.y, item.baseColor.x, item.baseColor.y, item.baseColor.z, item.baseColor.w});
                }

                bucket.indices.reserve(bucket.indices.size() + item.indices.size());
                for (const uint32_t idx : item.indices) {
                    bucket.indices.push_back(baseVertex + idx);
                }
                totalSourceTris += static_cast<uint32_t>(item.indices.size() / 3);
            }

            if (totalSourceTris == 0) {
                return {MeshCookError::InvalidData, "HLOD cluster contains no triangles"};
            }

            // Compute per-bucket triangle budgets proportional to source triangles.
            const uint32_t targetClusterTris = std::max<uint32_t>(
                1u, std::min<uint32_t>(config.maxClusterTriangles,
                                       static_cast<uint32_t>(std::ceil(double(totalSourceTris) * double(config.targetRatio)))));

            std::vector<ProxyVertex>     mergedVertices;
            std::vector<uint32_t>        mergedIndices;
            std::vector<MeshSubMeshData> subMeshes;
            std::vector<Uuid>            materials;
            subMeshes.reserve(buckets.size());
            materials.reserve(buckets.size());

            for (size_t b = 0; b < buckets.size(); ++b) {
                auto &bucket = buckets[b];
                if (bucket.indices.empty()) {
                    continue;
                }
                // Weld duplicate vertices within this bucket so meshopt_simplify sees connected topology.
                std::vector<uint32_t> remap(bucket.vertices.size());
                const size_t          uniqueVerts =
                    meshopt_generateVertexRemap(remap.data(), bucket.indices.data(), bucket.indices.size(), bucket.vertices.data(),
                                                bucket.vertices.size(), sizeof(ProxyVertex));
                std::vector<ProxyVertex> weldedVerts(uniqueVerts);
                std::vector<uint32_t>    weldedIndices(bucket.indices.size());
                meshopt_remapVertexBuffer(weldedVerts.data(), bucket.vertices.data(), bucket.vertices.size(), sizeof(ProxyVertex), remap.data());
                meshopt_remapIndexBuffer(weldedIndices.data(), bucket.indices.data(), bucket.indices.size(), remap.data());

                const uint32_t bucketSourceTris = static_cast<uint32_t>(weldedIndices.size() / 3);
                const uint32_t bucketTargetTris = std::max<uint32_t>(
                    1u, static_cast<uint32_t>(std::round(double(targetClusterTris) * (double(bucketSourceTris) / double(totalSourceTris)))));
                const size_t targetIndexCount = static_cast<size_t>(bucketTargetTris) * 3;

                std::vector<uint32_t> simplified = weldedIndices;
                if (weldedIndices.size() > targetIndexCount) {
                    std::vector<uint32_t> candidate(weldedIndices.size());
                    size_t                resultCount =
                        meshopt_simplify(candidate.data(), weldedIndices.data(), weldedIndices.size(), &weldedVerts[0].px, weldedVerts.size(),
                                         sizeof(ProxyVertex), targetIndexCount, config.targetError);
                    if (config.allowSloppyFallback && (resultCount == 0 || resultCount > targetIndexCount)) {
                        std::vector<uint32_t> sloppy(weldedIndices.size());
                        const size_t          sloppyCount =
                            meshopt_simplifySloppy(sloppy.data(), weldedIndices.data(), weldedIndices.size(), &weldedVerts[0].px,
                                                   weldedVerts.size(), sizeof(ProxyVertex), targetIndexCount, std::min(1.0f, config.targetError * 4.f));
                        if (sloppyCount >= 3 && sloppyCount % 3 == 0 && (resultCount == 0 || sloppyCount < resultCount)) {
                            candidate   = std::move(sloppy);
                            resultCount = sloppyCount;
                        }
                    }
                    if (resultCount >= 3 && resultCount % 3 == 0) {
                        candidate.resize(resultCount);
                        simplified = std::move(candidate);
                    }
                }

                // Compact vertices referenced by the simplified index buffer.
                std::vector<uint32_t> compactRemap(weldedVerts.size());
                const size_t          compactVerts =
                    meshopt_generateVertexRemap(compactRemap.data(), simplified.data(), simplified.size(), weldedVerts.data(),
                                                weldedVerts.size(), sizeof(ProxyVertex));
                std::vector<ProxyVertex> finalVerts(compactVerts);
                std::vector<uint32_t>    finalIndices(simplified.size());
                meshopt_remapVertexBuffer(finalVerts.data(), weldedVerts.data(), weldedVerts.size(), sizeof(ProxyVertex), compactRemap.data());
                meshopt_remapIndexBuffer(finalIndices.data(), simplified.data(), simplified.size(), compactRemap.data());

                const uint32_t vertOffset  = static_cast<uint32_t>(mergedVertices.size());
                const uint32_t indexOffset = static_cast<uint32_t>(mergedIndices.size());
                mergedVertices.insert(mergedVertices.end(), finalVerts.begin(), finalVerts.end());
                mergedIndices.reserve(mergedIndices.size() + finalIndices.size());
                for (const uint32_t idx : finalIndices) {
                    mergedIndices.push_back(vertOffset + idx);
                }

                MeshSubMeshData sub{};
                sub.indexOffset   = indexOffset;
                sub.indexCount    = static_cast<uint32_t>(finalIndices.size());
                sub.materialIndex = static_cast<uint32_t>(materials.size());
                subMeshes.push_back(sub);
                materials.push_back(bucket.material);
            }

            if (mergedVertices.empty() || mergedIndices.empty()) {
                return {MeshCookError::InvalidData, "HLOD simplification produced empty geometry"};
            }

            CookedMesh cooked;
            cooked.vertexStride = sizeof(ProxyVertex);
            cooked.vertexCount  = static_cast<uint32_t>(mergedVertices.size());
            cooked.indexCount   = static_cast<uint32_t>(mergedIndices.size());
            cooked.indexType    = static_cast<uint32_t>(mergedVertices.size() < 65536 ? IndexType::U16 : IndexType::U32);
            cooked.attributes   = {
                {static_cast<uint8_t>(VertexSemantic::POSITION), 0, 0, static_cast<uint32_t>(Format::F_RGB32), 0},
                {static_cast<uint8_t>(VertexSemantic::NORMAL), 0, 12, static_cast<uint32_t>(Format::F_RGB32), 0},
                {static_cast<uint8_t>(VertexSemantic::UV1), 0, 24, static_cast<uint32_t>(Format::F_RG32), 0},
                {static_cast<uint8_t>(VertexSemantic::COLOR), 0, 32, static_cast<uint32_t>(Format::F_RGBA32), 0},
            };
            cooked.vertexData.resize(mergedVertices.size() * sizeof(ProxyVertex));
            std::memcpy(cooked.vertexData.data(), mergedVertices.data(), cooked.vertexData.size());
            if (cooked.indexType == static_cast<uint32_t>(IndexType::U16)) {
                cooked.indexData.resize(mergedIndices.size() * sizeof(uint16_t));
                auto *dst = reinterpret_cast<uint16_t *>(cooked.indexData.data());
                for (size_t i = 0; i < mergedIndices.size(); ++i) {
                    dst[i] = static_cast<uint16_t>(mergedIndices[i]);
                }
            } else {
                cooked.indexData.resize(mergedIndices.size() * sizeof(uint32_t));
                std::memcpy(cooked.indexData.data(), mergedIndices.data(), cooked.indexData.size());
            }
            cooked.subMeshes = std::move(subMeshes);
            if (const auto status = RefreshMeshBounds(cooked); !status) {
                return status;
            }

            MeshBuildConfig optConfig;
            optConfig.lodLevels        = std::clamp<uint32_t>(config.lodLevels, 1u, MeshAssetData::MAX_EXTRA_LODS + 1u);
            optConfig.lodTargetRatio   = 0.5f;
            optConfig.lodTargetError   = config.targetError;
            optConfig.lodDistanceScale = 4.0f;
            if (const auto status = MeshOptimizer({&cooked, &optConfig}).DoWork(); !status) {
                return status;
            }

            outProxy                     = {};
            outProxy.gridX               = gridX;
            outProxy.gridZ               = gridZ;
            outProxy.worldOrigin         = origin;
            outProxy.worldBounds         = worldBounds;
            outProxy.sourceItemCount     = static_cast<uint32_t>(itemIndices.size());
            outProxy.sourceTriangleCount = totalSourceTris;
            outProxy.proxyTriangleCount  = cooked.indexCount / 3;
            WriteMeshAsset(cooked, outProxy.asset);
            outProxy.asset.materials = std::move(materials);
            outProxy.cooked          = std::move(cooked);

            LOG_I(TAG, "built HLOD cluster (%d, %d): %u items, %u -> %u tris", gridX, gridZ, outProxy.sourceItemCount, outProxy.sourceTriangleCount,
                  outProxy.proxyTriangleCount);
            return {};
        }

    } // namespace

    MeshCookStatus ExtractHlodSourceFromCooked(const CookedMesh &mesh,
                                               const Matrix4    &worldTransform,
                                               const Vector4    &baseColor,
                                               const Uuid       &material,
                                               HlodSourceMesh   &out)
    {
        if (const auto status = ValidateCookedMesh(mesh); !status) {
            return status;
        }
        if (!IsFiniteMatrix(worldTransform)) {
            return {MeshCookError::InvalidData, "HLOD source transform is singular or nonfinite"};
        }
        const MeshVertexAttributeData *posAttr  = nullptr;
        const MeshVertexAttributeData *normAttr = nullptr;
        const MeshVertexAttributeData *uvAttr   = nullptr;
        for (const auto &attr : mesh.attributes) {
            if (attr.semantic == static_cast<uint8_t>(VertexSemantic::POSITION) && attr.format == static_cast<uint32_t>(Format::F_RGB32)) {
                posAttr = &attr;
            } else if (attr.semantic == static_cast<uint8_t>(VertexSemantic::NORMAL) && attr.format == static_cast<uint32_t>(Format::F_RGB32)) {
                normAttr = &attr;
            } else if (attr.semantic == static_cast<uint8_t>(VertexSemantic::UV1) && attr.format == static_cast<uint32_t>(Format::F_RG32)) {
                uvAttr = &attr;
            }
        }
        if (!posAttr) {
            return {MeshCookError::InvalidData, "CookedMesh is missing F_RGB32 POSITION attribute"};
        }

        HlodSourceMesh result;
        result.worldTransform = worldTransform;
        result.baseColor      = baseColor;
        result.material       = material;
        result.positions.resize(mesh.vertexCount);
        if (normAttr) {
            result.normals.resize(mesh.vertexCount);
        }
        if (uvAttr) {
            result.uvs.resize(mesh.vertexCount);
        }
        for (uint32_t i = 0; i < mesh.vertexCount; ++i) {
            const uint8_t *v = mesh.vertexData.data() + size_t(i) * mesh.vertexStride;
            std::memcpy(&result.positions[i], v + posAttr->offset, sizeof(Vector3));
            if (normAttr) {
                std::memcpy(&result.normals[i], v + normAttr->offset, sizeof(Vector3));
            }
            if (uvAttr) {
                std::memcpy(&result.uvs[i], v + uvAttr->offset, sizeof(Vector2));
            }
        }

        result.indices.resize(mesh.indexCount);
        if (mesh.indexType == static_cast<uint32_t>(IndexType::U16)) {
            const auto *src = reinterpret_cast<const uint16_t *>(mesh.indexData.data());
            for (uint32_t i = 0; i < mesh.indexCount; ++i) {
                result.indices[i] = src[i];
            }
        } else {
            std::memcpy(result.indices.data(), mesh.indexData.data(), size_t(mesh.indexCount) * sizeof(uint32_t));
        }

        out = std::move(result);
        return {};
    }

    MeshCookStatus BuildHlodClusters(std::span<const HlodSourceMesh> items,
                                     const HlodBuildConfig          &config,
                                     std::vector<HlodClusterProxy>  &out)
    {
        if (!std::isfinite(config.clusterSize) || config.clusterSize <= 0.f || !std::isfinite(config.targetRatio) || config.targetRatio <= 0.f ||
            config.targetRatio > 1.f || config.maxClusterTriangles == 0 || !std::isfinite(config.targetError) || config.targetError <= 0.f ||
            config.lodLevels == 0 || config.lodLevels > MeshAssetData::MAX_EXTRA_LODS + 1u) {
            return {MeshCookError::InvalidData, "Invalid HLOD build configuration"};
        }
        if (items.empty()) {
            out.clear();
            return {};
        }

        struct ClusterCell {
            std::vector<size_t> indices;
            AABB                bounds{Vector3{std::numeric_limits<float>::max()}, Vector3{-std::numeric_limits<float>::max()}};
        };
        std::map<std::pair<int32_t, int32_t>, ClusterCell> grid;

        for (size_t i = 0; i < items.size(); ++i) {
            const auto &item = items[i];
            if (item.positions.empty() || item.indices.empty() || item.indices.size() % 3 != 0 || !IsFiniteMatrix(item.worldTransform)) {
                return {MeshCookError::InvalidData, "Invalid HLOD source mesh item"};
            }
            if (!item.normals.empty() && item.normals.size() != item.positions.size()) {
                return {MeshCookError::InvalidData, "HLOD source normals count mismatch"};
            }
            if (!item.uvs.empty() && item.uvs.size() != item.positions.size()) {
                return {MeshCookError::InvalidData, "HLOD source UVs count mismatch"};
            }
            for (const uint32_t idx : item.indices) {
                if (idx >= item.positions.size()) {
                    return {MeshCookError::InvalidData, "HLOD source index exceeds vertex count"};
                }
            }
            AABB itemBounds{Vector3{std::numeric_limits<float>::max()}, Vector3{-std::numeric_limits<float>::max()}};
            for (const auto &pos : item.positions) {
                if (!IsFiniteVec3(pos)) {
                    return {MeshCookError::InvalidData, "HLOD source contains nonfinite vertex position"};
                }
                const Vector3 wp = TransformPoint(item.worldTransform, pos);
                if (!IsFiniteVec3(wp)) {
                    return {MeshCookError::InvalidData, "HLOD transformed vertex position overflowed"};
                }
                itemBounds.Merge(AABB{wp, wp});
            }
            const Vector3 center = (itemBounds.min + itemBounds.max) * 0.5f;
            const int32_t gx     = static_cast<int32_t>(std::floor(center.x / config.clusterSize));
            const int32_t gz     = static_cast<int32_t>(std::floor(center.z / config.clusterSize));
            auto         &cell   = grid[{gx, gz}];
            cell.indices.push_back(i);
            cell.bounds.Merge(itemBounds);
        }

        std::vector<HlodClusterProxy> results;
        results.reserve(grid.size());
        for (const auto &[coord, cell] : grid) {
            HlodClusterProxy proxy;
            if (const auto status = BuildSingleCluster(coord.first, coord.second, items, cell.indices, cell.bounds, config, proxy); !status) {
                return status;
            }
            results.push_back(std::move(proxy));
        }

        out = std::move(results);
        return {};
    }

} // namespace sky::aurora::cook
