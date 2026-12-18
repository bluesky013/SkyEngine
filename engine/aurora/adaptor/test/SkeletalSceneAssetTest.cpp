#include "SceneAssetFixtures.h"
#include "ShaderArtifactTest.h"
#include "ShaderSourcesFixture.h"

#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/SkinAsset.h>
#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <aurora/pipeline/GlobalVariantLayout.h>
#include <aurora/renderer/ISkeletalRigSource.h>
#include <aurora/rhi/VertexSemantic.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderResolver.h>
#include <aurora/shader/ShaderUsage.h>
#include <cstring>
#include <filesystem>
#include <framework/asset/AssetManager.h>
#include <framework/interface/Interface.h>
#include <map>

using namespace sky;
using namespace sky::aurora;

namespace {
    template <typename T>
    struct ReadyAsset final : Asset<T> {
        ReadyAsset()
        {
            this->SetUuid(Uuid::Create());
            this->SetType(Name(AssetTraits<T>::ASSET_TYPE.data()));
            this->status = AssetBase::Status::LOADED;
        }
    };
    struct MockRigSource final : ISkeletalRigSource {
        std::map<Uuid, SkeletalRigLayoutResult> rigs;
        uint64_t                                changeSerial = 0;
        SkeletalRigLayoutResult                 ResolveRig(const Uuid &id) const override
        {
            if (const auto it = rigs.find(id); it != rigs.end()) {
                return it->second;
            }
            SkeletalRigLayoutResult missing;
            missing.state         = SkeletalPoseState::Error;
            missing.version.asset = id;
            missing.diagnostic    = "Mock rig not found";
            return missing;
        }
        uint64_t GetChangeSerial() const override
        {
            return changeSerial;
        }
    };
    class SkeletalSceneAssets : public testing::Test {
    protected:
        void SetUp() override
        {
            previous = ShaderCompilerFactory::Get().GetCompiler();
            ShaderCompilerFactory::Get().Register(&compiler);
            previousRigSource = Interface<ISkeletalRigSource>::Get()->GetApi();
            if (previousRigSource) {
                Interface<ISkeletalRigSource>::Get()->UnRegister();
            }
            Interface<ISkeletalRigSource>::Get()->Register(rigSource);
            files = TestShaderSources();
            ASSERT_NE(files, nullptr);
            auto &data           = mesh->Data();
            data                 = ScenePrimitiveMesh(ScenePrimitive::CUBE);
            const auto positions = data.vertexData;
            data.skinInput       = {123, {"root"}};
            data.slotBounds      = {{true, data.bounds.ToAABB()}};
            data.vertexStride    = 32;
            data.vertexSize      = size_t(data.vertexCount) * data.vertexStride;
            data.vertexData.assign(data.vertexSize, 0);
            data.attributes.push_back({uint8_t(VertexSemantic::JOINTS), 0, 0, uint32_t(Format::U_RGBA8), 12});
            data.attributes.push_back({uint8_t(VertexSemantic::WEIGHTS), 0, 0, uint32_t(Format::F_RGBA32), 16});
            for (uint32_t i = 0; i < data.vertexCount; ++i) {
                auto *vertex = data.vertexData.data() + size_t(i) * data.vertexStride;
                std::memcpy(vertex, positions.data() + size_t(i) * sizeof(Vector3), sizeof(Vector3));
                const float weight = 1.f;
                std::memcpy(vertex + 16, &weight, sizeof(weight));
            }
            skin->Data().binding.input = data.skinInput;
            skin->Data().binding.binds = {{Matrix4::Identity(), "root", 0}};
            SkeletalRigLayoutResult rigLayout;
            rigLayout.state                        = SkeletalPoseState::Ready;
            rigLayout.version                      = {rigId, rigGeneration, 1u, 777u};
            rigLayout.targetLayout.signature       = 777u;
            rigLayout.targetLayout.paths           = {"root"};
            rigLayout.targetLayout.referenceModels = {Matrix4::Identity()};
            rigSource.rigs[rigId]                  = std::move(rigLayout);
            assets                                 = {{mesh->GetUuid(), mesh}, {skin->GetUuid(), skin}};
            source = CreateTestSceneAssetSource(files, [this](const Uuid &id) -> AssetPtr {
                const auto found = assets.find(id);
                return found == assets.end() ? nullptr : found->second;
            });
        }
        void TearDown() override
        {
            source.reset();
            if (Interface<ISkeletalRigSource>::Get()->GetApi() == &rigSource) {
                Interface<ISkeletalRigSource>::Get()->UnRegister();
            }
            if (previousRigSource) {
                Interface<ISkeletalRigSource>::Get()->Register(*previousRigSource);
            }
            ShaderCompilerFactory::Get().Register(previous);
        }
        SceneSkeletalResult Resolve(const Uuid &material = {})
        {
            return source->ResolveSkeletal(mesh->GetUuid(), material, skin->GetUuid(), rigId, {API::VULKAN, 1});
        }
        IShaderCompiler                  *previous          = nullptr;
        ISkeletalRigSource               *previousRigSource = nullptr;
        ShaderCompilerSlang               compiler;
        MockRigSource                     rigSource;
        std::shared_ptr<ShaderFileSystem> files;
        std::shared_ptr<ReadyAsset<Mesh>> mesh          = std::make_shared<ReadyAsset<Mesh>>();
        std::shared_ptr<ReadyAsset<Skin>> skin          = std::make_shared<ReadyAsset<Skin>>();
        Uuid                              rigId         = Uuid::Create();
        Uuid                              rigGeneration = Uuid::Create();
        std::map<Uuid, AssetPtr>          assets;
        std::shared_ptr<ISceneResourceSource> source;
    };
} // namespace

