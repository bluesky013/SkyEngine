//
// Created on 2026/11/30.
//

#include <framework/asset/AssetManager.h>

#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <content/assets/WorldAsset.h>
#include <gtest/gtest.h>

#include <array>
#include <future>

using namespace sky;

namespace {
    class TransientValueAsset final : public AssetBase {
    public:
        uint32_t value = 1, bulkBytes = 0;
        Uuid     reference;
        void     SetTestRevision(uint64_t value)
        {
            revision = value;
        }
        const uint8_t *GetData() const override
        {
            return reinterpret_cast<const uint8_t *>(&value);
        }
    };

    class TransientValueHandler : public AssetHandlerBase {
    public:
        bool                     failSave = false, failLoad = false, supported = true, dirtyFactoryDependencies = false;
        bool                     bulkKeyEnabled  = false;
        mutable uint32_t         fullValidations = 0, metadataValidations = 0;
        std::shared_future<void> factoryWait, loadWait;
        AssetPtr                 CreateAsset() override
        {
            const auto asset = std::make_shared<TransientValueAsset>();
            if (dirtyFactoryDependencies)
                asset->AddDependencies(Uuid::Create());
            if (factoryWait.valid())
                asset->SetWaitHandle(factoryWait);
            return asset;
        }
        bool SaveChecked(OStreamArchive &archive, const AssetPtr &asset) override
        {
            const auto value = std::static_pointer_cast<TransientValueAsset>(asset);
            return !failSave && archive.Save(value->value) && archive.Save(value->bulkBytes) &&
                   archive.SaveRaw(reinterpret_cast<const char *>(value->reference.data), sizeof(Uuid));
        }
        bool Load(IStreamArchive &archive, const AssetPtr &asset) override
        {
            const auto value = std::static_pointer_cast<TransientValueAsset>(asset);
            if (loadWait.valid())
                asset->SetWaitHandle(loadWait);
            return !failLoad && archive.Load(value->value) && archive.Load(value->bulkBytes) &&
                   archive.LoadRaw(reinterpret_cast<char *>(value->reference.data), sizeof(Uuid));
        }
        ProductStatus
        ValidateTransient(const AssetPtr &asset, std::span<const uint8_t> bulk, std::vector<AssetProductReference> &references) const override
        {
            ++fullValidations;
            if (!supported)
                return AssetHandlerBase::ValidateTransient(asset, bulk, references);
            const auto value = std::static_pointer_cast<TransientValueAsset>(asset);
            if (value->value > 100 || value->bulkBytes != bulk.size())
                return {ProductError::InvalidData, "Invalid transient test data or bulk extent"};
            references.clear();
            if (value->reference)
                references.push_back({value->reference, "TransientValue"});
            return {};
        }
        ProductStatus TransientBulkKey(const AssetPtr &asset, std::vector<uint8_t> &out) const override
        {
            if (!bulkKeyEnabled)
                return AssetHandlerBase::TransientBulkKey(asset, out);
            const auto value = std::static_pointer_cast<TransientValueAsset>(asset)->bulkBytes;
            out.clear();
            for (uint32_t shift = 0; shift < 32; shift += 8)
                out.push_back(static_cast<uint8_t>(value >> shift));
            return {};
        }
        ProductStatus ValidateTransientMetadata(const AssetPtr &asset, uint64_t bytes, std::vector<AssetProductReference> &references) const override
        {
            ++metadataValidations;
            const auto value = std::static_pointer_cast<TransientValueAsset>(asset);
            if (!bulkKeyEnabled || value->value > 100 || value->bulkBytes != bytes)
                return {ProductError::InvalidData, "Invalid sealed transient metadata"};
            references.clear();
            if (value->reference)
                references.push_back({value->reference, "TransientValue"});
            return {};
        }
    };

    struct TransientWorldReferences {
        Uuid asset;
    };

    Uuid TransientComponentId(bool supported = true)
    {
        return Uuid::CreateWithSeed(Fnv1a32(supported ? "TransientReferenceComponent" : "TransientUnsupportedComponent"));
    }

