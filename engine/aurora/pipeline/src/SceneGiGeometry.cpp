//
// Created on 2026/11/29.
//
#include "SceneGiGeometry.h"

#include <algorithm>
#include <aurora/pipeline/SceneMaterialContract.h>
#include <chrono>
#include <cmath>
#include <core/shapes/RayQuery.h>
#include <core/shapes/TriangleMesh.h>
#include <cstring>
#include <set>
#include <thread>

namespace sky::aurora {
    struct SceneGiBounds {
        AABB     bounds;
        uint32_t instance;
    };
} // namespace sky::aurora
namespace sky {
    template <>
    struct BvhTraits<aurora::SceneGiBounds> {
        static AABB GetBounds(const aurora::SceneGiBounds &value)
        {
            return value.bounds;
        }
    };
} // namespace sky
namespace sky::aurora {
    namespace {
        constexpr uint32_t MAX_TRIANGLES = 524288, MAX_INSTANCES = 8192;
        using Clock = std::chrono::steady_clock;
        double Milliseconds(Clock::time_point start)
        {
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        }
        bool Same(const PreparedDrawPacket &a, const PreparedDrawPacket &b)
        {
            return a.entity == b.entity && a.mesh.resource == b.mesh.resource && a.material.resource == b.material.resource &&
                   a.subMesh == b.subMesh && a.lod == b.lod && a.skinning == b.skinning && !std::memcmp(a.world.v, b.world.v, sizeof(Matrix4));
        }
        template <typename T>
        std::vector<Vector4> PackNodes(const Bvh<T> &bvh)
        {
            std::vector<Vector4> result;
            result.reserve(bvh.GetNodeCount() * 3);
            for (const auto &node : bvh.GetNodes()) {
                result.push_back({node.bounds.min.x, node.bounds.min.y, node.bounds.min.z, float(node.left)});
                result.push_back({node.bounds.max.x, node.bounds.max.y, node.bounds.max.z, node.IsLeaf() ? 0.f : float(node.right)});
                result.push_back({float(node.count), 0, 0, 0});
            }
            return result;
        }
        using MeshResult = std::variant<RendererError, std::shared_ptr<const SceneGiMesh>>;
        MeshResult BuildMesh(const TriangleMesh &source, uint32_t section)
        {
            auto mesh             = std::make_shared<SceneGiMesh>();
            mesh->sourceTriangles = source.views[section].numTris;
            std::vector<TrianglePrimitive> primitives;
            primitives.reserve(mesh->sourceTriangles);
            for (uint32_t i = 0; i < mesh->sourceTriangles; ++i) {
                TrianglePrimitive primitive{};
                if (!source.TryGetTriangle(section, i, primitive.triangle))
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "GI triangle data is invalid"};
                for (const auto &point : primitive.triangle.v)
                    for (float value : point.v)
                        if (!std::isfinite(value) || std::abs(value) > 1000000)
                            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "GI mesh exceeds its finite coordinate range"};
                const auto  &v  = primitive.triangle.v;
                const double ax = double(v[1].x) - v[0].x, ay = double(v[1].y) - v[0].y, az = double(v[1].z) - v[0].z;
                const double bx = double(v[2].x) - v[0].x, by = double(v[2].y) - v[0].y, bz = double(v[2].z) - v[0].z;
                // Local area is dimensional: reject collinearity, not small asset units.
                if (ay * bz != az * by || az * bx != ax * bz || ax * by != ay * bx)
                    primitives.push_back(primitive);
            }
            Bvh<TrianglePrimitive> bvh;
            bvh.Build(primitives);
            mesh->nodes = PackNodes(bvh);
            if (!bvh.Empty())
                mesh->bounds = bvh.GetNodes().front().bounds;
            mesh->triangles.reserve(bvh.GetElementCount() * 3);
            for (const auto &primitive : bvh.GetElements())
                for (const auto &point : primitive.triangle.v)
                    mesh->triangles.push_back({point.x, point.y, point.z, 0});
            return mesh;
        }
        bool SetTransform(SceneGiInstance &instance)
        {
            const auto &world = instance.source.world;
            for (float value : world.v)
                if (!std::isfinite(value))
                    return false;
            const float determinant   = world.Determinant();
            double      columnProduct = 1;
            for (uint32_t column = 0; column < 3; ++column)
                columnProduct *= std::max({std::abs(world.v[column * 4]), std::abs(world.v[column * 4 + 1]), std::abs(world.v[column * 4 + 2])});
            if (world.v[3] != 0 || world.v[7] != 0 || world.v[11] != 0 || world.v[15] != 1 || !std::isfinite(determinant) ||
                std::abs(double(determinant)) <= 1e-8 * columnProduct)
                return false;
            instance.inverse = world.Inverse();
            for (float value : instance.inverse.v)
                if (!std::isfinite(value))
                    return false;
            instance.bounds = AABB::Transform(instance.mesh->bounds, world);
            for (const auto &point : {instance.bounds.min, instance.bounds.max})
                for (float value : point.v)
                    if (!std::isfinite(value) || std::abs(value) > 1000000)
                        return false;
            return true;
        }
    } // namespace
    SceneGiInstanceKey GetSceneGiInstanceKey(const PreparedDrawPacket &draw)
    {
        return {draw.entity.scene.index, draw.entity.scene.generation, draw.entity.entity.index, draw.entity.entity.generation, draw.subMesh};
    }

    SceneGiGeometryResult SceneGiGeometryCache::Update(std::span<const PreparedDrawPacket>    draws,
                                                       const ISceneGeometryResolver          &resolver,
                                                       std::shared_ptr<const SceneGiGeometry> previous,
                                                       SceneGiGeometryStats                  &stats)
    {
        stats = {};
        if (draws.size() > MAX_INSTANCES)
            return RendererError{RendererErrorCode::OUT_OF_MEMORY, "GI scene exceeds 8192 instances"};
        if (previous && previous->contributors.size() == draws.size()) {
            bool same = true;
            for (size_t i = 0; same && i < draws.size(); ++i)
                same = Same(draws[i], previous->contributors[i].source);
            if (same)
                return previous;
        }
        auto result = std::make_shared<SceneGiGeometry>();
        result->contributors.resize(draws.size());
        const auto meshKey = [](const PreparedDrawPacket &draw) {
            const auto &key = draw.mesh.resource;
            return MeshKey{key.product, key.revision, key.usageVariant, key.deviceEpoch, draw.subMesh};
        };
        std::map<SceneGiInstanceKey, const SceneGiInstance *> old;
        if (previous)
            for (const auto &instance : previous->contributors)
                old.emplace(GetSceneGiInstanceKey(instance.source), &instance);
        std::set<SceneGiInstanceKey>    identities;
        std::vector<PreparedDrawPacket> pending;
        std::vector<size_t>             destinations;
        for (size_t i = 0; i < draws.size(); ++i) {
            const auto &draw = draws[i];
            if (draw.skinning != UINT32_MAX)
                return RendererError{RendererErrorCode::UNSUPPORTED, "GI requires rigid triangle geometry; deformed meshes need a GI proxy"};
            if (draw.lod != 0)
                return RendererError{RendererErrorCode::UNSUPPORTED, "GI requires LOD zero geometry"};
            const auto key = GetSceneGiInstanceKey(draw);
            if (!identities.insert(key).second)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Duplicate GI geometry instance"};
            const auto found    = old.find(key);
            auto      &instance = result->contributors[i];
            if (found != old.end())
                instance = *found->second;
            if (found == old.end() || !Same(draw, instance.source))
                ++stats.changedInstances;
            if (found == old.end() || draw.mesh.resource != instance.source.mesh.resource ||
                draw.material.resource != instance.source.material.resource) {
                pending.push_back(draw);
                destinations.push_back(i);
            }
            instance.source = draw;
        }
        stats.resolvedInstances = static_cast<uint32_t>(pending.size());
        std::vector<ResolvedSceneGeometry> resolved;
        if (!pending.empty()) {
            auto values = resolver.Resolve(pending);
            if (const auto *error = std::get_if<RendererError>(&values))
                return *error;
            resolved = std::get<std::vector<ResolvedSceneGeometry>>(std::move(values));
            if (resolved.size() != pending.size())
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Incomplete GI geometry resolution"};
        }
        struct Job {
            MeshKey                             key;
            std::shared_ptr<const TriangleMesh> source;
            uint32_t                            section;
            MeshResult                          result;
        };
        std::vector<Job>                                      jobs;
        std::map<MeshKey, std::shared_ptr<const SceneGiMesh>> selected;
        uint64_t                                              sourceTriangles = 0;
        for (const auto &instance : result->contributors) {
            const auto key = meshKey(instance.source);
            if (selected.contains(key))
                continue;
            const auto before = old.find(GetSceneGiInstanceKey(instance.source));
            if (before != old.end() && meshKey(before->second->source) == key)
                selected.emplace(key, before->second->mesh);
            else if (const auto found = meshes.find(key); found != meshes.end())
                selected.emplace(key, found->second.mesh);
        }
        std::set<MeshKey> queued;
        for (size_t i = 0; i < resolved.size(); ++i) {
            const auto &draw = resolved[i];
            if (!Same(draw.instance, pending[i]) || !draw.geometry || !draw.material || draw.instance.subMesh >= draw.geometry->views.size())
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid resolved GI geometry"};
            const auto diffuse = ResolveSceneGiDiffuse(*draw.material);
            if (const auto *error = std::get_if<RendererError>(&diffuse))
                return *error;
            result->contributors[destinations[i]].albedo = std::get<Vector3>(diffuse);
            const auto key                               = meshKey(draw.instance);
            if (!selected.contains(key) && queued.insert(key).second) {
                const auto count = draw.geometry->views[draw.instance.subMesh].numTris;
                sourceTriangles += count;
                jobs.push_back({key, draw.geometry, draw.instance.subMesh, RendererError{}});
            }
        }
        for (const auto &[key, mesh] : selected)
            sourceTriangles += mesh->sourceTriangles;
        if (sourceTriangles > MAX_TRIANGLES)
            return RendererError{RendererErrorCode::OUT_OF_MEMORY, "GI scene exceeds 524288 unique triangles"};
        const auto meshStarted = Clock::now();
        if (jobs.size() > 1) {
            if (!workers)
                workers = std::make_unique<ThreadPool>(std::clamp(std::thread::hardware_concurrency(), 1u, 4u));
            for (auto &job : jobs)
                workers->Schedule([job = &job](ThreadContext &) { job->result = BuildMesh(*job->source, job->section); });
            // Every worker writes its own result; collect all jobs before inspecting failures or releasing inputs.
            workers->WaitIdle();
        } else if (!jobs.empty())
            jobs.front().result = BuildMesh(*jobs.front().source, jobs.front().section);
        for (auto &job : jobs) {
            if (const auto *error = std::get_if<RendererError>(&job.result))
                return *error;
            auto mesh = std::get<std::shared_ptr<const SceneGiMesh>>(std::move(job.result));
            ++stats.builtMeshes;
            stats.builtTriangles += mesh->sourceTriangles;
            selected.emplace(job.key, std::move(mesh));
        }
        stats.meshMilliseconds                     = Milliseconds(meshStarted);
        const auto                 instanceStarted = Clock::now();
        std::vector<SceneGiBounds> bounds;
        for (size_t i = 0; i < result->contributors.size(); ++i) {
            auto      &instance = result->contributors[i];
            const auto found    = selected.find(meshKey(instance.source));
            if (found == selected.end())
                return RendererError{RendererErrorCode::INTERNAL_ERROR, "Missing GI mesh version"};
            instance.mesh               = found->second;
            const auto before           = old.find(GetSceneGiInstanceKey(instance.source));
            const bool transformChanged = before == old.end() || before->second->mesh != instance.mesh ||
                                          std::memcmp(before->second->source.world.v, instance.source.world.v, sizeof(Matrix4));
            if (transformChanged && !SetTransform(instance))
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "GI requires finite invertible affine transforms"};
            if (!instance.mesh->nodes.empty())
                bounds.push_back({instance.bounds, static_cast<uint32_t>(i)});
        }
        Bvh<SceneGiBounds> top;
        top.Build(bounds);
        result->nodes     = PackNodes(top);
        result->nodeCount = top.GetNodeCount();
        std::map<const SceneGiMesh *, std::pair<uint32_t, uint32_t>> offsets;
        ++sequence;
        for (const auto &[key, mesh] : selected) {
            offsets.emplace(mesh.get(), std::pair{result->nodeCount, result->triangleCount});
            result->nodeCount += static_cast<uint32_t>(mesh->nodes.size() / 3);
            result->triangleCount += static_cast<uint32_t>(mesh->triangles.size() / 3);
            result->meshes.push_back(mesh);
            if (!meshes.contains(key))
                cachedTriangles += mesh->sourceTriangles;
            meshes[key] = {mesh, sequence};
        }
        result->instances.reserve(bounds.size() * 5);
        for (const auto &leaf : top.GetElements()) {
            const auto &instance = result->contributors[leaf.instance];
            const auto &m        = instance.inverse;
            const auto &world    = instance.source.world;
            for (uint32_t row = 0; row < 3; ++row)
                result->transforms.push_back({world.v[row], world.v[row + 4], world.v[row + 8], world.v[row + 12]});
            for (uint32_t row = 0; row < 3; ++row)
                result->instances.push_back({m.v[row], m.v[row + 4], m.v[row + 8], m.v[row + 12]});
            const auto [nodes, triangles] = offsets.at(instance.mesh.get());
            result->instances.push_back({instance.albedo.x, instance.albedo.y, instance.albedo.z, float(nodes)});
            result->instances.push_back({float(triangles), 0, 0, 0});
        }
        stats.instanceMilliseconds = Milliseconds(instanceStarted);
        if (cachedTriangles > MAX_TRIANGLES || meshes.size() > MAX_INSTANCES) {
            std::vector<std::pair<uint64_t, MeshKey>> oldest;
            oldest.reserve(meshes.size());
            for (const auto &[key, entry] : meshes)
                oldest.emplace_back(entry.lastUse, key);
            std::ranges::sort(oldest);
            for (const auto &[lastUse, key] : oldest) {
                if (cachedTriangles <= MAX_TRIANGLES && meshes.size() <= MAX_INSTANCES)
                    break;
                const auto found = meshes.find(key);
                cachedTriangles -= found->second.mesh->sourceTriangles;
                meshes.erase(found);
            }
        }
        return result;
    }
    void SceneGiGeometryCache::Clear()
    {
        meshes.clear();
        workers.reset();
        sequence = cachedTriangles = 0;
    }
} // namespace sky::aurora
