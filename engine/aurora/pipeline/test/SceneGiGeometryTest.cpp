//
// Created on 2026/11/29.
//
#include "MaterialBlock.h"
#include "SceneGiGeometry.h"
#include <aurora/pipeline/SceneMaterialContract.h>
#include <chrono>
#include <core/shapes/RayQuery.h>
#include <core/shapes/TriangleMesh.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <numeric>

using namespace sky;
using namespace sky::aurora;

namespace {
    std::shared_ptr<RenderMaterialData> Material(Vector4 tint = {1, .2f, .1f, 1})
    {
        auto  material                           = std::make_shared<RenderMaterialData>();
        auto &technique                          = material->techniques.emplace_back();
        technique.tag                            = Name("opaque");
        static const RenderTechniqueData program = [] {
            RenderTechniqueData result;
            auto                vs = std::make_shared<ShaderStageArtifact>();
            vs->identity.sourcePath  = "aurora/materials/Lit.slang";
            vs->identity.sourceEntry = "VSMain";
            vs->identity.stage       = ShaderStageFlagBit::VS;
            auto fs                  = std::make_shared<ShaderStageArtifact>();
            fs->identity.sourcePath  = "aurora/materials/Lit.slang";
            fs->identity.sourceEntry = "FSMain";
            fs->identity.stage       = ShaderStageFlagBit::FS;
            result.vertex                    = std::move(vs);
            result.fragment                  = std::move(fs);
            result.reflection                = shared::GetMaterialBlockReflection();
            result.reflection.kind           = ShaderReflectionKind::PROGRAM;
            result.reflection.bindingModel   = ShaderBindingModel::VULKAN_DESCRIPTORS;
            result.reflection.stages         = ShaderStageFlagBit::VS | ShaderStageFlagBit::FS;
            result.reflection.complete       = true;
            for (auto &resource : result.reflection.resources) {
                resource.stages           = ShaderStageFlagBit::FS;
                resource.declarationOwner = "aurora/pipeline/MaterialBlock";
                result.reflection.nativeBindings.push_back(
                    {resource.set, resource.binding, ShaderStageFlagBit::FS, resource.binding, ShaderNativeCategory::DESCRIPTOR, resource.set, resource.count});
            }
            result.reflection.declarations   = result.reflection.resources;
            result.reflection.declaredBlocks = result.reflection.blocks;
            return result;
        }();
        technique.program           = program;
        technique.program.depth     = {.test = true, .write = true};
        technique.parameters.set    = GetSceneMaterialResourceSet();
        technique.parameters.values = {{Name("gMaterial.tint"), MakeShaderData(tint)},
                                       {Name("gMaterial.surface"), MakeShaderData(Vector4{.5f, 0, 0, 0})}};
        return material;
    }
    struct Resolver : ISceneGeometryResolver {
        std::vector<std::shared_ptr<TriangleMesh>> meshes;
        std::shared_ptr<RenderMaterialData>        material = Material();
        mutable uint32_t                           resolved = 0;
        SceneGeometryResult                        Resolve(std::span<const PreparedDrawPacket> draws) const override
        {
            std::vector<ResolvedSceneGeometry> result;
            for (const auto &draw : draws) {
                ++resolved;
                if (draw.mesh.resource.usageVariant >= meshes.size())
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Unknown fixture mesh"};
                result.push_back({draw, meshes[draw.mesh.resource.usageVariant], material});
            }
            return result;
        }
    };
    std::shared_ptr<TriangleMesh> TriangleMeshFixture()
    {
        auto     mesh = std::make_shared<TriangleMesh>();
        Vector3  points[]{{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
        uint32_t indices[]{0, 1, 2};
        mesh->position.resize(sizeof(points));
        mesh->indexRaw.resize(sizeof(indices));
        std::memcpy(mesh->position.data(), points, sizeof(points));
        std::memcpy(mesh->indexRaw.data(), indices, sizeof(indices));
        mesh->AddView(0, 3, 0, 3, {{-1, -1, 0}, {1, 1, 0}});
        return mesh;
    }
    PreparedDrawPacket Draw(uint32_t id, uint32_t mesh = 0)
    {
        PreparedDrawPacket result;
        result.entity        = {{0, 1}, {id, 1}};
        result.mesh.resource = {
            .product = Uuid::CreateFromString("11111111-1111-1111-1111-111111111111"), .revision = 1, .usageVariant = mesh, .deviceEpoch = 1};
        result.material.resource.revision = 1;
        return result;
    }
    std::shared_ptr<const SceneGiGeometry> Update(SceneGiGeometryCache                  &cache,
                                                  const std::vector<PreparedDrawPacket> &draws,
                                                  const Resolver                        &resolver,
                                                  std::shared_ptr<const SceneGiGeometry> previous,
                                                  SceneGiGeometryStats                  &stats)
    {
        auto result = cache.Update(draws, resolver, std::move(previous), stats);
        if (const auto *error = std::get_if<RendererError>(&result)) {
            ADD_FAILURE() << error->message;
            return {};
        }
        return std::get<std::shared_ptr<const SceneGiGeometry>>(result);
    }
} // namespace

TEST(SceneGiGeometry, ReusesMeshesAcrossTransformsMaterialsViewsAndMembership)
{
    Resolver resolver;
    resolver.meshes = {TriangleMeshFixture(), TriangleMeshFixture()};
    SceneGiGeometryCache            cache;
    SceneGiGeometryStats            stats;
    std::vector<PreparedDrawPacket> draws{Draw(0), Draw(1), Draw(2, 1)};
    auto                            initial = Update(cache, draws, resolver, {}, stats);
    ASSERT_TRUE(initial);
    EXPECT_EQ(stats.builtMeshes, 2);
    EXPECT_EQ(initial->triangleCount, 2);
    auto current = Update(cache, draws, resolver, initial, stats);
    ASSERT_EQ(current, initial);
    EXPECT_EQ(stats.resolvedInstances, 0);
    draws[1].world.v[12] = 7;
    current              = Update(cache, draws, resolver, current, stats);
    ASSERT_TRUE(current);
    EXPECT_EQ(stats.builtTriangles, 0);
    EXPECT_EQ(stats.resolvedInstances, 0);
    EXPECT_EQ(stats.changedInstances, 1);
    EXPECT_EQ(current->contributors[1].bounds.min.x, 6);
    EXPECT_EQ(initial->contributors[1].bounds.min.x, -1);
    EXPECT_EQ(current->contributors[1].mesh, initial->contributors[0].mesh);
    resolver.material = Material({.1f, .6f, .8f, 1});
    ++draws[1].material.resource.revision;
    current = Update(cache, draws, resolver, current, stats);
    ASSERT_TRUE(current);
    EXPECT_EQ(stats.builtMeshes, 0);
    EXPECT_EQ(stats.resolvedInstances, 1);
    EXPECT_EQ(current->contributors[1].albedo, (Vector3{.1f, .6f, .8f}));
    EXPECT_EQ(current->contributors[0].albedo, initial->contributors[0].albedo);
    auto otherView = Update(cache, draws, resolver, {}, stats);
    ASSERT_TRUE(otherView);
    EXPECT_EQ(stats.builtMeshes, 0);
    draws.erase(draws.begin());
    draws.push_back(Draw(3));
    current = Update(cache, draws, resolver, current, stats);
    ASSERT_TRUE(current);
    EXPECT_EQ(stats.builtMeshes, 0);
    EXPECT_EQ(stats.resolvedInstances, 1);
    ++draws[1].mesh.resource.revision;
    current = Update(cache, draws, resolver, current, stats);
    ASSERT_TRUE(current);
    EXPECT_EQ(stats.builtMeshes, 1);
    EXPECT_EQ(stats.builtTriangles, 1);
    EXPECT_EQ(current->contributors[0].mesh, initial->contributors[0].mesh);
    EXPECT_NE(current->contributors[1].mesh, initial->contributors[2].mesh);
    current.reset();
    initial.reset();
    otherView.reset();
    auto reappeared = Update(cache, draws, resolver, {}, stats);
    ASSERT_TRUE(reappeared);
    EXPECT_EQ(stats.builtMeshes, 0);
}

TEST(SceneGiGeometry, ScaledMirroredInstancesPreserveRayDistanceAndNormals)
{
    Resolver resolver;
    resolver.meshes = {TriangleMeshFixture()};
    SceneGiGeometryCache cache;
    SceneGiGeometryStats stats;
    auto                 draw = Draw(0);
    draw.world.v[0]           = -2;
    draw.world.v[5]           = 3;
    draw.world.v[10]          = .5f;
    draw.world.v[14]          = 4;
    auto scene                = Update(cache, {draw}, resolver, {}, stats);
    ASSERT_TRUE(scene);
    const auto &instance = scene->contributors[0];
    EXPECT_EQ(instance.bounds.min, (Vector3{-2, -3, 4}));
    const auto origin    = instance.inverse * Vector4{0, 0, 10, 1};
    const auto direction = instance.inverse * Vector4{0, 0, -1, 0};
    Triangle   triangle;
    ASSERT_TRUE(resolver.meshes[0]->TryGetTriangle(0, 0, triangle));
    RayTriangleHit hit;
    ASSERT_TRUE(IntersectRayTriangle(Ray{{origin.x, origin.y, origin.z}, {direction.x, direction.y, direction.z}}, triangle, .001f, 20, hit));
    EXPECT_FLOAT_EQ(hit.distance, 6);
    EXPECT_TRUE(hit.frontFace);
    const auto &v = scene->instances;
    ASSERT_EQ(v.size(), 5);
    const Vector4 expected[]{Vector4{-.5f, 0, 0, 0}, Vector4{0, 0, 2, -8}};
    for (uint32_t axis = 0; axis < 4; ++axis) {
        EXPECT_FLOAT_EQ(v[0].v[axis], expected[0].v[axis]);
        EXPECT_FLOAT_EQ(v[2].v[axis], expected[1].v[axis]);
    }
}

TEST(SceneGiGeometry, LocalUnitsPreserveTrianglesBoundsAndInvertibility)
{
    Resolver             resolver;
    SceneGiGeometryCache cache;
    SceneGiGeometryStats stats;
    uint64_t             revision = 1;
    for (const auto scale : {Vector3{1, 1, 1}, Vector3{1.f / 4096, 1.f / 4096, 1.f / 4096}, Vector3{1.f / 32768, 1.f / 32768, 1.f / 32768},
                             Vector3{0x1p-30f, 0x1p-30f, 0x1p-30f}, Vector3{65536, 65536, 65536}, Vector3{1.f / 32768, 512, 1.f / 4096}}) {
        SCOPED_TRACE(revision);
        auto mesh = TriangleMeshFixture();
        for (size_t vertex = 0; vertex < 3; ++vertex) {
            Vector3 point;
            std::memcpy(&point, mesh->position.data() + vertex * sizeof(point), sizeof(point));
            for (uint32_t axis = 0; axis < 3; ++axis)
                point.v[axis] *= scale.v[axis];
            std::memcpy(mesh->position.data() + vertex * sizeof(point), &point, sizeof(point));
        }
        resolver.meshes             = {mesh};
        auto draw                   = Draw(0);
        draw.mesh.resource.revision = revision++;
        draw.world.v[0]             = -2 / scale.x;
        draw.world.v[5]             = 3 / scale.y;
        draw.world.v[10]            = .5f / scale.z;
        draw.world.v[14]            = 4;
        const auto geometry         = Update(cache, {draw}, resolver, {}, stats);
        ASSERT_TRUE(geometry);
        ASSERT_EQ(geometry->triangleCount, 1u);
        EXPECT_EQ(geometry->contributors[0].bounds.min, (Vector3{-2, -3, 4}));
        EXPECT_EQ(geometry->contributors[0].bounds.max, (Vector3{2, 3, 4}));
        const auto identity = geometry->contributors[0].inverse * draw.world;
        for (uint32_t i = 0; i < 16; ++i)
            EXPECT_FLOAT_EQ(identity.v[i], Matrix4::Identity().v[i]);
    }
    auto          collinear = TriangleMeshFixture();
    const Vector3 middle{0, -1, 0};
    std::memcpy(collinear->position.data() + 2 * sizeof(Vector3), &middle, sizeof(middle));
    resolver.meshes             = {collinear};
    auto draw                   = Draw(0);
    draw.mesh.resource.revision = revision;
    const auto geometry         = Update(cache, {draw}, resolver, {}, stats);
    ASSERT_TRUE(geometry);
    EXPECT_EQ(geometry->triangleCount, 0u);
}

TEST(SceneGiGeometry, RejectsInvalidChangesWithoutReplacingUsableSnapshot)
{
    Resolver resolver;
    resolver.meshes = {TriangleMeshFixture()};
    SceneGiGeometryCache cache;
    SceneGiGeometryStats stats;
    const auto           draw    = Draw(0);
    auto                 initial = Update(cache, {draw}, resolver, {}, stats);
    ASSERT_TRUE(initial);
    for (uint32_t failure = 0; failure < 10; ++failure) {
        auto changed = draw;
        if (failure == 0)
            changed.world.v[0] = 0;
        if (failure == 1)
            changed.world.v[3] = 1;
        if (failure == 2)
            changed.world.v[12] = 2000000;
        if (failure == 3)
            changed.skinning = 0;
        if (failure == 4)
            changed.lod = 1;
        if (failure == 5)
            changed.subMesh = 1;
        if (failure == 6)
            changed.mesh.resource.usageVariant = 7;
        if (failure == 7) {
            changed.world.v[4] = 1;
            changed.world.v[5] = 1e-9f;
        }
        if (failure == 8)
            changed.world.v[0] = std::numeric_limits<float>::quiet_NaN();
        if (failure == 9)
            changed.world.v[0] = std::numeric_limits<float>::infinity();
        const std::array draws{changed};
        EXPECT_TRUE(std::holds_alternative<RendererError>(cache.Update(draws, resolver, initial, stats))) << failure;
        EXPECT_EQ(Update(cache, {draw}, resolver, initial, stats), initial);
    }
    const std::array duplicate{draw, draw};
    EXPECT_TRUE(std::holds_alternative<RendererError>(cache.Update(duplicate, resolver, initial, stats)));
    auto empty = Update(cache, {}, resolver, initial, stats);
    ASSERT_TRUE(empty);
    EXPECT_TRUE(empty->nodes.empty());
    EXPECT_TRUE(empty->instances.empty());
}

TEST(SceneGiGeometry, SponzaBenchmark)
{
    const char *path = std::getenv("SKY_GI_SPONZA_FILE");
    if (!path)
        GTEST_SKIP() << "Set SKY_GI_SPONZA_FILE to the demo benchmark fixture";
    std::ifstream input(path, std::ios::binary);
    ASSERT_TRUE(input);
    uint32_t magic = 0, count = 0;
    input.read(reinterpret_cast<char *>(&magic), 4);
    input.read(reinterpret_cast<char *>(&count), 4);
    ASSERT_EQ(magic, 0x31494753u);
    ASSERT_EQ(count, 25);
    Resolver                        resolver;
    std::vector<PreparedDrawPacket> draws;
    uint32_t                        triangles = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t vertices = 0, indices = 0;
        input.read(reinterpret_cast<char *>(&vertices), 4);
        input.read(reinterpret_cast<char *>(&indices), 4);
        ASSERT_LT(vertices, 1000000);
        ASSERT_LT(indices, 1572864);
        ASSERT_EQ(indices % 3, 0);
        auto mesh = std::make_shared<TriangleMesh>();
        mesh->position.resize(vertices * sizeof(Vector3));
        mesh->indexRaw.resize(indices * 4);
        input.read(reinterpret_cast<char *>(mesh->position.data()), mesh->position.size());
        input.read(reinterpret_cast<char *>(mesh->indexRaw.data()), mesh->indexRaw.size());
        ASSERT_TRUE(input);
        mesh->AddView(0, vertices, 0, indices, {});
        triangles += indices / 3;
        resolver.meshes.push_back(std::move(mesh));
        draws.push_back(Draw(i, i));
    }
    ASSERT_EQ(triangles, 262241);
    using Clock      = std::chrono::steady_clock;
    const auto timed = [](Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); };
    // Same Debug compiler and triangle input: reproduce the former whole-world assembly/BVH path (without final packing).
    auto                           start = Clock::now();
    std::vector<TrianglePrimitive> primitives;
    for (size_t m = 0; m < draws.size(); ++m)
        for (uint32_t i = 0; i < resolver.meshes[m]->views[0].numTris; ++i) {
            TrianglePrimitive primitive{};
            ASSERT_TRUE(resolver.meshes[m]->TryGetTriangle(0, i, primitive.triangle));
            for (auto &v : primitive.triangle.v) {
                auto p = draws[m].world * Vector4{v.x, v.y, v.z, 1};
                v      = {p.x, p.y, p.z};
            }
            primitives.push_back(primitive);
        }
    const double assembly = timed(start);
    start                 = Clock::now();
    Bvh<TrianglePrimitive> legacy;
    legacy.Build(primitives);
    const double oldBvh = timed(start);
    std::printf("GI_CPU_BASELINE triangles=%u assembly_ms=%.3f bvh_ms=%.3f total_ms=%.3f\n", triangles, assembly, oldBvh, assembly + oldBvh);
    for (uint32_t repeat = 0; repeat < 3; ++repeat) {
        SceneGiGeometryCache cache;
        SceneGiGeometryStats stats;
        start              = Clock::now();
        auto         scene = Update(cache, draws, resolver, {}, stats);
        const double cold  = timed(start);
        ASSERT_TRUE(scene);
        ASSERT_EQ(scene->triangleCount, triangles);
        EXPECT_EQ(stats.builtMeshes, 25);
        std::printf("GI_CPU_COLD repeat=%u ms=%.3f mesh_ms=%.3f instance_ms=%.3f nodes=%u\n", repeat, cold, stats.meshMilliseconds,
                    stats.instanceMilliseconds, scene->nodeCount);
        for (uint32_t kind = 0; kind < 4; ++kind) {
            std::vector<double> samples;
            const uint32_t      iterations = kind == 3 ? 3 : 100;
            for (uint32_t i = 0; i < iterations; ++i) {
                if (kind == 1)
                    draws[0].world.v[12] += .01f;
                if (kind == 2)
                    ++draws[0].material.resource.revision;
                if (kind == 3)
                    ++draws[0].mesh.resource.revision;
                start = Clock::now();
                scene = Update(cache, draws, resolver, scene, stats);
                samples.push_back(timed(start));
                ASSERT_TRUE(scene);
                EXPECT_EQ(stats.builtMeshes, kind == 3 ? 1 : 0);
                EXPECT_EQ(stats.resolvedInstances, kind >= 2 ? 1 : 0);
            }
            std::ranges::sort(samples);
            std::printf("GI_CPU_UPDATE repeat=%u kind=%u median_ms=%.6f p95_ms=%.6f rebuilt_triangles=%u\n", repeat, kind,
                        samples[samples.size() / 2], samples[(samples.size() * 95 + 99) / 100 - 1], stats.builtTriangles);
        }
    }
}

