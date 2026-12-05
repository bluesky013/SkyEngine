//
// Created on 2026/11/28.
//

#include "resource/ResourceCatalog.h"
#include "resource/SceneGeometryCache.h"
#include <array>
#include <core/shapes/Base.h>
#include <core/shapes/TriangleMesh.h>
#include <cstring>
#include <gtest/gtest.h>
#include <thread>

using namespace sky;
using namespace sky::aurora;

namespace {
    RenderResourcePayload Mesh(uint64_t revision = 1)
    {
        RenderResourcePayload payload;
        payload.resource = {Uuid::CreateWithSeed(1), revision, 0, 3};
        auto &mesh       = payload.mesh.emplace();
        mesh.streams.push_back({0, 36, 12});
        mesh.attributes.push_back({.format = Format::F_RGB32, .semantic = "POSITION"});
        mesh.lods.push_back({.offset = 36, .size = 12, .type = sky::aurora::IndexType::U32, .command = {.indexCount = 3, .instanceCount = 1}});
        const Vector3  positions[]{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        const uint32_t indices[]{0, 1, 2};
        payload.bytes.resize(48);
        std::memcpy(payload.bytes.data(), positions, sizeof(positions));
        std::memcpy(payload.bytes.data() + sizeof(positions), indices, sizeof(indices));
        return payload;
    }
    RenderResourcePayload Material(uint64_t revision = 1)
    {
        RenderResourcePayload payload;
        payload.resource = {Uuid::CreateWithSeed(2), revision, 0, 3};
        payload.material.emplace().techniques.push_back({.tag = Name("custom.surface")});
        return payload;
    }
    FrozenResourceCatalog Catalog(const RenderResourceKey &mesh, const RenderResourceKey &material)
    {
        FrozenResourceCatalog catalog;
        for (const auto &key : {mesh, material}) {
            auto cpu      = std::make_shared<ResourceVersionData>();
            cpu->resource = key;
            auto pin      = std::make_shared<ResourceVersionLease>();
            pin->cpu      = std::move(cpu);
            catalog.pins.push_back(std::move(pin));
        }
        return catalog;
    }
} // namespace

TEST(SceneGeometryResolver, DisabledConsumerRetainsPayloadWithoutDecodeOrMaterialCopyAndEnablesLazily)
{
    SceneGeometryCache cache;
    auto               mesh     = std::make_shared<const RenderResourcePayload>(Mesh());
    auto               material = std::make_shared<const RenderResourcePayload>(Material());
    cache.Store(mesh, 4096);
    cache.Store(material, 4096);
    auto frozen = cache.Freeze(Catalog(mesh->resource, material->resource));
    EXPECT_EQ(cache.DecodedMeshCount(), 0u);
    PreparedDrawPacket instance;
    instance.mesh.resource     = mesh->resource;
    instance.material.resource = material->resource;
    std::array<SceneGeometryResult, 4> results;
    std::vector<std::thread>           threads;
    for (auto &result : results)
        threads.emplace_back([&result, &frozen, &instance] { result = frozen->Resolve({&instance, 1}); });
    for (auto &thread : threads)
        thread.join();
    EXPECT_EQ(cache.DecodedMeshCount(), 1u);
    for (const auto &result : results) {
        ASSERT_TRUE(std::holds_alternative<std::vector<ResolvedSceneGeometry>>(result));
        const auto &resolved = std::get<std::vector<ResolvedSceneGeometry>>(result);
        ASSERT_EQ(resolved.size(), 1u);
        EXPECT_EQ(resolved[0].material.get(), &*material->material);
        EXPECT_EQ(resolved[0].geometry.get(), std::get<std::vector<ResolvedSceneGeometry>>(results[0])[0].geometry.get());
    }
    cache.Clear();
    EXPECT_EQ(cache.DecodedMeshCount(), 0u);
    EXPECT_TRUE(std::holds_alternative<std::vector<ResolvedSceneGeometry>>(frozen->Resolve({&instance, 1})));
}

TEST(SceneGeometryResolver, SnapshotOwnsExactCpuVersionsWithoutGpuOrMaterialSemantics)
{
    SceneGeometryCache cache;
    auto               mesh = Mesh(), material = Material();
    cache.Store(std::make_shared<const RenderResourcePayload>(mesh), 4096);
    cache.Store(std::make_shared<const RenderResourcePayload>(material), 4096);
    const auto         snapshot = cache.Freeze(Catalog(mesh.resource, material.resource));
    PreparedDrawPacket instance;
    instance.mesh.resource     = mesh.resource;
    instance.material.resource = material.resource;
    cache.Store(std::make_shared<const RenderResourcePayload>(Mesh(2)), 4096);
    cache.Store(std::make_shared<const RenderResourcePayload>(Material(2)), 4096);
    cache.Erase(mesh.resource);
    cache.Clear();
    material.material->techniques.clear();
    mesh.bytes.clear();
    auto resolved = snapshot->Resolve({&instance, 1});
    ASSERT_TRUE(std::holds_alternative<std::vector<ResolvedSceneGeometry>>(resolved));
    auto result = std::get<std::vector<ResolvedSceneGeometry>>(std::move(resolved));
    ASSERT_EQ(result.size(), 1u);
    ASSERT_EQ(result[0].material->techniques.size(), 1u);
    EXPECT_EQ(result[0].material->techniques[0].tag, Name("custom.surface"));
    Triangle triangle;
    ASSERT_TRUE(result[0].geometry->TryGetTriangle(0, 0, triangle));
    EXPECT_EQ(triangle.v[1], (Vector3{1, 0, 0}));
    instance.mesh.resource.revision = 2;
    EXPECT_TRUE(std::holds_alternative<RendererError>(snapshot->Resolve({&instance, 1})));
}

TEST(SceneGeometryResolver, RejectsUnselectedVersionsInvalidSectionsAndBudgetFailures)
{
    for (uint32_t failure = 0; failure < 6; ++failure) {
        SceneGeometryCache cache;
        const auto         mesh = Mesh(), material = Material();
        cache.Store(std::make_shared<const RenderResourcePayload>(mesh), failure == 0 ? 0 : 4096);
        cache.Store(std::make_shared<const RenderResourcePayload>(material), failure == 5 ? 0 : 4096);
        auto catalog = Catalog(mesh.resource, material.resource);
        if (failure == 1)
            catalog.pins.pop_back();
        const auto         snapshot = cache.Freeze(catalog);
        PreparedDrawPacket instance;
        instance.mesh.resource     = mesh.resource;
        instance.material.resource = material.resource;
        if (failure == 2)
            instance.subMesh = 1;
        if (failure == 3)
            instance.lod = 1;
        if (failure == 4)
            instance.mesh.resource.deviceEpoch = 4;
        const auto resolved = snapshot->Resolve({&instance, 1});
        ASSERT_TRUE(std::holds_alternative<RendererError>(resolved)) << failure;
        if (failure == 0 || failure == 5)
            EXPECT_EQ(std::get<RendererError>(resolved).code, RendererErrorCode::OUT_OF_MEMORY);
    }
}

TEST(SceneGeometryResolver, RetriesSameVersionAfterBudgetReleaseWithoutChangingFrozenSnapshots)
{
    for (const bool retryMaterial : {false, true}) {
        SCOPED_TRACE(retryMaterial);
        SceneGeometryCache cache;
        const auto         oldMesh      = std::make_shared<const RenderResourcePayload>(Mesh(1));
        const auto         newMesh      = std::make_shared<const RenderResourcePayload>(Mesh(2));
        const auto         material     = std::make_shared<const RenderResourcePayload>(Material());
        const auto         nextMaterial = std::make_shared<const RenderResourcePayload>(Material(2));
        const uint64_t     budget = RenderResourceCpuBytes(*material) + RenderResourceCpuBytes(*oldMesh) + 3 * (sizeof(Vector3) + sizeof(uint32_t)) +
                                sizeof(TriangleMeshView);
        cache.Store(material, budget);
        cache.Store(oldMesh, budget);
        auto       retained     = cache.Freeze(Catalog(oldMesh->resource, material->resource));
        const auto retryPayload = retryMaterial ? nextMaterial : newMesh;
        cache.Store(retryPayload, budget);
        PreparedDrawPacket instance;
        instance.mesh.resource     = retryMaterial ? oldMesh->resource : newMesh->resource;
        instance.material.resource = retryMaterial ? nextMaterial->resource : material->resource;
        const auto failed          = cache.Freeze(Catalog(instance.mesh.resource, instance.material.resource));
        const auto expectOom       = [&](const ISceneGeometryResolver &resolver) {
            const auto result = resolver.Resolve({&instance, 1});
            ASSERT_TRUE(std::holds_alternative<RendererError>(result));
            EXPECT_EQ(std::get<RendererError>(result).code, RendererErrorCode::OUT_OF_MEMORY);
        };
        expectOom(*failed);
        cache.Erase(retryMaterial ? material->resource : oldMesh->resource);
        cache.Store(retryPayload, budget);
        expectOom(cache);
        retained.reset();
        cache.Store(retryPayload, budget);
        const auto recovered = cache.Resolve({&instance, 1});
        ASSERT_TRUE(std::holds_alternative<std::vector<ResolvedSceneGeometry>>(recovered));
        expectOom(*failed);
        const auto &resolved = std::get<std::vector<ResolvedSceneGeometry>>(recovered).front();
        const auto  geometry = resolved.geometry;
        cache.Store(retryPayload, budget);
        const auto repeated = cache.Resolve({&instance, 1});
        ASSERT_TRUE(std::holds_alternative<std::vector<ResolvedSceneGeometry>>(repeated));
        EXPECT_EQ(std::get<std::vector<ResolvedSceneGeometry>>(repeated).front().geometry, geometry);
        EXPECT_EQ(cache.DecodedMeshCount(), 1u);
    }
}
