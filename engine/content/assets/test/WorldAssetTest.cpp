#include <content/assets/WorldAsset.h>
#include <content/assets/WorldSource.h>

#include <core/archive/MemoryStreamArchive.h>
#include <core/math/Matrix4.h>
#include <core/math/Quaternion.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <span>
#include <sstream>

using namespace sky;

TEST(WorldComponentFieldsTest, SparseFieldsUseMetadataDefaultsAndTypedWire)
{
    const auto *context = SerializationContext::Get();
    ASSERT_NE(context, nullptr);
    const auto         component = TypeInfo<SimpleRotateComponent>::RegisteredId();
    const auto         schema    = TypeInfo<SimpleRotateData>::RegisteredId();
    WorldCookComponent decoded;
    std::string        error;
    ASSERT_TRUE(DecodeWorldComponentFields(component, schema, {}, decoded, error)) << error;
    ASSERT_NE(decoded.persistentData.GetAsConst<SimpleRotateData>(), nullptr);
    EXPECT_FLOAT_EQ(decoded.persistentData.GetAsConst<SimpleRotateData>()->speed, 1.F);
    decoded.persistentData.GetAs<SimpleRotateData>()->speed = -3.5F;
    std::vector<uint8_t> wire;
    ASSERT_TRUE(EncodeWorldComponentField(decoded, "Speed", wire, error)) << error;
    const WorldComponentField fields[]{{"Speed", wire}};
    WorldCookComponent        restored;
    ASSERT_TRUE(DecodeWorldComponentFields(component, schema, fields, restored, error)) << error;
    EXPECT_FLOAT_EQ(restored.persistentData.GetAsConst<SimpleRotateData>()->speed, -3.5F);
    std::vector<ComponentAssetReference> references;
    const auto                           collect = ComponentFactory::Get()->GetPersistentAssetReferences(component);
    ASSERT_NE(collect, nullptr);
    EXPECT_TRUE(collect(restored.persistentData.Data(), references, error));
    EXPECT_TRUE(references.empty());
    ASSERT_TRUE(DecodeWorldComponentFields(component, schema, {}, restored, error)) << error;
    EXPECT_FLOAT_EQ(restored.persistentData.GetAsConst<SimpleRotateData>()->speed, 1.F);
}

TEST(WorldComponentFieldsTest, MalformedSchemaFieldsAndNonFiniteValuesPreserveOutputs)
{
    SerializationContext::Get();
    const auto           component = TypeInfo<SimpleRotateComponent>::RegisteredId();
    const auto           schema    = TypeInfo<SimpleRotateData>::RegisteredId();
    WorldCookComponent   source{component, Any(SimpleRotateData{7.F})};
    std::string          error;
    std::vector<uint8_t> wire;
    ASSERT_TRUE(EncodeWorldComponentField(source, "Speed", wire, error)) << error;
    WorldCookComponent out    = source;
    const auto         reject = [&](const Uuid &type, const Uuid &data, std::vector<WorldComponentField> fields) {
        EXPECT_FALSE(DecodeWorldComponentFields(type, data, fields, out, error));
        EXPECT_EQ(out.componentType, component);
        ASSERT_NE(out.persistentData.GetAsConst<SimpleRotateData>(), nullptr);
        EXPECT_FLOAT_EQ(out.persistentData.GetAsConst<SimpleRotateData>()->speed, 7.F);
    };
    reject(Uuid::Create(), schema, {});
    reject(component, TypeInfo<TransformData>::RegisteredId(), {});
    reject(component, schema, {{"speed", wire}});
    reject(component, schema, {{"Speed", wire}, {"Speed", wire}});
    std::vector<uint8_t> otherType;
    ASSERT_TRUE(EncodeWorldComponentField({TypeInfo<TransformComponent>::RegisteredId(), Any(TransformData{})}, "parent", otherType, error)) << error;
    reject(component, schema, {{"Speed", otherType}});
    auto invalid = wire;
    invalid.push_back(0);
    reject(component, schema, {{"Speed", invalid}});
    invalid    = wire;
    invalid[0] = 255;
    reject(component, schema, {{"Speed", invalid}});
    ASSERT_GE(wire.size(), 4U);
    for (uint8_t mantissa : {uint8_t{0x80}, uint8_t{0xC0}}) {
        invalid                     = wire;
        invalid[invalid.size() - 4] = 0;
        invalid[invalid.size() - 3] = 0;
        invalid[invalid.size() - 2] = mantissa;
        invalid[invalid.size() - 1] = 0x7F;
        reject(component, schema, {{"Speed", invalid}});
    }
    auto previous = wire;
    EXPECT_FALSE(EncodeWorldComponentField(source, "unknown", wire, error));
    EXPECT_EQ(wire, previous);
    const auto collect = ComponentFactory::Get()->GetPersistentAssetReferences(component);
    ASSERT_NE(collect, nullptr);
    for (float value : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        source.persistentData.GetAs<SimpleRotateData>()->speed = value;
        EXPECT_FALSE(EncodeWorldComponentField(source, "Speed", wire, error));
        EXPECT_EQ(wire, previous);
        std::vector<ComponentAssetReference> references{{Uuid::Create(), "untouched"}};
        const auto                           id = references.front().uuid;
        EXPECT_FALSE(collect(source.persistentData.Data(), references, error));
        ASSERT_EQ(references.size(), 1U);
        EXPECT_EQ(references.front().uuid, id);
    }
}