    class TransientAssetMetadata final : public testing::Environment {
    public:
        void SetUp() override
        {
            SerializationContext::Get()
                ->Register<TransientWorldReferences>("TransientWorldReferences")
                .Member<&TransientWorldReferences::asset>("asset");
            auto *factory = ComponentFactory::Get();
            ASSERT_TRUE(factory->RegisterPersistentDataType(TransientComponentId(false), TypeInfoObj<TransientWorldReferences>::Get()->RtInfo()));
            ASSERT_TRUE(factory->RegisterPersistentDataType(TransientComponentId(), TypeInfoObj<TransientWorldReferences>::Get()->RtInfo(),
                                                            [](const void *data, std::vector<ComponentAssetReference> &out, std::string &) {
                                                                const auto id = static_cast<const TransientWorldReferences *>(data)->asset;
                                                                if (id)
                                                                    out.push_back({id, "TransientValue"});
                                                                return true;
                                                            }));
        }
    };
    const auto *transientAssetMetadata = testing::AddGlobalTestEnvironment(new TransientAssetMetadata());

    class AssetTransientTest : public testing::Test {
    protected:
        void SetUp() override
        {
            handler = new TransientValueHandler();
            manager.RegisterAssetHandler("TransientValue", handler);
            manager.RegisterAssetHandler<World>();
        }
        std::shared_ptr<TransientValueAsset> Make()
        {
            return std::static_pointer_cast<TransientValueAsset>(manager.CreateBuildAsset(Uuid::Create(), Name("TransientValue")));
        }
        AssetPtr MakeWorld(const Uuid &dependency, bool declareRoot = true, bool supported = true)
        {
            WorldCookInput input;
            WorldCookActor actor{Uuid::Create(), "transient actor", {}};
            actor.components.push_back({TypeInfo<TransformComponent>::RegisteredId(), Any(TransformData{})});
            actor.components.push_back({TransientComponentId(supported), Any(TransientWorldReferences{dependency})});
            input.actors.push_back(std::move(actor));
            if (declareRoot)
                input.roots.push_back({dependency, "TransientValue"});
            const auto world = std::static_pointer_cast<Asset<World>>(manager.CreateBuildAsset(Uuid::Create(), Name("World")));
            if (!world) {
                ADD_FAILURE() << "Missing World asset handler";
                return {};
            }
            std::string error;
            if (!CookWorldData(input, world->Data(), error)) {
                ADD_FAILURE() << error;
                return {};
            }
            if (declareRoot)
                world->AddDependencies(dependency);
            return world;
        }
        AssetManager           manager;
        TransientValueHandler *handler = nullptr;
    };
} // namespace

TEST_F(AssetTransientTest, AdmitsIndependentReadyCopiesWithoutFilesOrGlobalCache)
{
    auto leaf   = Make();
    leaf->value = 7;
    const std::array<uint8_t, 4> bulk{1, 2, 3, 4};
    leaf->bulkBytes = bulk.size();
    leaf->AddBulk(bulk.data(), bulk.size());
    auto root       = Make();
    root->reference = leaf->GetUuid();
    root->AddDependencies(leaf->GetUuid());
    const auto            rootId = root->GetUuid(), leafId = leaf->GetUuid();
    std::vector<AssetPtr> ready;
    const auto            status = manager.AdmitTransientProducts(std::array<AssetPtr, 2>{root, leaf}, ready);
    ASSERT_TRUE(status) << status.Describe();
    EXPECT_EQ(status.state, AssetCommitState::NotCommitted);
    ASSERT_EQ(ready.size(), 2U);
    EXPECT_TRUE(ready[0]->IsLoaded());
    EXPECT_TRUE(ready[1]->IsLoaded());
    ready[0]->BlockUntilLoaded();
    EXPECT_NE(ready[0], root);
    EXPECT_NE(ready[1], leaf);
    EXPECT_NE(ready[1]->GetInstanceId(), leaf->GetInstanceId());
    EXPECT_EQ(ready[1]->GetUuid(), leafId);
    EXPECT_EQ(ready[1]->ReadBulk(0, 4), (std::vector<uint8_t>{1, 2, 3, 4}));
    EXPECT_EQ(root->GetStatus(), AssetBase::Status::INITIAL);
    EXPECT_EQ(leaf->GetStatus(), AssetBase::Status::INITIAL);
    EXPECT_FALSE(manager.FindAsset(rootId));
    EXPECT_FALSE(manager.FindAsset(leafId));
    ASSERT_EQ(ready[0]->GetDependencies().size(), 1U);
    EXPECT_EQ(ready[0]->GetDependencies()[0], leafId);
    leaf->value = 99;
    EXPECT_EQ(std::static_pointer_cast<TransientValueAsset>(ready[1])->value, 7U);
    std::weak_ptr<AssetBase> retained = ready[1];
    auto                     heldRoot = ready[0];
    ready.clear();
    root.reset();
    leaf.reset();
    EXPECT_FALSE(retained.expired());
    heldRoot.reset();
    EXPECT_TRUE(retained.expired());
}

