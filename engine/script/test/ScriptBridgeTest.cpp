//
// Created on 2026/12/14.
//

#include <gtest/gtest.h>

#include <framework/serialization/SerializationContext.h>
#include <script/IScriptBackend.h>
#include <script/ScriptBackendRegistry.h>
#include <script/ScriptHostApi.h>
#include <script/ScriptReflectionBridge.h>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::script;

namespace {

    enum class TestSignedEnum : int8_t {
        Neg  = -5,
        Zero = 0,
        Pos  = 3,
    };

    enum class TestUnsignedEnum : uint8_t {
        Alpha = 1,
        Beta  = 2,
    };

    struct TestInner {
        int8_t  tinySigned   = -1;
        int16_t shortSigned  = -500;
        uint8_t tinyUnsigned = 12;
        float   value        = 1.5f;
    };

    struct TestOuter {
        TestInner                  inner;
        TestSignedEnum             signedEnum   = TestSignedEnum::Neg;
        TestUnsignedEnum           unsignedEnum = TestUnsignedEnum::Alpha;
        std::string                label        = "init";
        std::vector<int32_t>       numbers;
        std::vector<std::string>   tags;
        std::array<float, 3>       triple{1.0f, 2.0f, 3.0f};
        std::optional<int32_t>     maybeCount;
        std::map<std::string, int32_t> scores;
        int32_t                        labelChangeCount = 0;

        void OnLabelChanged()
        {
            ++labelChangeCount;
        }

        int32_t SumWith(int32_t delta) const
        {
            return static_cast<int32_t>(inner.value) + delta;
        }

        void ScaleInner(float factor)
        {
            inner.value *= factor;
        }
    };

    class DummyRuntime final : public IScriptRuntime {
    public:
        explicit DummyRuntime(ScriptBackendDesc inDesc) : desc(std::move(inDesc))
        {
        }

        const ScriptBackendDesc &GetDesc() const override
        {
            return desc;
        }

        bool IsInitialized() const override
        {
            return initialized;
        }

        ScriptDiagnostic Init(const ScriptRuntimeConfig &) override
        {
            initialized = true;
            return ScriptDiagnostic::Success();
        }

        void Shutdown() override
        {
            initialized = false;
        }

    private:
        ScriptBackendDesc desc;
        bool              initialized = false;
    };

    class DummyBackend final : public IScriptBackend {
    public:
        explicit DummyBackend(ScriptBackendDesc inDesc) : runtime(std::move(inDesc))
        {
        }

        const ScriptBackendDesc &GetDesc() const override
        {
            return runtime.GetDesc();
        }

        IScriptRuntime *GetDefaultRuntime() override
        {
            return &runtime;
        }

    private:
        DummyRuntime runtime;
    };

    void RegisterScriptBridgeTestTypes()
    {
        auto *ctx = SerializationContext::Get();
        ctx->Register<TestSignedEnum>("ScriptTestSignedEnum")
            .Enum(TestSignedEnum::Neg, "Neg")
            .Enum(TestSignedEnum::Zero, "Zero")
            .Enum(TestSignedEnum::Pos, "Pos");
        ctx->Register<TestUnsignedEnum>("ScriptTestUnsignedEnum")
            .Enum(TestUnsignedEnum::Alpha, "Alpha")
            .Enum(TestUnsignedEnum::Beta, "Beta");
        ctx->Register<TestInner>("ScriptTestInner")
            .Member<&TestInner::tinySigned>("tinySigned")
            .Member<&TestInner::shortSigned>("shortSigned")
            .Member<&TestInner::tinyUnsigned>("tinyUnsigned")
            .Member<&TestInner::value>("value");
        ctx->Register<TestOuter>("ScriptTestOuter")
            .Member<&TestOuter::inner>("inner")
            .Member<&TestOuter::signedEnum>("signedEnum")
            .Member<&TestOuter::unsignedEnum>("unsignedEnum")
            .Member<&TestOuter::label>("label")
            .OnChanged<&TestOuter::OnLabelChanged>()
            .Member<&TestOuter::numbers>("numbers")
            .Member<&TestOuter::tags>("tags")
            .Member<&TestOuter::triple>("triple")
            .Member<&TestOuter::maybeCount>("maybeCount")
            .Member<&TestOuter::scores>("scores")
            .MemberFunction<&TestOuter::SumWith>("SumWith")
            .MemberFunction<&TestOuter::ScaleInner>("ScaleInner");
    }

} // namespace