namespace {
    enum class WorldBinaryUnit : uint32_t { LEGACY, PHYSICAL, END };
    struct WorldBinaryUnitData {
        uint32_t        required = 7;
        WorldBinaryUnit unit     = WorldBinaryUnit::LEGACY;
    };
    class WorldBinaryUnitComponent : public ComponentAdaptor<WorldBinaryUnitData> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryUnitComponent)
        void SetUnit(WorldBinaryUnit value)
        {
            data.unit = value;
        }
    };
    struct WorldBinaryLeaf {
        int32_t     number = -17;
        std::string text   = "typed leaf";
    };

    Uuid MetadataOnlyComponentId()
    {
        return Uuid::CreateWithSeed(Fnv1a32("WorldBinaryMetadataOnlyComponent"));
    }

    Uuid ValidatedMetadataComponentId()
    {
        return Uuid::CreateWithSeed(Fnv1a32("WorldBinaryValidatedMetadataComponent"));
    }

    bool ValidateLeaf(const void *data, std::string &error)
    {
        if (static_cast<const WorldBinaryLeaf *>(data)->number > 1000) {
            error = "Leaf number exceeds 1000";
            return false;
        }
        return true;
    }

    struct WorldBinaryFields {
        Vector2                      uv{1, 2};
        Vector3                      position{3, 4, 5};
        Vector4                      color{6, 7, 8, 9};
        Quaternion                   rotation;
        Matrix4                      matrix;
        Uuid                         reference = Uuid::Create();
        Name                         name      = Name("world binary name");
        std::string                  text      = "UTF-8 text";
        std::vector<uint32_t>        numbers{1, 2, 3};
        std::list<std::string>       labels{"first", "second"};
        std::vector<WorldBinaryLeaf> leaves{{}, {23, "second leaf"}};
        Any                          dynamic;
    };

    class WorldBinaryComponent : public ComponentAdaptor<WorldBinaryFields> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryComponent)
        WorldBinaryFields &MutableData()
        {
            return data;
        }
    };

    class WorldBinaryCountedComponent : public ComponentAdaptor<WorldBinaryLeaf> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryCountedComponent)
        WorldBinaryCountedComponent()
        {
            ++constructions;
        }
        inline static uint32_t constructions = 0;
    };

    class WorldBinaryNoStaticSchemaComponent : public ComponentBase {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryNoStaticSchemaComponent)
    };

    class WorldBinaryRequiredComponent : public ComponentAdaptor<WorldBinaryLeaf> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryRequiredComponent)
    };

    class WorldBinaryFailingComponent : public ComponentAdaptor<WorldBinaryLeaf> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryFailingComponent)
        bool TryAttachToWorld(std::string &error) override
        {
            error = "Binary component attachment rejected";
            return false;
        }
        void OnDetachFromWorld() override
        {
            ++detachments;
        }
        inline static uint32_t detachments = 0;
    };

    struct WorldBinaryDynamicValue {
        WorldBinaryDynamicValue()
        {
            ++constructions;
        }
        int32_t                number        = 31;
        inline static uint32_t constructions = 0;
    };

    struct WorldBinaryNonDefaultValue {
        explicit WorldBinaryNonDefaultValue(int32_t value) : number(value)
        {
        }
        int32_t number;
    };

    struct WorldBinaryAnyData {
        Any value;
    };

    class WorldBinaryAnyComponent : public ComponentAdaptor<WorldBinaryAnyData> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryAnyComponent)
    };

    struct OtherPolymorphicBase {
        virtual ~OtherPolymorphicBase() = default;
        uint64_t marker                 = 0x12345678;
    };

    class WorldBinaryMultipleComponent : public OtherPolymorphicBase, public ComponentAdaptor<WorldBinaryLeaf> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryMultipleComponent)
        void OnAttachToWorld() override
        {
            sawSubsystem = GetActor()->GetWorld()->GetSubSystem(Name("WorldBinaryTest")) != nullptr;
        }
        bool sawSubsystem = false;
    };

    struct WorldBinaryUnsupportedData {
        std::map<std::string, uint32_t> values;
    };
    class WorldBinaryUnsupportedComponent : public ComponentAdaptor<WorldBinaryUnsupportedData> {
    public:
        COMPONENT_RUNTIME_INFO(WorldBinaryUnsupportedComponent)
    };

    struct WorldBinaryConfig {
        uint32_t           count = 3;
        Vector3            gravity{0, -10, 0};
        Name               label = Name("subsystem config");
        std::vector<float> values{1.f, 2.f};
    };
    struct WorldBinarySubSystem : IWorldSubSystem {
        WorldBinaryConfig config;
    };

    class WorldAssetTypes : public testing::Environment {
    public:
        void SetUp() override
        {
            auto *context = SerializationContext::Get();
            context->Register<WorldBinaryUnit>("WorldBinaryUnit")
                .EnumRange(WorldBinaryUnit::LEGACY, WorldBinaryUnit::END)
                .Enum(WorldBinaryUnit::LEGACY, "Legacy")
                .Enum(WorldBinaryUnit::PHYSICAL, "Physical");
            context->Register<WorldBinaryUnitData>("WorldBinaryUnitData")
                .Member<&WorldBinaryUnitData::required>("required")
                .Member<&WorldBinaryUnitData::unit>("unit")
                .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(WorldBinaryUnit::LEGACY));
            context->Register<WorldBinaryUnitComponent>("WorldBinaryUnitComponent");
            context->Register<WorldBinaryLeaf>("WorldBinaryLeaf").Member<&WorldBinaryLeaf::number>("number").Member<&WorldBinaryLeaf::text>("text");
            context->Register<WorldBinaryFields>("WorldBinaryFields")
                .Member<&WorldBinaryFields::uv>("uv")
                .Member<&WorldBinaryFields::position>("position")
                .Member<&WorldBinaryFields::color>("color")
                .Member<&WorldBinaryFields::rotation>("rotation")
                .Member<&WorldBinaryFields::matrix>("matrix")
                .Member<&WorldBinaryFields::reference>("reference")
                .Member<&WorldBinaryFields::name>("name")
                .Member<&WorldBinaryFields::text>("text")
                .Member<&WorldBinaryFields::numbers>("numbers")
                .Member<&WorldBinaryFields::labels>("labels")
                .Member<&WorldBinaryFields::leaves>("leaves")
                .Member<&WorldBinaryFields::dynamic>("dynamic");
            context->Register<WorldBinaryComponent>("WorldBinaryComponent");
            context->Register<WorldBinaryCountedComponent>("WorldBinaryCountedComponent");
            context->Register<WorldBinaryNoStaticSchemaComponent>("WorldBinaryNoStaticSchemaComponent");
            context->Register<WorldBinaryRequiredComponent>("WorldBinaryRequiredComponent");
            context->Register<WorldBinaryFailingComponent>("WorldBinaryFailingComponent");
            context->Register<WorldBinaryDynamicValue>("WorldBinaryDynamicValue").Member<&WorldBinaryDynamicValue::number>("number");
            context->Register<WorldBinaryNonDefaultValue>("WorldBinaryNonDefaultValue")
                .Constructor<int32_t>()
                .Member<&WorldBinaryNonDefaultValue::number>("number");
            context->Register<WorldBinaryAnyData>("WorldBinaryAnyData").Member<&WorldBinaryAnyData::value>("value");
            context->Register<WorldBinaryAnyComponent>("WorldBinaryAnyComponent");
            context->Register<WorldBinaryMultipleComponent>("WorldBinaryMultipleComponent");
            context->Register<WorldBinaryUnsupportedData>("WorldBinaryUnsupportedData").Member<&WorldBinaryUnsupportedData::values>("values");
            context->Register<WorldBinaryUnsupportedComponent>("WorldBinaryUnsupportedComponent");
            context->Register<WorldBinaryConfig>("WorldBinaryConfig")
                .Member<&WorldBinaryConfig::count>("count")
                .Member<&WorldBinaryConfig::gravity>("gravity")
                .Member<&WorldBinaryConfig::label>("label")
                .Member<&WorldBinaryConfig::values>("values");
            auto *components = ComponentFactory::Get();
            ASSERT_TRUE(WorldSubSystemRegistry::Get().RegisterPersistentSchema(Name("WorldBinaryMetadataOnly"), {}));
            ASSERT_TRUE(components->RegisterPersistentDataType(MetadataOnlyComponentId(), TypeInfoObj<WorldBinaryLeaf>::Get()->RtInfo()));
            ASSERT_TRUE(
                components->RegisterPersistentDataType(ValidatedMetadataComponentId(), TypeInfoObj<WorldBinaryLeaf>::Get()->RtInfo(), ValidateLeaf));
            components->RegisterComponent<WorldBinaryUnitComponent>("WorldAssetTest");
            components->RegisterComponent<WorldBinaryComponent>("WorldAssetTest");
            components->RegisterComponent<WorldBinaryCountedComponent>("WorldAssetTest");
            components->RegisterComponent<WorldBinaryNoStaticSchemaComponent>("WorldAssetTest");
            components->RegisterComponent<WorldBinaryRequiredComponent>("WorldAssetTest", {Name("WorldBinaryTest")});
            components->RegisterComponent<WorldBinaryFailingComponent>("WorldAssetTest");
            components->RegisterComponent<WorldBinaryAnyComponent>("WorldAssetTest");
            components->RegisterComponent<WorldBinaryMultipleComponent>("WorldAssetTest");
            components->RegisterComponent<WorldBinaryUnsupportedComponent>("WorldAssetTest");
        }
    };

    const auto *worldAssetTypes = testing::AddGlobalTestEnvironment(new WorldAssetTypes());

    class WorldAssetTest : public testing::Test {
    protected:
        void SetUp() override
        {
            auto &registry = WorldSubSystemRegistry::Get();
            ASSERT_TRUE(registry.Register(Name("WorldBinaryTest"), {
                                                                       [](World &, const Any &config) -> std::unique_ptr<IWorldSubSystem> {
                                                                           auto result    = std::make_unique<WorldBinarySubSystem>();
                                                                           result->config = *config.GetAsConst<WorldBinaryConfig>();
                                                                           return result;
                                                                       },
                                                                       TypeInfoObj<WorldBinaryConfig>::Get()->RtInfo(),
                                                                       [] { return Any(std::in_place_type<WorldBinaryConfig>); },
                                                                       [](const Any &config, std::string &error) {
                                                                           if (!config.GetAsConst<WorldBinaryConfig>() ||
                                                                               config.GetAsConst<WorldBinaryConfig>()->count > 1024) {
                                                                               error = "Invalid test subsystem count";
                                                                               return false;
                                                                           }
                                                                           return true;
                                                                       },
                                                                   }));
        }
        void TearDown() override
        {
            WorldSubSystemRegistry::Get().Unregister(Name("WorldBinaryTest"));
        }

        std::vector<uint8_t> Encode(const WorldAssetData &data)
        {
            OMemoryArchive      stream;
            BinaryOutputArchive archive(stream);
            data.Save(archive);
            EXPECT_TRUE(archive.IsValid());
            const auto *bytes = reinterpret_cast<const uint8_t *>(stream.Data());
            return {bytes, bytes + stream.Size()};
        }
        bool Decode(std::span<const uint8_t> bytes, WorldAssetData &data)
        {
            IMemoryArchive     stream(bytes.data(), bytes.size());
            BinaryInputArchive archive(stream);
            data.Load(archive);
            return archive.IsValid() && data.IsLoadValid();
        }
        std::string Source(World &world)
        {
            OMemoryArchive    stream;
            JsonOutputArchive json(stream);
            SaveWorldJson(world, json);
            return {stream.Data(), stream.Size()};
        }
        bool Cook(std::string_view text, WorldAssetData &data, std::string &error)
        {
            IMemoryArchive stream(text.data(), text.size());
            return CookWorldJson(stream, data, error);
        }
    };
} // namespace