TEST(SceneGiGeometry, CollectsFailedParallelBuildsAndReleasesObsoleteVersions)
{
    Resolver resolver;
    resolver.meshes = {TriangleMeshFixture(), TriangleMeshFixture()};
    SceneGiGeometryCache            cache;
    SceneGiGeometryStats            stats;
    std::vector<PreparedDrawPacket> draws{Draw(0), Draw(1, 1)};
    auto                            initial = Update(cache, draws, resolver, {}, stats);
    ASSERT_TRUE(initial);
    std::weak_ptr<const SceneGiMesh> retired = initial->meshes.front();
    resolver.meshes[1]                       = TriangleMeshFixture();
    resolver.meshes[1]->position.pop_back();
    for (auto &draw : draws)
        ++draw.mesh.resource.revision;
    EXPECT_TRUE(std::holds_alternative<RendererError>(cache.Update(draws, resolver, initial, stats)));
    EXPECT_EQ(initial->triangleCount, 2);
    EXPECT_FALSE(initial->meshes.front()->nodes.empty());
    initial.reset();
    EXPECT_FALSE(retired.expired());
    cache.Clear();
    EXPECT_TRUE(retired.expired());
    resolver.meshes[1] = TriangleMeshFixture();
    auto recovered     = Update(cache, draws, resolver, {}, stats);
    ASSERT_TRUE(recovered);
    EXPECT_EQ(stats.builtMeshes, 2);
    resolver.meshes[1]                   = TriangleMeshFixture();
    resolver.meshes[1]->views[0].numTris = 524289;
    ++draws[1].mesh.resource.revision;
    const auto overBudget = cache.Update(draws, resolver, recovered, stats);
    ASSERT_TRUE(std::holds_alternative<RendererError>(overBudget));
    EXPECT_EQ(std::get<RendererError>(overBudget).code, RendererErrorCode::OUT_OF_MEMORY);
}

TEST(SceneGiGeometry, RecentCacheEvictsBySourceTriangleBudget)
{
    Resolver resolver;
    auto     mesh          = TriangleMeshFixture();
    mesh->views[0].numTris = 65536;
    // Degenerate padding exercises the source budget without building a large tree for this ownership test.
    mesh->indexRaw.resize(65536 * 3 * sizeof(uint32_t));
    resolver.meshes.push_back(mesh);
    SceneGiGeometryCache cache;
    SceneGiGeometryStats stats;
    auto                 draw    = Draw(0);
    auto                 current = Update(cache, {draw}, resolver, {}, stats);
    ASSERT_TRUE(current);
    std::weak_ptr<const SceneGiMesh> first = current->meshes.front();
    for (uint32_t i = 0; i < 8; ++i) {
        ++draw.mesh.resource.revision;
        current = Update(cache, {draw}, resolver, current, stats);
        ASSERT_TRUE(current);
        if (i < 7)
            EXPECT_FALSE(first.expired());
    }
    EXPECT_TRUE(first.expired());
    draw.mesh.resource.revision = 1;
    current                     = Update(cache, {draw}, resolver, current, stats);
    ASSERT_TRUE(current);
    EXPECT_EQ(stats.builtMeshes, 1);
}