int main(int argc, char *argv[])
{
    testing::InitGoogleTest(&argc, argv);
    RegisterScriptBridgeTestTypes();
    return RUN_ALL_TESTS();
}

TEST(ScriptBackendRegistryTest, MultiBackendCoexistenceAndRouting)
{
    auto &registry = ScriptBackendRegistry::Get();
    registry.Clear();

    DummyBackend pyBackend(ScriptBackendDesc{
        "python",
        "CPython",
        ScriptExecutionModel::INTERPRETED,
        ScriptCapabilities::EVAL_STRING | ScriptCapabilities::RUN_FILE | ScriptCapabilities::REFLECTION_BRIDGE,
        {".py"},
    });
    DummyBackend monoBackend(ScriptBackendDesc{
        "csharp",
        "C# Mono",
        ScriptExecutionModel::JIT_MANAGED,
        ScriptCapabilities::LOAD_MODULE | ScriptCapabilities::STATIC_C_ABI,
        {".cs", ".dll"},
    });

    EXPECT_TRUE(registry.Register("python", &pyBackend));
    EXPECT_FALSE(registry.Register("Python", &pyBackend));
    EXPECT_TRUE(registry.Register("csharp", &monoBackend));

    EXPECT_EQ(registry.Find("PYTHON"), &pyBackend);
    EXPECT_EQ(registry.Find("csharp"), &monoBackend);
    EXPECT_EQ(registry.FindByExtension(".PY"), &pyBackend);
    EXPECT_EQ(registry.FindByExtension(".dll"), &monoBackend);
    EXPECT_EQ(registry.FindByExtension(".lua"), nullptr);

    const auto ids = registry.GetLanguageIds();
    ASSERT_EQ(ids.size(), 2u);
    EXPECT_EQ(ids[0], "csharp");
    EXPECT_EQ(ids[1], "python");

    registry.Unregister("python");
    EXPECT_FALSE(registry.Has("python"));
    EXPECT_TRUE(registry.Has("csharp"));
    registry.Clear();
}

TEST(ScriptReflectionBridgeTest, SignedIntegersAndRangeValidation)
{
    const auto *innerNode = ScriptReflectionBridge::FindTypeNode("ScriptTestInner");
    ASSERT_NE(innerNode, nullptr);

    ScriptObject obj;
    ASSERT_TRUE(ScriptReflectionBridge::Construct(*innerNode, {}, obj));

    ScriptObject tinyField;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(obj, "tinySigned", tinyField));
    int64_t readSigned = 0;
    ASSERT_TRUE(ScriptReflectionBridge::ReadInt64(tinyField.Info(), tinyField.ConstData(), readSigned));
    EXPECT_EQ(readSigned, -1);

    ScriptObject shortField;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(obj, "shortSigned", shortField));
    ASSERT_TRUE(ScriptReflectionBridge::ReadInt64(shortField.Info(), shortField.ConstData(), readSigned));
    EXPECT_EQ(readSigned, -500);

    Any outOfRange;
    const auto overflowDiag = ScriptReflectionBridge::MakeInt64(TypeInfo<int8_t>::RtInfo(), 200, outOfRange);
    EXPECT_EQ(overflowDiag.code, ScriptErrorCode::OVERFLOW_RANGE);

    const auto negUnsignedDiag = ScriptReflectionBridge::MakeInt64(TypeInfo<uint8_t>::RtInfo(), -1, outOfRange);
    EXPECT_EQ(negUnsignedDiag.code, ScriptErrorCode::OVERFLOW_RANGE);

    Any validSigned;
    ASSERT_TRUE(ScriptReflectionBridge::MakeInt64(TypeInfo<int8_t>::RtInfo(), -42, validSigned));
    ASSERT_TRUE(ScriptReflectionBridge::SetMember(obj, "tinySigned", validSigned));
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(obj, "tinySigned", tinyField));
    ASSERT_TRUE(ScriptReflectionBridge::ReadInt64(tinyField.Info(), tinyField.ConstData(), readSigned));
    EXPECT_EQ(readSigned, -42);
}