TEST_F(WorldAssetTest, AnyRequiresAReflectedDefaultConstructorWithoutConstructingDuringValidation)
{
    const auto supportedType   = TypeInfoObj<WorldBinaryDynamicValue>::Get()->RtInfo()->registeredId;
    const auto unsupportedType = TypeInfoObj<WorldBinaryNonDefaultValue>::Get()->RtInfo()->registeredId;
    const auto source          = [](const Uuid &valueType) {
        std::ostringstream text;
        text << R"({"assetRoots":[],"subSystems":[],"actors":[{"uuid":")" << Uuid::Create().ToString() << R"(","name":"Any","components":[{"type":")"
             << TypeInfo<WorldBinaryAnyComponent>::RegisteredId().ToString() << R"(","data":{"classId":")"
             << TypeInfo<WorldBinaryAnyData>::RegisteredId().ToString() << R"(","elements":{"value":{"classId":")" << valueType.ToString()
             << R"(","elements":{"number":37}}}}}]}]})";
        return text.str();
    };
    WorldBinaryDynamicValue::constructions = 0;
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(source(supportedType), cooked, error)) << error;
    ASSERT_TRUE(cooked.Validate(error)) << error;
    const auto     bytes = Encode(cooked);
    WorldAssetData loaded;
    ASSERT_TRUE(Decode(bytes, loaded)) << loaded.GetLoadError();
    EXPECT_EQ(WorldBinaryDynamicValue::constructions, 0u);
    WorldPtr world;
    ASSERT_TRUE(InstantiateWorldAsset(loaded, world, error)) << error;
    EXPECT_EQ(WorldBinaryDynamicValue::constructions, 1u);
    const auto *component = world->GetActors()[0]->GetComponent<WorldBinaryAnyComponent>();
    ASSERT_NE(component, nullptr);
    const auto *value = component->GetData().value.GetAsConst<WorldBinaryDynamicValue>();
    ASSERT_NE(value, nullptr);
    EXPECT_EQ(value->number, 37);

    WorldAssetData rejected;
    EXPECT_FALSE(Cook(source(unsupportedType), rejected, error));
    EXPECT_NE(error.find("no reflected default constructor"), std::string::npos);
    auto     badBytes     = bytes;
    uint32_t replacements = 0;
    for (auto it = badBytes.begin(); it != badBytes.end();) {
        it = std::search(it, badBytes.end(), std::begin(supportedType.data), std::end(supportedType.data));
        if (it == badBytes.end())
            break;
        std::copy(std::begin(unsupportedType.data), std::end(unsupportedType.data), it);
        it += sizeof(supportedType.data);
        ++replacements;
    }
    ASSERT_EQ(replacements, 2u);
    EXPECT_FALSE(Decode(badBytes, rejected));
    EXPECT_NE(rejected.GetLoadError().find("no reflected default constructor"), std::string::npos);
    EXPECT_TRUE(rejected.actors.empty());
    EXPECT_EQ(WorldBinaryDynamicValue::constructions, 1u);
}

TEST_F(WorldAssetTest, MetadataOwnerCanCookWithoutRuntimeComponentFactory)
{
    auto      *factory = ComponentFactory::Get();
    const auto id      = MetadataOnlyComponentId();
    ASSERT_EQ(factory->Find(id), nullptr);
    ASSERT_EQ(factory->GetPersistentDataType(id), TypeInfoObj<WorldBinaryLeaf>::Get()->RtInfo());
    EXPECT_FALSE(factory->RegisterPersistentDataType(id, TypeInfoObj<WorldBinaryFields>::Get()->RtInfo()));
    EXPECT_EQ(factory->GetPersistentDataType(id), TypeInfoObj<WorldBinaryLeaf>::Get()->RtInfo());

    const WorldPtr original = World::CreateWorld();
    auto          *actor    = original->CreateActor("Metadata only", false);
    ASSERT_NE(actor->AddComponent<WorldBinaryCountedComponent>(), nullptr);
    auto       source    = Source(*original);
    const auto runtimeId = TypeInfoObj<WorldBinaryCountedComponent>::Get()->RtInfo()->registeredId.ToString();
    const auto position  = source.find(runtimeId);
    ASSERT_NE(position, std::string::npos);
    source.replace(position, runtimeId.size(), id.ToString());
    WorldBinaryCountedComponent::constructions = 0;

    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(source, cooked, error)) << error;
    ASSERT_TRUE(cooked.Validate(error)) << error;
    WorldAssetData loaded;
    ASSERT_TRUE(Decode(Encode(cooked), loaded)) << loaded.GetLoadError();
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);
    WorldPtr instance;
    EXPECT_FALSE(InstantiateWorldAsset(loaded, instance, error));
    EXPECT_EQ(error, "Unknown or non-constructible World component: " + id.ToString());
    EXPECT_EQ(instance, nullptr);
}

TEST_F(WorldAssetTest, MetadataValidationRejectsCookAndColdBinaryWithoutRuntimeFactories)
{
    const auto validatedId = ValidatedMetadataComponentId();
    ASSERT_EQ(ComponentFactory::Get()->Find(validatedId), nullptr);
    const auto actorId = Uuid::Create();
    const auto source  = [&](const Uuid &componentId, int32_t number) {
        std::ostringstream text;
        text << R"({"assetRoots":[],"subSystems":[],"actors":[{"uuid":")" << actorId.ToString() << R"(","name":"Validated","components":[{"type":")"
             << componentId.ToString() << R"(","data":{"classId":")" << TypeInfo<WorldBinaryLeaf>::RegisteredId().ToString()
             << R"(","elements":{"number":)" << number << R"(,"text":"metadata validation"}}}]}]})";
        return text.str();
    };
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(source(validatedId, 1000), cooked, error)) << error;
    const auto original = cooked.actors.front().components.front().payload;
    const auto encoded  = Encode(cooked);
    EXPECT_FALSE(Cook(source(validatedId, 1001), cooked, error));
    EXPECT_EQ(error, "Leaf number exceeds 1000");
    EXPECT_EQ(cooked.actors.front().components.front().payload, original);

    WorldAssetData unchecked;
    ASSERT_TRUE(Cook(source(MetadataOnlyComponentId(), 1001), unchecked, error)) << error;
    const auto invalidPayload = unchecked.actors.front().components.front().payload;
    ASSERT_EQ(invalidPayload.size(), original.size());
    auto bad                                      = cooked;
    bad.actors.front().components.front().payload = invalidPayload;
    EXPECT_FALSE(bad.Validate(error));
    EXPECT_EQ(error, "Leaf number exceeds 1000");
    OMemoryArchive      output;
    BinaryOutputArchive writer(output);
    bad.Save(writer);
    EXPECT_FALSE(writer.IsValid());
    EXPECT_EQ(output.Size(), 0u);

    auto       bytes   = encoded;
    const auto payload = std::search(bytes.begin(), bytes.end(), original.begin(), original.end());
    ASSERT_NE(payload, bytes.end());
    std::copy(invalidPayload.begin(), invalidPayload.end(), payload);
    WorldAssetData loaded;
    EXPECT_FALSE(Decode(bytes, loaded));
    EXPECT_EQ(loaded.GetLoadError(), "Leaf number exceeds 1000");
    EXPECT_TRUE(loaded.actors.empty());
    ASSERT_TRUE(Decode(encoded, loaded)) << loaded.GetLoadError();
    EXPECT_EQ(loaded.actors.front().components.front().payload, original);
}