TEST_F(AssetTransientTest, RejectsBadSchemaAndBulkWithoutChangingPreviousOutput)
{
    const auto                   good = Make();
    const std::array<uint8_t, 4> bulk{1, 2, 3, 4};
    good->bulkBytes = bulk.size();
    good->AddBulk(bulk.data(), bulk.size());
    const auto            goodId = good->GetUuid();
    std::vector<AssetPtr> ready;
    ASSERT_TRUE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{good}, ready));
    const auto previous = ready[0];
    const auto bad      = Make();
    bad->value          = 101;
    AssetAdmissionStats stats{7, 11};
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{good, bad}, ready, &stats));
    ASSERT_EQ(ready.size(), 1U);
    EXPECT_EQ(ready[0], previous);
    EXPECT_TRUE(previous->IsLoaded());
    EXPECT_EQ(previous->ReadBulk(0, bulk.size()), (std::vector<uint8_t>{1, 2, 3, 4}));
    EXPECT_EQ(good->GetStatus(), AssetBase::Status::INITIAL);
    EXPECT_EQ(good->GetUuid(), goodId);
    EXPECT_EQ(good->value, 1U);
    EXPECT_TRUE(good->GetDependencies().empty());
    EXPECT_EQ(good->ReadBulk(0, bulk.size()), (std::vector<uint8_t>{1, 2, 3, 4}));
    EXPECT_EQ(stats.fullBulkValidations, 7U);
    EXPECT_EQ(stats.copiedBulkBytes, 11U);
    bad->value     = 1;
    bad->bulkBytes = 4;
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{bad}, ready));
    EXPECT_EQ(ready[0], previous);
    EXPECT_EQ(bad->GetStatus(), AssetBase::Status::INITIAL);
    EXPECT_FALSE(manager.FindAsset(good->GetUuid()));
}

TEST_F(AssetTransientTest, RejectsMissingUndeclaredAndMistypedDependencies)
{
    const auto leaf = Make(), root = Make();
    root->reference = leaf->GetUuid();
    std::vector<AssetPtr> ready;
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{root, leaf}, ready));
    root->AddDependencies(leaf->GetUuid());
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{root}, ready));
    manager.RegisterAssetHandler("OtherTransient", new TransientValueHandler());
    const auto wrongType = manager.CreateBuildAsset(leaf->GetUuid(), Name("OtherTransient"));
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{root, wrongType}, ready));
    root->reference = {};
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{root, leaf}, ready));
    EXPECT_TRUE(ready.empty());
}