TEST(ScriptReflectionBridgeTest, NestedStructInPlaceMutationAndConstEnforcement)
{
    const auto *outerNode = ScriptReflectionBridge::FindTypeNode("ScriptTestOuter");
    ASSERT_NE(outerNode, nullptr);

    ScriptObject outer;
    ASSERT_TRUE(ScriptReflectionBridge::Construct(*outerNode, {}, outer));

    ScriptObject innerView;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(outer, "inner", innerView));
    EXPECT_EQ(innerView.Kind(), ScriptStorageKind::BORROWED_MUTABLE);

    Any newVal;
    ASSERT_TRUE(ScriptReflectionBridge::MakeDouble(TypeInfo<float>::RtInfo(), 12.5, newVal));
    ASSERT_TRUE(ScriptReflectionBridge::SetMember(innerView, "value", newVal));

    ScriptObject innerReloaded;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(outer, "inner", innerReloaded));
    ScriptObject valueField;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(innerReloaded, "value", valueField));
    double readValue = 0.0;
    ASSERT_TRUE(ScriptReflectionBridge::ReadDouble(valueField.Info(), valueField.ConstData(), readValue));
    EXPECT_DOUBLE_EQ(readValue, 12.5);

    Any strVal;
    ASSERT_TRUE(ScriptReflectionBridge::MakeString(TypeInfo<std::string>::RtInfo(), "updated", strVal));
    ASSERT_TRUE(ScriptReflectionBridge::SetMember(outer, "label", strVal));
    EXPECT_EQ(static_cast<const TestOuter *>(outer.ConstData())->labelChangeCount, 1);

    // Const borrowed view rejects non-const mutations and non-const methods.
    const auto *rawOuter = static_cast<const TestOuter *>(outer.ConstData());
    ScriptObject constView = ScriptObject::Borrow(*rawOuter);
    EXPECT_TRUE(constView.IsConst());

    ASSERT_TRUE(ScriptReflectionBridge::MakeString(TypeInfo<std::string>::RtInfo(), "denied", strVal));
    EXPECT_EQ(ScriptReflectionBridge::SetMember(constView, "label", strVal).code, ScriptErrorCode::READ_ONLY);

    Any factor;
    ASSERT_TRUE(ScriptReflectionBridge::MakeDouble(TypeInfo<float>::RtInfo(), 2.0, factor));
    Any fnResult;
    const std::array<Any, 1> nonConstArgs{factor};
    EXPECT_EQ(ScriptReflectionBridge::InvokeFunction(constView, "ScaleInner", nonConstArgs, fnResult).code,
              ScriptErrorCode::READ_ONLY);

    Any delta;
    ASSERT_TRUE(ScriptReflectionBridge::MakeInt64(TypeInfo<int32_t>::RtInfo(), 5, delta));
    const std::array<Any, 1> constArgs{delta};
    ASSERT_TRUE(ScriptReflectionBridge::InvokeFunction(constView, "SumWith", constArgs, fnResult));
    int64_t sum = 0;
    ASSERT_TRUE(ScriptReflectionBridge::ReadInt64(fnResult.Info(), fnResult.Data(), sum));
    EXPECT_EQ(sum, 17);
}