TEST_F(WorldAssetTest, TypedCookUsesMetadataWithoutConstructingComponents)
{
    WorldCookInput input;
    WorldCookActor actor{Uuid::Create(), "Typed actor", {}};
    actor.components.push_back({MetadataOnlyComponentId(), Any(WorldBinaryLeaf{42, "owned value"})});
    input.actors.push_back(std::move(actor));
    input.subSystems.push_back({"WorldBinaryTest", true, Any(WorldBinaryConfig{})});
    input.roots.push_back({Uuid::Create(), "ExampleProduct"});
    WorldBinaryCountedComponent::constructions = 0;
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(CookWorldData(input, cooked, error)) << error;
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0U);
    ASSERT_EQ(cooked.actors.size(), 1U);
    ASSERT_EQ(cooked.actors.front().components.size(), 1U);
    EXPECT_EQ(cooked.actors.front().components.front().dataType, TypeInfo<WorldBinaryLeaf>::RegisteredId());
    EXPECT_EQ(cooked.roots.front().uuid, input.roots.front().uuid);
    WorldAssetData loaded;
    ASSERT_TRUE(Decode(Encode(cooked), loaded)) << loaded.GetLoadError();
    EXPECT_EQ(Encode(loaded), Encode(cooked));
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0U);
    WorldCookInput decoded;
    ASSERT_TRUE(DecodeWorldData(loaded, decoded, error)) << error;
    ASSERT_EQ(decoded.actors.size(), 1U);
    EXPECT_EQ(decoded.actors.front().uuid, input.actors.front().uuid);
    const auto *leaf = decoded.actors.front().components.front().persistentData.GetAsConst<WorldBinaryLeaf>();
    ASSERT_NE(leaf, nullptr);
    WorldAssetData recooked;
    ASSERT_TRUE(CookWorldData(decoded, recooked, error)) << error;
    EXPECT_EQ(Encode(recooked), Encode(cooked));
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0U);
}

TEST_F(WorldAssetTest, TypedCookRejectsWrongSchemaAndPreservesPreviousOutput)
{
    WorldCookInput input;
    input.actors.push_back({Uuid::Create(), "Typed actor", {{MetadataOnlyComponentId(), Any(WorldBinaryLeaf{})}}});
    WorldAssetData output;
    std::string    error;
    ASSERT_TRUE(CookWorldData(input, output, error)) << error;
    const auto original                                    = Encode(output);
    input.actors.front().components.front().persistentData = Any(TransformData{});
    EXPECT_FALSE(CookWorldData(input, output, error));
    EXPECT_EQ(Encode(output), original);
    input.actors.front().components.front().persistentData = Any{};
    EXPECT_FALSE(CookWorldData(input, output, error));
    EXPECT_EQ(Encode(output), original);
    input.actors.front().components.front().persistentData = Any(WorldBinaryLeaf{});
    WorldBinaryConfig invalid;
    invalid.count = 2048;
    input.subSystems.push_back({"WorldBinaryTest", true, Any(invalid)});
    EXPECT_FALSE(CookWorldData(input, output, error));
    EXPECT_EQ(Encode(output), original);
}

TEST_F(WorldAssetTest, TypedCookRejectsHierarchyAndRecordBudgetBeforePublishing)
{
    WorldCookInput input;
    WorldAssetData output;
    std::string    error;
    ASSERT_TRUE(CookWorldData(input, output, error)) << error;
    const auto    original = Encode(output);
    const auto    id       = Uuid::Create();
    TransformData transform;
    transform.parent = id;
    input.actors.push_back({id, "Self parent", {{TypeInfo<TransformComponent>::RegisteredId(), Any(transform)}}});
    EXPECT_FALSE(CookWorldData(input, output, error));
    EXPECT_EQ(Encode(output), original);
    input.actors.clear();
    input.roots.resize(WorldAssetData::MAX_ROOTS + 1);
    EXPECT_FALSE(CookWorldData(input, output, error));
    EXPECT_EQ(Encode(output), original);
}

TEST_F(WorldAssetTest, MetadataOnlySubsystemCooksWithoutProvidingARuntimeFactory)
{
    const Name  name("WorldBinaryMetadataOnly");
    auto       &registry = WorldSubSystemRegistry::Get();
    const auto *schema   = registry.GetPersistentSchema(name);
    ASSERT_NE(schema, nullptr);
    EXPECT_FALSE(schema->factory);
    EXPECT_EQ(schema->configType, nullptr);
    EXPECT_FALSE(registry.IsRegistered(name));
    EXPECT_EQ(registry.GetRegistration(name), nullptr);
    EXPECT_FALSE(registry.RegisterPersistentSchema(name, {}));

    const WorldSubSystemFactory factory = [](World &, const Any &) { return std::make_unique<WorldBinarySubSystem>(); };
    EXPECT_FALSE(registry.RegisterPersistentSchema(Name("WorldBinaryInvalidSchemaFactory"), {factory, nullptr, {}, {}}));
    EXPECT_FALSE(registry.Register(
        name, {factory, TypeInfoObj<WorldBinaryConfig>::Get()->RtInfo(), [] { return Any(std::in_place_type<WorldBinaryConfig>); }, {}}));
    EXPECT_FALSE(registry.Register(name, {factory, nullptr, [] { return Any(std::in_place_type<WorldBinaryConfig>); }, {}}));

    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(R"({"assetRoots":[],"actors":[],"subSystems":[{"name":"WorldBinaryMetadataOnly","enabled":true}]})", cooked, error)) << error;
    ASSERT_TRUE(cooked.Validate(error)) << error;
    WorldAssetData loaded;
    ASSERT_TRUE(Decode(Encode(cooked), loaded)) << loaded.GetLoadError();
    ASSERT_TRUE(loaded.Validate(error)) << error;
    ASSERT_EQ(loaded.subSystems.size(), 1u);
    EXPECT_FALSE(loaded.subSystems[0].configType);
    EXPECT_TRUE(loaded.subSystems[0].payload.empty());

    WorldPtr retained = World::CreateWorld();
    WorldPtr output   = retained;
    EXPECT_EQ(registry.Create(name, *retained, {}), nullptr);
    EXPECT_FALSE(InstantiateWorldAsset(loaded, output, error));
    EXPECT_EQ(output.Get(), retained.Get());
    EXPECT_NE(error.find("World subsystem is unavailable"), std::string::npos);

    EXPECT_TRUE(registry.Register(name, {factory, nullptr, {}, {}}));
    EXPECT_TRUE(registry.IsRegistered(name));
    EXPECT_EQ(registry.GetPersistentSchema(name), schema);
    EXPECT_FALSE(registry.GetPersistentSchema(name)->factory);
    registry.Unregister(name);
    EXPECT_FALSE(registry.IsRegistered(name));
    EXPECT_EQ(registry.GetPersistentSchema(name), schema);
}