TEST_F(SkeletalSceneAssets, ProductionMaterialAndReferenceBindingNeedNoAnimationProvider)
{
    const auto result = Resolve();
    if (const auto *error = std::get_if<RendererError>(&result))
        ADD_FAILURE() << error->message;
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneSkeletalResources>>(result));
    const auto ready = std::get<std::shared_ptr<const SceneSkeletalResources>>(result);
    ASSERT_NE(ready, nullptr);
    EXPECT_EQ(ready->binding->key.mesh, mesh->GetUuid());
    EXPECT_EQ(ready->binding->slotToBone.size(), 1u);
    EXPECT_EQ(ready->binding->slotToBone[0], 0u);
    EXPECT_EQ(ready->referenceModels.size(), 1u);
    ASSERT_EQ(ready->geometry->payloads.size(), 2u);
    const auto &techniques = ready->geometry->payloads[1]->material->techniques;
    ASSERT_EQ(techniques.size(), 2u);
    for (const auto &technique : techniques) {
        const auto found = std::ranges::find(technique.program.reflection.resources, std::string("gSkinningPalette"), &ShaderResource::name);
        ASSERT_NE(found, technique.program.reflection.resources.end());
        EXPECT_EQ(found->elementStride, sizeof(Vector4));
        EXPECT_EQ(found->bufferKind, ShaderBufferKind::STRUCTURED);
        EXPECT_EQ(found->access, ShaderResourceAccess::READ_ONLY);
    }
    EXPECT_TRUE(std::holds_alternative<RendererError>(source->ResolveMesh(mesh->GetUuid(), {}, {API::VULKAN, 1})));
    source.reset();
    assets.clear();
    mesh.reset();
    skin.reset();
    rigSource.rigs.clear();
    EXPECT_EQ(ready->binding->inverseBindMatrices.size(), 1u);
}