TEST(ScriptReflectionBridgeTest, ContainersInPlaceOperations)
{
    const auto *outerNode = ScriptReflectionBridge::FindTypeNode("ScriptTestOuter");
    ASSERT_NE(outerNode, nullptr);

    ScriptObject outer;
    ASSERT_TRUE(ScriptReflectionBridge::Construct(*outerNode, {}, outer));

    // Sequence (in-place without aliasing drift)
    ScriptObject seqA;
    ScriptObject seqB;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(outer, "numbers", seqA));
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(outer, "numbers", seqB));

    Any v10;
    Any v20;
    Any v99;
    ASSERT_TRUE(ScriptReflectionBridge::MakeInt64(TypeInfo<int32_t>::RtInfo(), 10, v10));
    ASSERT_TRUE(ScriptReflectionBridge::MakeInt64(TypeInfo<int32_t>::RtInfo(), 20, v20));
    ASSERT_TRUE(ScriptReflectionBridge::MakeInt64(TypeInfo<int32_t>::RtInfo(), 99, v99));
    ASSERT_TRUE(ScriptReflectionBridge::SequenceAppend(seqA, v10));
    ASSERT_TRUE(ScriptReflectionBridge::SequenceAppend(seqB, v20));

    size_t count = 0;
    ASSERT_TRUE(ScriptReflectionBridge::SequenceLength(seqA, count));
    EXPECT_EQ(count, 2u);
    ASSERT_TRUE(ScriptReflectionBridge::SequenceSet(seqA, 0, v99));

    Any elem;
    ASSERT_TRUE(ScriptReflectionBridge::SequenceGet(seqB, 0, elem));
    int64_t elemInt = 0;
    ASSERT_TRUE(ScriptReflectionBridge::ReadInt64(elem.Info(), elem.Data(), elemInt));
    EXPECT_EQ(elemInt, 99);

    // Fixed array
    ScriptObject arr;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(outer, "triple", arr));
    ASSERT_TRUE(ScriptReflectionBridge::FixedArrayLength(arr, count));
    EXPECT_EQ(count, 3u);
    Any f7;
    ASSERT_TRUE(ScriptReflectionBridge::MakeDouble(TypeInfo<float>::RtInfo(), 7.0, f7));
    ASSERT_TRUE(ScriptReflectionBridge::FixedArraySet(arr, 1, f7));
    ASSERT_TRUE(ScriptReflectionBridge::FixedArrayGet(arr, 1, elem));
    double elemDouble = 0.0;
    ASSERT_TRUE(ScriptReflectionBridge::ReadDouble(elem.Info(), elem.Data(), elemDouble));
    EXPECT_DOUBLE_EQ(elemDouble, 7.0);

    // Optional
    ScriptObject opt;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(outer, "maybeCount", opt));
    bool hasValue = true;
    ASSERT_TRUE(ScriptReflectionBridge::OptionalHasValue(opt, hasValue));
    EXPECT_FALSE(hasValue);
    ASSERT_TRUE(ScriptReflectionBridge::OptionalSet(opt, v20));
    ASSERT_TRUE(ScriptReflectionBridge::OptionalHasValue(opt, hasValue));
    EXPECT_TRUE(hasValue);
    ASSERT_TRUE(ScriptReflectionBridge::OptionalGet(opt, elem));
    ASSERT_TRUE(ScriptReflectionBridge::ReadInt64(elem.Info(), elem.Data(), elemInt));
    EXPECT_EQ(elemInt, 20);
    ASSERT_TRUE(ScriptReflectionBridge::OptionalReset(opt));
    ASSERT_TRUE(ScriptReflectionBridge::OptionalHasValue(opt, hasValue));
    EXPECT_FALSE(hasValue);

    // Associative map
    ScriptObject mapObj;
    ASSERT_TRUE(ScriptReflectionBridge::GetMember(outer, "scores", mapObj));
    Any keyA;
    ASSERT_TRUE(ScriptReflectionBridge::MakeString(TypeInfo<std::string>::RtInfo(), "hero", keyA));
    ASSERT_TRUE(ScriptReflectionBridge::AssociativeSet(mapObj, keyA, v99));
    bool found = false;
    ASSERT_TRUE(ScriptReflectionBridge::AssociativeContains(mapObj, keyA, found));
    EXPECT_TRUE(found);
    ASSERT_TRUE(ScriptReflectionBridge::AssociativeGet(mapObj, keyA, elem));
    ASSERT_TRUE(ScriptReflectionBridge::ReadInt64(elem.Info(), elem.Data(), elemInt));
    EXPECT_EQ(elemInt, 99);
    bool erased = false;
    ASSERT_TRUE(ScriptReflectionBridge::AssociativeErase(mapObj, keyA, erased));
    EXPECT_TRUE(erased);
    ASSERT_TRUE(ScriptReflectionBridge::AssociativeCount(mapObj, count));
    EXPECT_EQ(count, 0u);

    // Atomic ReplaceAll and Contains checks
    const std::array<Any, 2> seqReplacement{v10, v20};
    ASSERT_TRUE(ScriptReflectionBridge::SequenceReplaceAll(seqA, seqReplacement));
    bool seqHas = false;
    ASSERT_TRUE(ScriptReflectionBridge::SequenceContains(seqA, v20, seqHas));
    EXPECT_TRUE(seqHas);

    Any badElem;
    ASSERT_TRUE(ScriptReflectionBridge::MakeString(TypeInfo<std::string>::RtInfo(), "bad", badElem));
    const std::array<Any, 2> badSeq{v10, badElem};
    EXPECT_EQ(ScriptReflectionBridge::SequenceReplaceAll(seqA, badSeq).code, ScriptErrorCode::TYPE_MISMATCH);
    ASSERT_TRUE(ScriptReflectionBridge::SequenceLength(seqA, count));
    EXPECT_EQ(count, 2u);

    const std::array<Any, 3> arrReplacement{f7, f7, f7};
    ASSERT_TRUE(ScriptReflectionBridge::FixedArrayReplaceAll(arr, arrReplacement));
    bool arrHas = false;
    ASSERT_TRUE(ScriptReflectionBridge::FixedArrayContains(arr, f7, arrHas));
    EXPECT_TRUE(arrHas);
    const std::array<Any, 2> wrongLen{f7, f7};
    EXPECT_EQ(ScriptReflectionBridge::FixedArrayReplaceAll(arr, wrongLen).code, ScriptErrorCode::INVALID_ARGUMENT);

    const std::array<std::pair<Any, Any>, 1> mapReplacement{std::make_pair(keyA, v99)};
    ASSERT_TRUE(ScriptReflectionBridge::AssociativeReplaceAll(mapObj, mapReplacement));
    std::vector<std::pair<Any, Any>> entries;
    ASSERT_TRUE(ScriptReflectionBridge::AssociativeEntries(mapObj, entries));
    ASSERT_EQ(entries.size(), 1u);

    // ObjectEquals
    ScriptObject outerCopy;
    ASSERT_TRUE(ScriptReflectionBridge::Construct(*outerNode, {}, outerCopy));
    bool equal = true;
    ASSERT_TRUE(ScriptReflectionBridge::ObjectEquals(outer, outerCopy, equal));
    EXPECT_FALSE(equal);
    ASSERT_TRUE(ScriptReflectionBridge::ObjectEquals(outer, outer, equal));
    EXPECT_TRUE(equal);
}