TEST_F(WorldAssetTest, BoundedEnumsValidateCookCaptureAndColdBinaryBeforePublication)
{
    const auto actorId = Uuid::Create();
    const auto source  = [&](std::string_view fields) {
        std::ostringstream json;
        json << R"({"assetRoots":[],"subSystems":[],"actors":[{"uuid":")" << actorId.ToString() << R"(","name":"Bounded","components":[{"type":")"
             << TypeInfo<WorldBinaryUnitComponent>::RegisteredId().ToString() << R"(","data":{"classId":")"
             << TypeInfo<WorldBinaryUnitData>::RegisteredId().ToString() << R"(","elements":{)" << fields << R"(}}}]}]})";
        return json.str();
    };
    WorldAssetData valid;
    std::string    error;
    ASSERT_TRUE(Cook(source(R"("required":7,"unit":1)"), valid, error)) << error;
    WorldPtr physical;
    ASSERT_TRUE(InstantiateWorldAsset(valid, physical, error)) << error;
    EXPECT_EQ(physical->GetActorByUuid(actorId)->GetComponent<WorldBinaryUnitComponent>()->GetData().unit, WorldBinaryUnit::PHYSICAL);
    WorldAssetData legacy;
    ASSERT_TRUE(Cook(source(R"("required":7)"), legacy, error)) << error;
    WorldPtr restored;
    ASSERT_TRUE(InstantiateWorldAsset(legacy, restored, error)) << error;
    EXPECT_EQ(restored->GetActorByUuid(actorId)->GetComponent<WorldBinaryUnitComponent>()->GetData().unit, WorldBinaryUnit::LEGACY);
    const auto original = valid.actors.front().components.front().payload;
    for (const auto *value : {"2", "4294967295", "18446744073709551615", "-1", "\"Physical\""}) {
        EXPECT_FALSE(Cook(source(std::string("\"required\":7,\"unit\":") + value), valid, error));
        EXPECT_EQ(valid.actors.front().components.front().payload, original);
    }
    for (const auto *fields : {R"("unit":1)", R"("required":7,"unexpected":0)", R"("required":7,"unit":1,"unit":0)"}) {
        EXPECT_FALSE(Cook(source(fields), valid, error));
        EXPECT_EQ(valid.actors.front().components.front().payload, original);
    }
    auto *component = physical->GetActorByUuid(actorId)->GetComponent<WorldBinaryUnitComponent>();
    component->SetUnit(WorldBinaryUnit::END);
    EXPECT_FALSE(CaptureWorldAsset(*physical, valid, error));
    EXPECT_EQ(valid.actors.front().components.front().payload, original);
    const auto encoded = Encode(valid);
    const auto record  = std::search(encoded.begin(), encoded.end(), original.begin(), original.end());
    ASSERT_NE(record, encoded.end());
    const auto offset = static_cast<size_t>(record - encoded.begin()) + original.size() - sizeof(uint32_t);
    for (uint32_t invalid : {2u, UINT32_MAX}) {
        auto bytes   = encoded;
        auto payload = original;
        for (size_t i = 0; i < sizeof(invalid); ++i) {
            bytes[offset + i]                             = static_cast<uint8_t>(invalid >> (i * 8));
            payload[payload.size() - sizeof(invalid) + i] = bytes[offset + i];
        }
        WorldAssetData rejected;
        EXPECT_FALSE(Decode(bytes, rejected));
        EXPECT_FALSE(rejected.GetLoadError().empty());
        auto bad                                      = valid;
        bad.actors.front().components.front().payload = std::move(payload);
        EXPECT_FALSE(bad.Validate(error));
        WorldPtr retained = restored;
        EXPECT_FALSE(InstantiateWorldAsset(bad, retained, error));
        EXPECT_EQ(retained.Get(), restored.Get());
    }
}

TEST_F(WorldAssetTest, CookSaveLoadAndValidationDoNotConstructLiveComponents)
{
    const WorldPtr original = World::CreateWorld();
    auto          *actor    = original->CreateActor("Counted", false);
    ASSERT_NE(actor->AddComponent<WorldBinaryCountedComponent>(), nullptr);
    const auto source                          = Source(*original);
    WorldBinaryCountedComponent::constructions = 0;

    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(source, cooked, error)) << error;
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);
    ASSERT_TRUE(cooked.Validate(error)) << error;
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);
    const auto bytes = Encode(cooked);
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);
    WorldAssetData loaded;
    ASSERT_TRUE(Decode(bytes, loaded)) << loaded.GetLoadError();
    ASSERT_TRUE(loaded.Validate(error)) << error;
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);
    WorldAssetData captured;
    ASSERT_TRUE(CaptureWorldAsset(*original, captured, error)) << error;
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);

    ASSERT_EQ(loaded.actors.size(), 1u);
    ASSERT_EQ(loaded.actors[0].components.size(), 1u);
    auto malformed = loaded;
    ASSERT_FALSE(malformed.actors[0].components[0].payload.empty());
    malformed.actors[0].components[0].payload.pop_back();
    EXPECT_FALSE(malformed.Validate(error));
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);

    const auto unsupportedType                        = TypeInfoObj<WorldBinaryNoStaticSchemaComponent>::Get()->RtInfo()->registeredId;
    auto       unsupported                            = loaded;
    unsupported.actors[0].components[0].componentType = unsupportedType;
    EXPECT_FALSE(unsupported.Validate(error));
    EXPECT_NE(error.find("static persistence schema"), std::string::npos);
    auto       unsupportedSource = source;
    const auto componentId       = TypeInfoObj<WorldBinaryCountedComponent>::Get()->RtInfo()->registeredId.ToString();
    const auto typePosition      = unsupportedSource.find(componentId);
    ASSERT_NE(typePosition, std::string::npos);
    unsupportedSource.replace(typePosition, componentId.size(), unsupportedType.ToString());
    EXPECT_FALSE(Cook(unsupportedSource, unsupported, error));
    EXPECT_NE(error.find("static persistence schema"), std::string::npos);
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 0u);

    WorldPtr instantiated;
    ASSERT_TRUE(InstantiateWorldAsset(loaded, instantiated, error)) << error;
    EXPECT_EQ(WorldBinaryCountedComponent::constructions, 1u);
    ASSERT_EQ(instantiated->GetActors().size(), 1u);
    EXPECT_NE(instantiated->GetActors()[0]->GetComponent<WorldBinaryCountedComponent>(), nullptr);
}

TEST_F(WorldAssetTest, TypedFieldsRoundTripWithoutJsonPayload)
{
    WorldPtr original  = World::CreateWorld();
    auto    *actor     = original->CreateActor("Typed", false);
    auto    *component = actor->AddComponent<WorldBinaryComponent>();
    ASSERT_NE(component, nullptr);
    auto &fields        = component->MutableData();
    fields.matrix.v[3]  = 19.25f;
    fields.matrix.v[14] = -42.f;
    fields.rotation.x   = .25f;
    fields.rotation.w   = .75f;
    fields.dynamic      = Any(WorldBinaryLeaf{73, "dynamic value"});
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*original, data, error)) << error;
    auto bytes = Encode(data);
    ASSERT_GT(bytes.size(), 12u);
    EXPECT_EQ(std::string(bytes.begin(), bytes.begin() + 4), "WRLD");
    EXPECT_EQ(bytes[4], WorldAssetData::CURRENT_VERSION);
    EXPECT_EQ(bytes[5], 0u);
    EXPECT_EQ(std::string(bytes.begin(), bytes.end()).find("\"classId\""), std::string::npos);
    WorldAssetData restored;
    ASSERT_TRUE(Decode(bytes, restored)) << restored.GetLoadError();
    WorldPtr world;
    ASSERT_TRUE(InstantiateWorldAsset(restored, world, error)) << error;
    ASSERT_EQ(world->GetActors().size(), 1u);
    const auto *result = world->GetActors()[0]->GetComponent<WorldBinaryComponent>();
    ASSERT_NE(result, nullptr);
    const auto &actual = result->GetData();
    EXPECT_EQ(actual.reference, fields.reference);
    EXPECT_EQ(actual.name.GetStr(), fields.name.GetStr());
    EXPECT_EQ(actual.text, fields.text);
    EXPECT_EQ(actual.numbers, fields.numbers);
    EXPECT_EQ(actual.labels, fields.labels);
    ASSERT_EQ(actual.leaves.size(), 2u);
    EXPECT_EQ(actual.leaves[1].number, 23);
    EXPECT_EQ(actual.position.z, 5.f);
    EXPECT_EQ(actual.uv.y, 2.f);
    EXPECT_EQ(actual.color.w, 9.f);
    EXPECT_EQ(actual.matrix.v[3], 19.25f);
    EXPECT_EQ(actual.matrix.v[14], -42.f);
    EXPECT_EQ(actual.rotation.x, .25f);
    ASSERT_NE(actual.dynamic.GetAsConst<WorldBinaryLeaf>(), nullptr);
    EXPECT_EQ(actual.dynamic.GetAsConst<WorldBinaryLeaf>()->number, 73);
}