TEST_F(SkeletalSceneAssets, OddTriangleIndexCountPadsUploadWithoutChangingDrawRanges)
{
    auto &data      = mesh->Data();
    data.indexCount = 3;
    data.indexSize  = 3 * sizeof(uint16_t);
    data.indexData.resize(data.indexSize);
    data.subMeshes    = {{0, 3, 0}};
    const auto result = Resolve();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneSkeletalResources>>(result));
    const auto &payload = *std::get<std::shared_ptr<const SceneSkeletalResources>>(result)->geometry->payloads.front();
    ASSERT_TRUE(payload.mesh);
    const auto &lod = payload.mesh->lods.front();
    EXPECT_EQ(payload.bytes.size() % 4, 0u);
    EXPECT_EQ(lod.size, 6u);
    EXPECT_EQ(lod.command.indexCount, 3u);
    EXPECT_EQ(lod.sections.front().indexCount, 3u);
    EXPECT_EQ(payload.bytes.size(), lod.offset + lod.size + 2);
    EXPECT_EQ(std::memcmp(payload.bytes.data() + lod.offset, data.indexData.data(), data.indexSize), 0);
    EXPECT_EQ(payload.bytes.back(), 0);
}

TEST_F(SkeletalSceneAssets, ProductsOnlySelectionRetainsPipelineAndCompleteVertexInputs)
{
    test::ShaderCacheDirectory products("scene-selection");
    ShaderUsageStore::Clear();
    ShaderUsageStore::SetEnabled(true);
    const auto built = Resolve();
    ShaderUsageStore::SetEnabled(false);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneSkeletalResources>>(built));
    const auto usage = ShaderUsageStore::Snapshot();
    ASSERT_FALSE(usage.empty());
    GlobalVariantLayout pipeline;
    std::string         error;
    ASSERT_TRUE(pipeline.Load(*files, "aurora/config/pipeline_variants.slang", &error)) << error;
    ShaderResolver cook(nullptr, products.fs.Get(), *files, 0, 0);
    ASSERT_TRUE(BuildUsageCache(cook, usage, &error, &pipeline.schema)) << error;
    const auto manifest = test::TestProductManifest(DefaultShaderEnvironment(ShaderTarget::SPIRV));
    ASSERT_TRUE(WriteFileAtomic(*products.fs, "distribution.json", {manifest.begin(), manifest.end()}));
    ShaderCompilerFactory::Get().Register(nullptr);
    source = CreateTestSceneAssetSource(
        std::make_shared<ShaderFileSystem>(),
        [this](const Uuid &id) -> AssetPtr {
            const auto found = assets.find(id);
            return found == assets.end() ? nullptr : found->second;
        },
        products.fs);
    const auto restored = Resolve();
    if (const auto *failure = std::get_if<RendererError>(&restored))
        ADD_FAILURE() << failure->message;
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneSkeletalResources>>(restored));
    const auto &geometry = *std::get<std::shared_ptr<const SceneSkeletalResources>>(restored)->geometry;
    const auto &meshData = *geometry.payloads.front()->mesh;
    const auto  mask     = RenderVertexMask(meshData.streams, meshData.attributes);
    EXPECT_TRUE(mask.Test(VertexSemantic::POSITION));
    EXPECT_TRUE(mask.Test(VertexSemantic::JOINTS));
    for (const auto &technique : geometry.payloads.back()->material->techniques) {
        ASSERT_EQ(technique.variants.size(), 4u);
        EXPECT_TRUE(std::ranges::any_of(technique.variants, [](const auto &variant) {
            return std::ranges::any_of(variant.pipeline.entries, [](const auto &value) { return value.key == Name("SHADOWS") && value.value == 1; });
        }));
        for (const auto &variant : technique.variants)
            EXPECT_EQ(variant.vertexMask, mask.mask);
    }
}