TEST(ScriptHostApiTest, FlatCAbiForManagedAndNativeBackends)
{
    const auto *api = GetScriptHostApiV1();
    ASSERT_NE(api, nullptr);
    EXPECT_EQ(api->abiVersion, SCRIPT_HOST_ABI_VERSION_1);
    EXPECT_EQ(api->structSize, sizeof(SkyScriptHostApiV1));
    EXPECT_EQ(api->HasType("ScriptTestOuter"), 1u);
    EXPECT_EQ(api->HasType("NoSuchType"), 0u);

    SkyScriptObjectHandle outerHandle = 0;
    ASSERT_EQ(api->CreateObject("ScriptTestOuter", &outerHandle), static_cast<uint32_t>(ScriptErrorCode::OK));
    ASSERT_NE(outerHandle, 0u);

    // Mutate nested struct via C ABI handle.
    SkyScriptValueC innerVal{};
    ASSERT_EQ(api->GetMember(outerHandle, "inner", &innerVal), static_cast<uint32_t>(ScriptErrorCode::OK));
    ASSERT_EQ(innerVal.kind, SKY_SCRIPT_VALUE_OBJECT);
    const SkyScriptObjectHandle innerHandle = innerVal.payload.objectHandle;

    SkyScriptValueC setVal{};
    setVal.kind        = SKY_SCRIPT_VALUE_DOUBLE;
    setVal.payload.f64 = 10.0;
    ASSERT_EQ(api->SetMember(innerHandle, "value", &setVal), static_cast<uint32_t>(ScriptErrorCode::OK));

    // Call reflected member function on outer via C ABI.
    SkyScriptValueC arg{};
    arg.kind        = SKY_SCRIPT_VALUE_INT64;
    arg.payload.i64 = 7;
    SkyScriptValueC callResult{};
    ASSERT_EQ(api->InvokeMethod(outerHandle, "SumWith", &arg, 1, &callResult), static_cast<uint32_t>(ScriptErrorCode::OK));
    EXPECT_EQ(callResult.kind, SKY_SCRIPT_VALUE_INT64);
    EXPECT_EQ(callResult.payload.i64, 17);

    // Read and free UTF-8 string across C ABI.
    SkyScriptValueC labelVal{};
    ASSERT_EQ(api->GetMember(outerHandle, "label", &labelVal), static_cast<uint32_t>(ScriptErrorCode::OK));
    EXPECT_EQ(labelVal.kind, SKY_SCRIPT_VALUE_STRING);
    EXPECT_STREQ(labelVal.payload.utf8, "init");
    api->FreeString(labelVal.payload.utf8);

    // Failed C ABI read must preserve caller's existing output cell.
    SkyScriptValueC preserved{};
    preserved.kind        = SKY_SCRIPT_VALUE_INT64;
    preserved.payload.i64 = 777;
    EXPECT_EQ(api->GetMember(outerHandle, "no_such_member", &preserved),
              static_cast<uint32_t>(ScriptErrorCode::MEMBER_NOT_FOUND));
    EXPECT_EQ(preserved.kind, SKY_SCRIPT_VALUE_INT64);
    EXPECT_EQ(preserved.payload.i64, 777);

    ASSERT_EQ(api->DestroyObject(innerHandle), static_cast<uint32_t>(ScriptErrorCode::OK));
    ASSERT_EQ(api->DestroyObject(outerHandle), static_cast<uint32_t>(ScriptErrorCode::OK));
}