TEST_F(AssetTransientTest, RejectsCyclesDuplicateProductsAndDuplicateEdges)
{
    const auto            independent = Make();
    std::vector<AssetPtr> ready;
    ASSERT_TRUE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{independent}, ready));
    const auto previous = ready[0];
    const auto a = Make(), b = Make();
    a->reference = b->GetUuid();
    b->reference = a->GetUuid();
    a->AddDependencies(b->GetUuid());
    b->AddDependencies(a->GetUuid());
    AssetAdmissionStats stats{13, 17};
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 3>{independent, a, b}, ready, &stats));
    ASSERT_EQ(ready.size(), 1U);
    EXPECT_EQ(ready[0], previous);
    EXPECT_TRUE(previous->IsLoaded());
    for (const auto &input : {independent, a, b}) {
        EXPECT_EQ(input->GetStatus(), AssetBase::Status::INITIAL);
        EXPECT_EQ(input->value, 1U);
        EXPECT_FALSE(manager.FindAsset(input->GetUuid()));
    }
    EXPECT_TRUE(independent->GetDependencies().empty());
    ASSERT_EQ(a->GetDependencies().size(), 1U);
    EXPECT_EQ(a->GetDependencies()[0], b->GetUuid());
    ASSERT_EQ(b->GetDependencies().size(), 1U);
    EXPECT_EQ(b->GetDependencies()[0], a->GetUuid());
    EXPECT_EQ(stats.fullBulkValidations, 13U);
    EXPECT_EQ(stats.copiedBulkBytes, 17U);
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{a, a}, ready));
    b->reference = {};
    b->ResetDependencies();
    a->AddDependencies(b->GetUuid());
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{a, b}, ready));
    ASSERT_EQ(ready.size(), 1U);
    EXPECT_EQ(ready[0], previous);
}

TEST_F(AssetTransientTest, RejectsUnownedSpoofedAndReplacedHandlerInputs)
{
    const auto unowned = std::make_shared<TransientValueAsset>();
    unowned->SetUuid(Uuid::Create());
    unowned->SetType(Name("TransientValue"));
    std::vector<AssetPtr> ready;
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{unowned}, ready).error, ProductError::OwnerConflict);
    const auto owned = Make();
    manager.RegisterAssetHandler("OtherTransient", new TransientValueHandler());
    owned->SetType(Name("OtherTransient"));
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{owned}, ready).error, ProductError::OwnerConflict);
    owned->SetType(Name("TransientValue"));
    manager.RegisterAssetHandler("TransientValue", new TransientValueHandler());
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{owned}, ready).error, ProductError::OwnerConflict);
}

TEST_F(AssetTransientTest, UnsupportedOrCodecFailuresRemainExplicit)
{
    const auto            product = Make();
    std::vector<AssetPtr> ready;
    handler->supported = false;
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready).error, ProductError::Unsupported);
    handler->supported = true;
    handler->failSave  = true;
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready));
    handler->failSave = false;
    handler->failLoad = true;
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready));
    EXPECT_TRUE(ready.empty());
    EXPECT_EQ(product->GetStatus(), AssetBase::Status::INITIAL);
}

TEST_F(AssetTransientTest, RejectsReadyAssetsAndOutOfBudgetBatches)
{
    const auto            product = Make();
    std::vector<AssetPtr> ready;
    ASSERT_TRUE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready));
    const auto accepted = ready[0];
    EXPECT_FALSE(manager.AdmitTransientProducts(ready, ready));
    EXPECT_EQ(ready[0], accepted);
    EXPECT_FALSE(manager.AdmitTransientProducts({}, ready));
    EXPECT_FALSE(manager.AdmitTransientProducts(std::vector<AssetPtr>(4097), ready));
    EXPECT_EQ(ready[0], accepted);
}