TEST_F(SkeletalSceneAssets, RejectsStaticMaterialBeforePublishingSkeletalTuple)
{
    files->AddVirtualFile("custom/static.slang", R"(
        float4 VSMain(float3 position : POSITION) : SV_Position { return float4(position, 1); }
        float4 FSMain() : SV_Target { return 1; }
    )");
    files->AddVirtualFile("custom/static.slang.json", R"({"entries":["VSMain","FSMain"]})");
    auto                  material = std::make_shared<ReadyAsset<Material>>();
    MaterialTechniqueData technique;
    technique.tag               = "opaque";
    technique.program           = {.vertex   = {.relativePath = "custom/static.slang", .entry = "VSMain"},
                                   .fragment = {.relativePath = "custom/static.slang", .entry = "FSMain"}};
    material->Data().techniques = {technique};
    assets[material->GetUuid()] = material;
    const auto result           = Resolve(material->GetUuid());
    ASSERT_TRUE(std::holds_alternative<RendererError>(result));
    EXPECT_NE(std::get<RendererError>(result).message.find("SkinningBatch"), std::string::npos);
}

TEST_F(SkeletalSceneAssets, ProductChangeRefreshesTheWholeTupleAndRetainsPreviousBinding)
{
    const auto first = Resolve();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneSkeletalResources>>(first));
    const auto previous = std::get<std::shared_ptr<const SceneSkeletalResources>>(first);
    auto       nextMesh      = std::make_shared<ReadyAsset<Mesh>>();
    auto       nextSkin      = std::make_shared<ReadyAsset<Skin>>();
    const Uuid nextRigGen    = Uuid::Create();
    nextMesh->SetUuid(mesh->GetUuid());
    nextSkin->SetUuid(skin->GetUuid());
    nextMesh->Data()                                         = mesh->Data();
    nextSkin->Data()                                         = skin->Data();
    nextSkin->Data().binding.binds.front().inverseBind.v[12] = 1;
    auto nextRigLayout                                       = rigSource.rigs.at(rigId);
    nextRigLayout.version.generation                         = nextRigGen;
    nextRigLayout.version.revision                           = 2u;
    nextRigLayout.targetLayout.referenceModels.front().v[12] = -1;
    rigSource.rigs[rigId]                                    = nextRigLayout;
    assets                                                   = {{nextMesh->GetUuid(), nextMesh}, {nextSkin->GetUuid(), nextSkin}};
    const auto cached                                        = Resolve();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneSkeletalResources>>(cached));
    EXPECT_EQ(std::get<std::shared_ptr<const SceneSkeletalResources>>(cached), previous);

    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-skeletal-refresh-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    auto               *manager    = AssetManager::Get();
    const auto          bundle     = "skeletal-refresh-" + Uuid::Create().ToString();
    NativeFileSystemPtr filesystem = new NativeFileSystem(FilePath(root));
    manager->AddAssetProductBundle(new HashedAssetBundle(filesystem, bundle));
    const auto marker = std::static_pointer_cast<Asset<Skin>>(manager->CreateBuildAsset(skin->GetUuid(), Name("AuroraSkin")));
    ASSERT_NE(marker, nullptr);
    marker->Data()    = nextSkin->Data();
    const auto serial = manager->GetProductChangeSerial();
    ASSERT_TRUE(manager->SaveAsset(marker, bundle));
    EXPECT_GT(manager->GetProductChangeSerial(), serial);
    const auto refreshed = Resolve();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneSkeletalResources>>(refreshed));
    const auto ready = std::get<std::shared_ptr<const SceneSkeletalResources>>(refreshed);
    ASSERT_NE(ready, nullptr);
    EXPECT_NE(ready, previous);
    EXPECT_EQ(ready->binding->key.meshGeneration, nextMesh->GetInstanceId());
    EXPECT_EQ(ready->binding->key.skinGeneration, nextSkin->GetInstanceId());
    EXPECT_EQ(ready->binding->key.skeletonGeneration, nextRigGen);
    EXPECT_EQ(previous->binding->key.meshGeneration, mesh->GetInstanceId());
    EXPECT_FLOAT_EQ(previous->binding->inverseBindMatrices.front().v[12], 0);
    EXPECT_FLOAT_EQ(ready->binding->inverseBindMatrices.front().v[12], 1);
    EXPECT_FLOAT_EQ(ready->referenceModels.front().v[12], -1);
    source.reset();
    std::filesystem::remove_all(root, error);
    EXPECT_FALSE(error) << error.message();
}