TEST_F(WorldAssetTest, JsonCookPreservesReverseOrderedThreeLevelHierarchyAndTypedConfig)
{
    WorldPtr original = World::CreateWorld();
    auto    *child    = original->CreateActor("Child");
    auto    *parent   = original->CreateActor("Parent");
    auto    *root     = original->CreateActor("Root");
    child->AddComponent<WorldBinaryMultipleComponent>();
    root->GetComponent<TransformComponent>()->SetLocalTranslation({10, 0, 0});
    parent->GetComponent<TransformComponent>()->SetLocalTranslation({2, 0, 0});
    parent->GetComponent<TransformComponent>()->SetParentPreserveLocal(root->GetComponent<TransformComponent>());
    child->GetComponent<TransformComponent>()->SetLocalTranslation({3, 0, 0});
    child->GetComponent<TransformComponent>()->SetParentPreserveLocal(parent->GetComponent<TransformComponent>());
    WorldBinaryConfig config;
    config.count = 7;
    original->GetMutableWorldDesc()->subSystems.push_back({Name("WorldBinaryTest"), Any(config), true});
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(Source(*original), cooked, error)) << error;
    WorldAssetData loaded;
    ASSERT_TRUE(Decode(Encode(cooked), loaded)) << loaded.GetLoadError();
    WorldPtr restored;
    ASSERT_TRUE(InstantiateWorldAsset(loaded, restored, error)) << error;
    auto *restoredChild = restored->GetActorByUuid(child->GetUuid())->GetComponent<TransformComponent>();
    ASSERT_NE(restoredChild->GetParent(), nullptr);
    EXPECT_EQ(restoredChild->GetParent()->GetActor()->GetUuid(), parent->GetUuid());
    EXPECT_EQ(restoredChild->GetLocalTranslation().x, 3.f);
    EXPECT_EQ(restoredChild->GetWorldTransform().translation.x, 15.f);
    const auto *actual = static_cast<const WorldBinarySubSystem *>(restored->GetSubSystem(Name("WorldBinaryTest")));
    ASSERT_NE(actual, nullptr);
    EXPECT_EQ(actual->config.count, 7u);
    EXPECT_EQ(actual->config.gravity.y, -10.f);
    EXPECT_EQ(actual->config.label.GetStr(), "subsystem config");
    EXPECT_TRUE(restored->GetActorByUuid(child->GetUuid())->GetComponent<WorldBinaryMultipleComponent>()->sawSubsystem);
}

TEST_F(WorldAssetTest, MultipleInheritanceComponentUsesTypedFactoryAddressAdjustment)
{
    WorldPtr                       original  = World::CreateWorld();
    auto                          *actor     = original->CreateActor("Multiple", false);
    std::unique_ptr<ComponentBase> component = std::make_unique<WorldBinaryMultipleComponent>();
    ASSERT_TRUE(actor->AttachComponent(component));
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*original, data, error)) << error;
    WorldPtr restored;
    ASSERT_TRUE(InstantiateWorldAsset(data, restored, error)) << error;
    auto *base = restored->GetActors()[0]->GetComponent(TypeInfo<WorldBinaryMultipleComponent>::RegisteredId());
    ASSERT_NE(base, nullptr);
    EXPECT_EQ(static_cast<const WorldBinaryLeaf *>(base->GetPersistentData())->number, -17);
}

TEST_F(WorldAssetTest, InstantiationRejectsMissingRequiredSubsystemWithoutReplacingWorld)
{
    WorldPtr source = World::CreateWorld();
    source->CreateActor("Required", false)->AddComponent<WorldBinaryCountedComponent>();
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*source, data, error)) << error;
    data.actors.front().components.front().componentType = TypeInfo<WorldBinaryRequiredComponent>::RegisteredId();
    ASSERT_TRUE(data.Validate(error)) << error;

    WorldPtr retained = World::CreateWorld();
    retained->CreateActor("Existing");
    WorldPtr result = retained;
    EXPECT_FALSE(InstantiateWorldAsset(data, result, error));
    EXPECT_EQ(result.Get(), retained.Get());
    EXPECT_NE(error.find("requires world subsystem WorldBinaryTest"), std::string::npos);
    ASSERT_EQ(result->GetActors().size(), 1u);
    EXPECT_EQ(result->GetActors().front()->GetName(), "Existing");
}

TEST_F(WorldAssetTest, InstantiationPropagatesAttachmentFailureAndRollsBackCandidate)
{
    WorldPtr source = World::CreateWorld();
    source->CreateActor("Failing", false)->AddComponent<WorldBinaryCountedComponent>();
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*source, data, error)) << error;
    data.actors.front().components.front().componentType = TypeInfo<WorldBinaryFailingComponent>::RegisteredId();
    ASSERT_TRUE(data.Validate(error)) << error;

    WorldPtr       retained    = World::CreateWorld();
    WorldPtr       result      = retained;
    const uint32_t detachments = WorldBinaryFailingComponent::detachments;
    EXPECT_FALSE(InstantiateWorldAsset(data, result, error));
    EXPECT_EQ(result.Get(), retained.Get());
    EXPECT_NE(error.find("Binary component attachment rejected"), std::string::npos);
    EXPECT_EQ(WorldBinaryFailingComponent::detachments, detachments + 1);
}

TEST_F(WorldAssetTest, TruncatedOversizedVersionAndCountRecordsFailBeforePublishing)
{
    WorldPtr original = World::CreateWorld();
    original->CreateActor("Root");
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*original, data, error));
    const auto good = Encode(data);
    for (size_t size = 0; size < good.size(); ++size) {
        WorldAssetData rejected;
        ASSERT_FALSE(Decode(std::span(good.data(), size), rejected)) << size;
        EXPECT_TRUE(rejected.actors.empty());
    }
    for (const auto offset : {4u, 8u, 16u}) {
        auto bad = good;
        std::fill_n(bad.begin() + offset, 4, 0xFF);
        WorldAssetData rejected;
        EXPECT_FALSE(Decode(bad, rejected));
        EXPECT_FALSE(rejected.GetLoadError().empty());
    }
    auto bad = data;
    std::fill_n(bad.actors[0].components[0].payload.begin() + 17, 4, 0xFF);
    WorldPtr preserved = original;
    EXPECT_FALSE(InstantiateWorldAsset(bad, preserved, error));
    EXPECT_EQ(preserved.Get(), original.Get());
}