TEST_F(AssetTransientTest, RejectsDirtyFactoryDestinationsAndAsynchronousLoads)
{
    const auto            product = Make();
    std::vector<AssetPtr> ready;
    ASSERT_TRUE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready));
    const auto previous = ready[0];

    handler->dirtyFactoryDependencies = true;
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready).error, ProductError::OwnerConflict);
    EXPECT_EQ(ready[0], previous);
    handler->dirtyFactoryDependencies = false;

    std::promise<void> completion;
    const auto         pending = completion.get_future().share();
    handler->factoryWait       = pending;
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready).error, ProductError::OwnerConflict);
    EXPECT_EQ(ready[0], previous);
    handler->factoryWait = {};

    handler->loadWait = pending;
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{product}, ready).error, ProductError::InvalidData);
    EXPECT_EQ(ready[0], previous);
    EXPECT_EQ(product->GetStatus(), AssetBase::Status::INITIAL);
    EXPECT_TRUE(product->GetDependencies().empty());
    EXPECT_FALSE(product->GetWaitHandle().valid());
    EXPECT_FALSE(manager.FindAsset(product->GetUuid()));
    completion.set_value();
}

TEST_F(AssetTransientTest, ValidatesWorldReferencesWithoutCreatingRuntimeComponents)
{
    const auto leaf  = Make();
    const auto world = MakeWorld(leaf->GetUuid());
    ASSERT_TRUE(world);
    std::vector<AssetPtr> ready;
    const auto            status = manager.AdmitTransientProducts(std::array<AssetPtr, 2>{world, leaf}, ready);
    ASSERT_TRUE(status) << status.Describe();
    ASSERT_EQ(ready.size(), 2U);
    EXPECT_TRUE(ready[0]->IsLoaded());
    EXPECT_FALSE(ComponentFactory::Get()->Find(TransientComponentId()));
    const auto missing = MakeWorld(leaf->GetUuid(), false);
    ASSERT_TRUE(missing);
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{missing, leaf}, ready));
    const auto unsupported = MakeWorld(leaf->GetUuid(), true, false);
    ASSERT_TRUE(unsupported);
    EXPECT_EQ(manager.AdmitTransientProducts(std::array<AssetPtr, 2>{unsupported, leaf}, ready).error, ProductError::Unsupported);
    EXPECT_EQ(ready[0]->GetUuid(), world->GetUuid());
}

TEST_F(AssetTransientTest, SealedBulkSharesOnlyImmutableBytesAcrossIndependentValidatedWrappers)
{
    handler->bulkKeyEnabled             = true;
    const auto                   source = Make();
    const std::array<uint8_t, 4> bytes{1, 2, 3, 4};
    source->bulkBytes = bytes.size();
    source->AddBulk(bytes.data(), bytes.size());
    std::shared_ptr<const ImmutableAssetBulk> sealed;
    ASSERT_TRUE(manager.SealTransientBulk(source, sealed));
    ASSERT_NE(sealed, nullptr);
    EXPECT_EQ(handler->fullValidations, 1U);
    const auto first = Make();
    first->bulkBytes = bytes.size();
    first->value     = 17;
    first->SetTestRevision(9);
    ASSERT_TRUE(first->SetImmutableBulk(sealed));
    std::vector<AssetPtr> ready;
    ASSERT_TRUE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{first}, ready));
    EXPECT_EQ(handler->fullValidations, 1U);
    EXPECT_EQ(handler->metadataValidations, 3U);
    ASSERT_EQ(ready.size(), 1U);
    EXPECT_EQ(ready.front()->GetImmutableBulk(), sealed);
    EXPECT_NE(ready.front().get(), first.get());
    AssetPtr sameVersion;
    ASSERT_TRUE(manager.CloneBuildAsset(ready.front(), ready.front()->GetUuid(), sameVersion));
    EXPECT_EQ(sameVersion->GetUuid(), ready.front()->GetUuid());
    EXPECT_EQ(sameVersion->GetRevision(), 9U);
    EXPECT_NE(sameVersion->GetInstanceId(), ready.front()->GetInstanceId());
    EXPECT_NE(sameVersion, ready.front());
    EXPECT_EQ(sameVersion->GetImmutableBulk(), sealed);
    EXPECT_EQ(std::static_pointer_cast<TransientValueAsset>(sameVersion)->value, 17U);
    std::vector<AssetPtr> sameReady;
    ASSERT_TRUE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{sameVersion}, sameReady));
    EXPECT_NE(sameReady.front(), ready.front());
    EXPECT_EQ(sameReady.front()->GetUuid(), ready.front()->GetUuid());
    EXPECT_EQ(sameReady.front()->GetRevision(), 9U);
    EXPECT_EQ(sameReady.front()->GetImmutableBulk(), sealed);
    EXPECT_EQ(handler->fullValidations, 1U);
    const auto zeroRevision = Make();
    zeroRevision->SetTestRevision(0);
    const auto previousVersion = sameReady.front();
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{zeroRevision}, sameReady));
    EXPECT_EQ(sameReady.front(), previousVersion);
    AssetPtr fork;
    ASSERT_TRUE(manager.CloneBuildAsset(ready.front(), Uuid::Create(), fork));
    auto typed   = std::static_pointer_cast<TransientValueAsset>(fork);
    typed->value = 23;
    std::vector<AssetPtr> forked;
    ASSERT_TRUE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{fork}, forked));
    EXPECT_EQ(handler->fullValidations, 1U);
    EXPECT_EQ(forked.front()->GetImmutableBulk(), sealed);
    EXPECT_EQ(std::static_pointer_cast<TransientValueAsset>(ready.front())->value, 17U);
    EXPECT_EQ(std::static_pointer_cast<TransientValueAsset>(forked.front())->value, 23U);
    const uint8_t extra = 9;
    first->AddBulk(&extra, 1);
    EXPECT_FALSE(first->GetImmutableBulk());
    EXPECT_EQ(ready.front()->ReadBulk(0, 4), (std::vector<uint8_t>{1, 2, 3, 4}));
    EXPECT_EQ(forked.front()->ReadBulk(0, 4), (std::vector<uint8_t>{1, 2, 3, 4}));
    EXPECT_EQ(first->ReadBulk(0, 5), (std::vector<uint8_t>{1, 2, 3, 4, 9}));
}