TEST_F(WorldAssetTest, InvalidJsonSchemaAndUnknownComponentDoNotReplaceCandidate)
{
    WorldPtr original = World::CreateWorld();
    original->CreateActor("Root");
    WorldAssetData candidate;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*original, candidate, error));
    const auto originalId = candidate.actors[0].uuid;
    for (const auto text : {"{}", "{\"actors\":3,\"assetRoots\":[],\"subSystems\":[]}",
                            "{\"actors\":[{\"uuid\":\"11111111-2222-4333-8444-555555555555\",\"name\":\"Unknown\",\"components\":[{\"type\":"
                            "\"AAAAAAAA-BBBB-4CCC-8DDD-EEEEEEEEEEEE\",\"data\":{}}]}],\"assetRoots\":[],\"subSystems\":[]}"}) {
        EXPECT_FALSE(Cook(text, candidate, error));
        EXPECT_FALSE(error.empty());
        EXPECT_EQ(candidate.actors[0].uuid, originalId);
    }
    const std::string deep = std::string(100, '[') + "0" + std::string(100, ']');
    EXPECT_FALSE(Cook(deep, candidate, error));
    EXPECT_NE(error.find("budget"), std::string::npos);
}

TEST_F(WorldAssetTest, SubsystemConstructionFailurePreservesTheExistingWorld)
{
    WorldPtr original = World::CreateWorld();
    original->CreateActor("Root");
    original->GetMutableWorldDesc()->subSystems.push_back({Name("WorldBinaryTest"), Any(WorldBinaryConfig{}), true});
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*original, data, error)) << error;
    auto registration    = *WorldSubSystemRegistry::Get().GetRegistration(Name("WorldBinaryTest"));
    registration.factory = [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> { return {}; };
    WorldSubSystemRegistry::Get().Unregister(Name("WorldBinaryTest"));
    ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("WorldBinaryTest"), std::move(registration)));
    WorldPtr preserved = original;
    EXPECT_FALSE(InstantiateWorldAsset(data, preserved, error));
    EXPECT_EQ(preserved.Get(), original.Get());
    EXPECT_FALSE(error.empty());
}

TEST_F(WorldAssetTest, CyclesMissingParentsUnknownSubsystemAndUnsupportedSchemaFail)
{
    WorldPtr       original = World::CreateWorld();
    auto          *first    = original->CreateActor("First");
    auto          *second   = original->CreateActor("Second");
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CaptureWorldAsset(*original, data, error));
    auto *transform = first->GetComponent<TransformComponent>();
    transform->SetParentPreserveLocal(second->GetComponent<TransformComponent>());
    ASSERT_TRUE(CaptureWorldAsset(*original, data, error));
    auto changed = data;
    changed.actors.erase(changed.actors.begin() + 1);
    EXPECT_FALSE(changed.Validate(error));
    WorldPtr preserved = original;
    EXPECT_FALSE(InstantiateWorldAsset(changed, preserved, error));
    EXPECT_EQ(preserved.Get(), original.Get());
    auto       cyclic   = Source(*original);
    const auto empty    = Uuid{}.ToString();
    const auto position = cyclic.find(empty);
    ASSERT_NE(position, std::string::npos);
    cyclic.replace(position, empty.size(), first->GetUuid().ToString());
    EXPECT_FALSE(Cook(cyclic, changed, error));
    changed = data;
    changed.actors.push_back(changed.actors[0]);
    EXPECT_FALSE(changed.Validate(error));
    changed = data;
    changed.subSystems.push_back({"UnknownWorldSubsystem", false, {}, {}});
    EXPECT_FALSE(changed.Validate(error));
    WorldPtr unsupported = World::CreateWorld();
    unsupported->CreateActor("Unsupported", false)->AddComponent<WorldBinaryUnsupportedComponent>();
    EXPECT_FALSE(CaptureWorldAsset(*unsupported, changed, error));
    EXPECT_FALSE(error.empty());
}

namespace {
    class BatchTransformObserver final : public ITransformEvent {
    public:
        void OnTransformChanged(const Transform &, const Transform &) override
        {
            ++calls;
            if (observe)
                observe();
        }
        size_t                calls = 0;
        std::function<void()> observe;
    };
} // namespace

TEST(TransformBatchTest, CommitsWholeHierarchyBeforeNotifying)
{
    const WorldPtr world  = World::CreateWorld();
    auto          *parent = world->CreateActor("Parent")->GetComponent<TransformComponent>();
    auto          *child  = world->CreateActor("Child")->GetComponent<TransformComponent>();
    auto          *leaf   = world->CreateActor("Leaf")->GetComponent<TransformComponent>();
    child->SetLocalTranslation({2, 0, 0});
    child->SetParentPreserveLocal(parent);
    leaf->SetLocalTranslation({3, 0, 0});
    leaf->SetParentPreserveLocal(child);
    Transform parentValue, childValue;
    parentValue.translation = {10, 0, 0};
    childValue.translation  = {4, 0, 0};
    const TransformUpdate        values[]{{parent, parentValue}, {child, childValue}};
    BatchTransformObserver       observer;
    EventBinder<ITransformEvent> binder;
    binder.Bind(&observer, parent->GetActor());
    bool accepted    = false;
    observer.observe = [&] {
        EXPECT_TRUE(accepted);
        EXPECT_FLOAT_EQ(parent->GetWorldTransform().translation.x, 10);
        EXPECT_FLOAT_EQ(child->GetWorldTransform().translation.x, 14);
        EXPECT_FLOAT_EQ(leaf->GetWorldTransform().translation.x, 17);
    };
    PreparedTransformUpdates batch;
    std::string              error;
    ASSERT_TRUE(PreparedTransformUpdates::Prepare(values, batch, error)) << error;
    EXPECT_EQ(observer.calls, 0U);
    EXPECT_FLOAT_EQ(parent->GetLocalTranslation().x, 0);
    ASSERT_TRUE(batch.Check(error)) << error;
    batch.Commit();
    EXPECT_EQ(observer.calls, 0U);
    EXPECT_FLOAT_EQ(leaf->GetWorldTransform().translation.x, 17);
    accepted = true;
    batch.Notify();
    EXPECT_EQ(observer.calls, 1U);
}

TEST(TransformBatchTest, RejectsChangedBaselinesAndPreservesPreparedOutputOnFailure)
{
    const WorldPtr world  = World::CreateWorld();
    auto          *actor  = world->CreateActor("Target");
    auto          *target = actor->GetComponent<TransformComponent>();
    Transform      value;
    value.translation = {7, 0, 0};
    const TransformUpdate    request[]{{target, value}};
    PreparedTransformUpdates batch;
    std::string              error;
    ASSERT_TRUE(PreparedTransformUpdates::Prepare(request, batch, error)) << error;
    const TransformUpdate duplicate[]{{target, value}, {target, value}};
    EXPECT_FALSE(PreparedTransformUpdates::Prepare(duplicate, batch, error));
    auto invalid    = value;
    invalid.scale.x = std::numeric_limits<float>::quiet_NaN();
    const TransformUpdate nonfinite[]{{target, invalid}};
    EXPECT_FALSE(PreparedTransformUpdates::Prepare(nonfinite, batch, error));
    ASSERT_TRUE(batch.Check(error));
    target->SetLocalTranslation({3, 0, 0});
    EXPECT_FALSE(batch.Check(error));
    EXPECT_FLOAT_EQ(target->GetLocalTranslation().x, 3);
    ASSERT_TRUE(PreparedTransformUpdates::Prepare(request, batch, error));
    actor->RemoveComponent<TransformComponent>();
    target = actor->AddComponent<TransformComponent>();
    EXPECT_FALSE(batch.Check(error));
    EXPECT_FLOAT_EQ(target->GetLocalTranslation().x, 0);
}

TEST(TransformBatchTest, DetectsDescendantMembershipAndSkipsTargetsRemovedDuringNotification)
{
    const WorldPtr world      = World::CreateWorld();
    auto          *parent     = world->CreateActor("Parent")->GetComponent<TransformComponent>();
    auto          *childActor = world->CreateActor("Child");
    auto          *child      = childActor->GetComponent<TransformComponent>();
    child->SetParentPreserveLocal(parent);
    Transform value;
    value.translation = {5, 0, 0};
    const TransformUpdate    request[]{{parent, value}};
    PreparedTransformUpdates batch;
    std::string              error;
    ASSERT_TRUE(PreparedTransformUpdates::Prepare(request, batch, error));
    auto *extra = world->CreateActor("Extra")->GetComponent<TransformComponent>();
    extra->SetParentPreserveLocal(parent);
    EXPECT_FALSE(batch.Check(error));
    ASSERT_TRUE(PreparedTransformUpdates::Prepare(request, batch, error));
    BatchTransformObserver       parentObserver, childObserver;
    EventBinder<ITransformEvent> parentBinder, childBinder;
    parentBinder.Bind(&parentObserver, parent->GetActor());
    childBinder.Bind(&childObserver, childActor);
    parentObserver.observe = [&] { childActor->RemoveComponent<TransformComponent>(); };
    ASSERT_TRUE(batch.Check(error));
    batch.Commit();
    batch.Notify();
    EXPECT_EQ(parentObserver.calls, 1U);
    EXPECT_EQ(childObserver.calls, 0U);
    EXPECT_FLOAT_EQ(extra->GetWorldTransform().translation.x, 5);
}

TEST_F(WorldAssetTest, SelectedCaptureFiltersToolsBeforeInspectingTheirPersistentSchema)
{
    const auto world = World::CreateWorld();
    auto      *scene = world->CreateActor("Scene");
    auto      *tool  = world->CreateActor("Editor tool", false);
    tool->AddComponent<WorldBinaryNoStaticSchemaComponent>();
    WorldAssetData captured;
    std::string    error;
    EXPECT_FALSE(CaptureWorldAsset(*world, captured, error));
    const Uuid selected[] = {scene->GetUuid()};
    ASSERT_TRUE(CaptureWorldAsset(*world, selected, captured, error)) << error;
    ASSERT_EQ(captured.actors.size(), 1U);
    EXPECT_EQ(captured.actors.front().uuid, scene->GetUuid());
    const auto saved       = captured.actors.front().uuid;
    const Uuid duplicate[] = {scene->GetUuid(), scene->GetUuid()};
    EXPECT_FALSE(CaptureWorldAsset(*world, duplicate, captured, error));
    EXPECT_EQ(captured.actors.front().uuid, saved);
    const Uuid missing[] = {Uuid::Create()};
    EXPECT_FALSE(CaptureWorldAsset(*world, missing, captured, error));
    EXPECT_EQ(captured.actors.front().uuid, saved);
    ASSERT_TRUE(CaptureWorldAsset(*world, std::span<const Uuid>{}, captured, error));
    EXPECT_TRUE(captured.actors.empty());
}

TEST_F(WorldAssetTest, SelectedCaptureRejectsAParentOutsideTheSelection)
{
    const auto world  = World::CreateWorld();
    auto      *parent = world->CreateActor("Tool parent");
    auto      *scene  = world->CreateActor("Scene");
    scene->GetComponent<TransformComponent>()->SetParentPreserveLocal(parent->GetComponent<TransformComponent>());
    const Uuid     selected[] = {scene->GetUuid()};
    WorldAssetData captured;
    std::string    error;
    EXPECT_FALSE(CaptureWorldAsset(*world, selected, captured, error));
    EXPECT_TRUE(captured.actors.empty());
}

TEST_F(WorldAssetTest, CookedWorldV2PreservesStreamingCellsMetadataAndInstantiatesStreaming)
{
    const auto world = World::CreateWorld();
    ASSERT_TRUE(world->Build(WorldDesc{}));
    auto *rootActor = world->CreateActor("PersistentSun");

    auto      &streaming = world->GetStreaming();
    const Uuid hlodId    = Uuid::Create();
    const Uuid cellId    = Uuid::Create();
    const Uuid cellActorId = Uuid::Create();
    std::string error;
    {
        std::vector<std::unique_ptr<Actor>> defs;
        auto actor = std::make_unique<Actor>(cellActorId);
        actor->SetName("StreamedTower");
        actor->AddComponent<TransformComponent>()->SetLocalTranslation({128.f, 0.f, 128.f});
        defs.push_back(std::move(actor));
        WorldCellDesc desc;
        desc.hasBounds     = true;
        desc.bounds        = AABB{{0.f, 0.f, 0.f}, {256.f, 120.f, 256.f}};
        desc.loadRadius    = 350.f;
        desc.unloadRadius  = 500.f;
        desc.hlodCell      = hlodId;
        desc.initialTarget = WorldCellTarget::Unloaded;
        ASSERT_TRUE(streaming.AddCell(cellId, defs, error, desc)) << error;
    }

    // 1. Capture -> Binary RoundTrip -> Instantiate
    WorldAssetData captured;
    ASSERT_TRUE(CaptureWorldAsset(*world, captured, error)) << error;
    ASSERT_EQ(captured.actors.size(), 1u);
    EXPECT_EQ(captured.actors[0].uuid, rootActor->GetUuid());
    ASSERT_EQ(captured.cells.size(), 1u);
    EXPECT_EQ(captured.cells[0].id, cellId);
    EXPECT_TRUE(captured.cells[0].desc.hasBounds);
    EXPECT_FLOAT_EQ(captured.cells[0].desc.bounds.max.x, 256.f);
    EXPECT_FLOAT_EQ(captured.cells[0].desc.loadRadius, 350.f);
    EXPECT_FLOAT_EQ(captured.cells[0].desc.unloadRadius, 500.f);
    EXPECT_EQ(captured.cells[0].desc.hlodCell, hlodId);
    ASSERT_EQ(captured.cells[0].actors.size(), 1u);
    EXPECT_EQ(captured.cells[0].actors[0].uuid, cellActorId);

    WorldAssetData loaded;
    ASSERT_TRUE(Decode(Encode(captured), loaded)) << loaded.GetLoadError();
    ASSERT_EQ(loaded.cells.size(), 1u);
    EXPECT_EQ(loaded.cells[0].id, cellId);
    EXPECT_EQ(loaded.cells[0].desc.hlodCell, hlodId);
    EXPECT_FLOAT_EQ(loaded.cells[0].desc.loadRadius, 350.f);

    WorldPtr instantiated;
    ASSERT_TRUE(InstantiateWorldAsset(loaded, instantiated, error)) << error;
    ASSERT_NE(instantiated, nullptr);
    ASSERT_NE(instantiated->FindStreaming(), nullptr);
    EXPECT_TRUE(instantiated->FindStreaming()->HasCell(cellId));
    EXPECT_EQ(instantiated->FindStreaming()->GetCellDesc(cellId).hlodCell, hlodId);
    EXPECT_EQ(instantiated->GetActorByUuid(cellActorId), nullptr);

    // Spatial update activates the streamed cell actor.
    instantiated->GetStreaming().UpdateSpatial({100.f, 0.f, 100.f}, {});
    for (int i = 0; i < 4; ++i)
        instantiated->GetStreaming().Tick();
    EXPECT_EQ(instantiated->FindStreaming()->GetState(cellId), WorldCellState::Active);
    EXPECT_NE(instantiated->GetActorByUuid(cellActorId), nullptr);

    // 2. JSON Save -> CookWorldJson round-trip preserves streaming cells & metadata!
    OMemoryArchive jsonOut;
    {
        JsonOutputArchive archive(jsonOut);
        SaveWorldJson(*world, archive);
    }
    IMemoryArchive jsonIn(jsonOut.Data(), jsonOut.Size());
    WorldAssetData cookedFromJson;
    ASSERT_TRUE(CookWorldJson(jsonIn, cookedFromJson, error)) << error;
    ASSERT_EQ(cookedFromJson.cells.size(), 1u);
    EXPECT_EQ(cookedFromJson.cells[0].id, cellId);
    EXPECT_TRUE(cookedFromJson.cells[0].desc.hasBounds);
    EXPECT_FLOAT_EQ(cookedFromJson.cells[0].desc.bounds.max.y, 120.f);
    EXPECT_EQ(cookedFromJson.cells[0].desc.hlodCell, hlodId);
    ASSERT_EQ(cookedFromJson.cells[0].actors.size(), 1u);
    EXPECT_EQ(cookedFromJson.cells[0].actors[0].uuid, cellActorId);
}