TEST_F(AssetTransientTest, SealedBulkCannotBypassChangedHeaderOwnerOrReferenceClosure)
{
    handler->bulkKeyEnabled             = true;
    const auto                   source = Make();
    const std::array<uint8_t, 4> bytes{1, 2, 3, 4};
    source->bulkBytes = bytes.size();
    source->AddBulk(bytes.data(), bytes.size());
    std::shared_ptr<const ImmutableAssetBulk> sealed;
    ASSERT_TRUE(manager.SealTransientBulk(source, sealed));
    auto changed       = Make();
    changed->bulkBytes = 5;
    ASSERT_TRUE(changed->SetImmutableBulk(sealed));
    std::vector<AssetPtr> out{source};
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{changed}, out));
    EXPECT_EQ(out.front(), source);
    EXPECT_EQ(handler->fullValidations, 2U);
    changed->bulkBytes = 4;
    changed->reference = Uuid::Create();
    changed->AddDependencies(changed->reference);
    EXPECT_FALSE(manager.AdmitTransientProducts(std::array<AssetPtr, 1>{changed}, out));
    EXPECT_EQ(out.front(), source);
    AssetManager other;
    auto        *otherHandler    = new TransientValueHandler();
    otherHandler->bulkKeyEnabled = true;
    other.RegisterAssetHandler("TransientValue", otherHandler);
    const auto foreign = std::static_pointer_cast<TransientValueAsset>(other.CreateBuildAsset(Uuid::Create(), Name("TransientValue")));
    foreign->bulkBytes = 4;
    ASSERT_TRUE(foreign->SetImmutableBulk(sealed));
    ASSERT_TRUE(other.AdmitTransientProducts(std::array<AssetPtr, 1>{foreign}, out));
    EXPECT_EQ(otherHandler->fullValidations, 2U);
    EXPECT_EQ(otherHandler->metadataValidations, 0U);
    source->bulkBytes = 5;
    const auto old    = sealed;
    EXPECT_FALSE(manager.SealTransientBulk(source, sealed));
    EXPECT_EQ(sealed, old);
}
