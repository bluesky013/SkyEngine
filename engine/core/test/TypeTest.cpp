//
// Created by blues on 2024/4/22.
//

#include <array>
#include <core/environment/Environment.h>
#include <core/logger/Logger.h>
#include <core/type/Container.h>
#include <core/type/Type.h>
#include <core/type/TypeInfo.h>
#include <gtest/gtest.h>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace sky;

struct FuncTypeTest {
    void f1() const {}
    void f2() {}
};

struct alignas(32) AlignedTypeTest {
    float v[4] = {0.f, 0.f, 0.f, 0.f};
};

struct NonEqTypeTest {
    int x = 0;
};

struct EqTypeTest {
    int x = 0;
    bool operator==(const EqTypeTest &) const = default;
};

enum class SignedTestEnum : int8_t {
    NEG  = -3,
    ZERO = 0,
    POS  = 5
};

enum class LateRegisteredTypeTestEnum : uint16_t {
    FIRST = 0,
    LAST  = 2,
    END
};

TEST(TypeTest, FuncTypeTest01)
{
    ASSERT_EQ(FuncTraits<decltype(&FuncTypeTest::f1)>::CONST, true);
    ASSERT_EQ(FuncTraits<decltype(&FuncTypeTest::f2)>::CONST, false);
}

TEST(TypeTest, ContainerTest01)
{
    ASSERT_EQ(CheckViewType<int>::value, false);
    ASSERT_EQ(CheckViewType<std::string>::value, false);
    ASSERT_EQ(CheckViewType<std::string_view>::value, true);

    ASSERT_EQ(ContainerTraits<bool>::IS_SEQUENCE, false);
    ASSERT_EQ(ContainerTraits<std::vector<int>>::IS_SEQUENCE, true);
    ASSERT_EQ(ContainerTraits<std::vector<char>>::IS_SEQUENCE, true);
    ASSERT_EQ(ContainerTraits<std::string>::IS_SEQUENCE, false);
    ASSERT_EQ(ContainerTraits<std::string_view>::IS_SEQUENCE, false);
    ASSERT_EQ((ContainerTraits<std::array<int, 4>>::IS_SEQUENCE), false);
    ASSERT_EQ((ContainerTraits<std::array<int, 4>>::IS_FIXED_ARRAY), true);
    ASSERT_EQ((ContainerTraits<std::map<int, int>>::IS_ASSOCIATIVE), true);
    ASSERT_EQ((TypeInfoStatic<std::map<int, int>>().isAssociativeContainer), true);
    ASSERT_EQ((TypeInfoStatic<std::array<int, 4>>().isFixedArray), true);
}

TEST(TypeTest, StaticInfoAlignmentPrimitiveAndTypeOps)
{
    EXPECT_EQ(TypeInfoStatic<AlignedTypeTest>().alignment, 32u);
    EXPECT_EQ(TypeInfoStatic<int32_t>().primitiveKind, PrimitiveKind::INT32);
    EXPECT_EQ(TypeInfoStatic<uint64_t>().primitiveKind, PrimitiveKind::UINT64);
    EXPECT_EQ(TypeInfoStatic<float>().primitiveKind, PrimitiveKind::FLOAT);
    EXPECT_EQ(TypeInfoStatic<EqTypeTest>().primitiveKind, PrimitiveKind::NONE);
    EXPECT_TRUE(TypeInfoStatic<int16_t>().isSigned);
    EXPECT_FALSE(TypeInfoStatic<uint16_t>().isSigned);
    EXPECT_TRUE(TypeInfoStatic<SignedTestEnum>().isSigned);
    EXPECT_FALSE(TypeInfoStatic<LateRegisteredTypeTestEnum>().isSigned);

    EXPECT_TRUE(TypeAllocate<EqTypeTest>::EQUALS);
    EXPECT_TRUE(TypeAllocate<std::vector<EqTypeTest>>::EQUALS);
    EXPECT_FALSE(TypeAllocate<NonEqTypeTest>::EQUALS);
    EXPECT_FALSE(TypeAllocate<std::vector<NonEqTypeTest>>::EQUALS);

    EqTypeTest a{7};
    EqTypeTest b{7};
    EqTypeTest c{9};
    EXPECT_TRUE(TypeAllocate<EqTypeTest>::Equals(&a, &b));
    EXPECT_FALSE(TypeAllocate<EqTypeTest>::Equals(&a, &c));

    TypeAllocate<EqTypeTest>::CopyAssign(&c, &a);
    EXPECT_EQ(a.x, 9);

    SignedTestEnum e           = SignedTestEnum::NEG;
    int64_t        signedVal   = 0;
    uint64_t       unsignedVal = 0;
    ASSERT_TRUE(TypeAllocate<SignedTestEnum>::ReadEnum(&e, signedVal, unsignedVal));
    EXPECT_EQ(signedVal, -3);
    EXPECT_EQ(unsignedVal, static_cast<uint64_t>(static_cast<int8_t>(-3)));

    ASSERT_TRUE(TypeAllocate<SignedTestEnum>::WriteEnum(&e, 5));
    EXPECT_EQ(e, SignedTestEnum::POS);
    ASSERT_TRUE(TypeAllocate<SignedTestEnum>::WriteEnum(&e, -3));
    EXPECT_EQ(e, SignedTestEnum::NEG);
}

TEST(TypeTest, TypeInfoObjPreservesUnderlyingIdAndIsThreadSafe)
{
    TypeInfoObj<LateRegisteredTypeTestEnum>::Destroy();
    const auto *before = TypeInfoObj<LateRegisteredTypeTestEnum>::Get()->RtInfo();
    ASSERT_NE(before, nullptr);
    EXPECT_FALSE(static_cast<bool>(before->underlyingTypeId));

    const Uuid  id         = Uuid::CreateWithSeed(1001u);
    const Uuid  underlying = Uuid::CreateWithSeed(1002u);
    const auto *after      = TypeInfoObj<LateRegisteredTypeTestEnum>::Get()->Register("LateRegisteredTypeTestEnum", id, underlying);
    EXPECT_EQ(after, before);
    EXPECT_EQ(after->registeredId, id);
    EXPECT_EQ(after->underlyingTypeId, underlying);
    EXPECT_EQ(after->name, "LateRegisteredTypeTestEnum");
    TypeInfoObj<LateRegisteredTypeTestEnum>::Destroy();

    TypeInfoObj<AlignedTypeTest>::Destroy();
    std::vector<const TypeInfoRT *> results(8, nullptr);
    std::vector<std::thread>        threads;
    threads.reserve(results.size());
    for (size_t i = 0; i < results.size(); ++i) {
        threads.emplace_back([&, i]() { results[i] = TypeInfoObj<AlignedTypeTest>::Get()->RtInfo(); });
    }
    for (auto &t : threads) {
        t.join();
    }
    ASSERT_NE(results[0], nullptr);
    for (const auto *ptr : results) {
        EXPECT_EQ(ptr, results[0]);
    }
}

TEST(TypeTest, SequenceViewClearReserveAndForEachConst)
{
    const auto *vecInfo = TypeInfoObj<std::vector<int32_t>>::Get()->RtInfo();
    ASSERT_NE(vecInfo, nullptr);
    ASSERT_NE(vecInfo->containerInfo, nullptr);
    auto *view = vecInfo->containerInfo->sequenceView;
    ASSERT_NE(view, nullptr);

    std::vector<int32_t> values{10, 20, 30};
    EXPECT_EQ(view->Count(&values), 3u);
    EXPECT_EQ(*static_cast<const int32_t *>(view->GetConstByIndex(&values, 1)), 20);
    EXPECT_EQ(view->GetConstByIndex(&values, 99), nullptr);

    int32_t sum = 0;
    view->ForEachConst(
        &values,
        [](const void *elem, void *user) { *static_cast<int32_t *>(user) += *static_cast<const int32_t *>(elem); },
        &sum);
    EXPECT_EQ(sum, 60);

    view->Clear(&values);
    EXPECT_TRUE(values.empty());
    view->Reserve(&values, 16);
    EXPECT_GE(values.capacity(), 16u);

    const auto *listInfo = TypeInfoObj<std::list<int32_t>>::Get()->RtInfo();
    ASSERT_NE(listInfo->containerInfo, nullptr);
    std::list<int32_t> listValues{1, 2, 3, 4};
    int32_t            listSum = 0;
    listInfo->containerInfo->sequenceView->ForEachConst(
        &listValues,
        [](const void *elem, void *user) { *static_cast<int32_t *>(user) += *static_cast<const int32_t *>(elem); },
        &listSum);
    EXPECT_EQ(listSum, 10);
}

TEST(TypeTest, RuntimeTypeId64BitAndAggregateFieldCount)
{
    static_assert(sizeof(RuntimeTypeId<EqTypeTest>()) == sizeof(uint64_t));
    EXPECT_NE(RuntimeTypeId<EqTypeTest>(), RuntimeTypeId<NonEqTypeTest>());

    struct EmptyAgg {};
    struct SingleAgg {
        int a = 0;
    };
    struct FiveFieldAgg {
        int32_t              a = 0;
        float                b = 0.f;
        bool                 c = false;
        std::string          d;
        std::vector<int32_t> e;
    };

    static_assert(AggregateFieldCount<EmptyAgg>() == 0);
    static_assert(AggregateFieldCount<SingleAgg>() == 1);
    static_assert(AggregateFieldCount<FiveFieldAgg>() == 5);
    EXPECT_EQ(AggregateFieldCount<EmptyAgg>(), 0u);
    EXPECT_EQ(AggregateFieldCount<SingleAgg>(), 1u);
    EXPECT_EQ(AggregateFieldCount<FiveFieldAgg>(), 5u);
}

TEST(TypeTest, FixedArrayOptionalAndAssociativeViews)
{
    const auto *arrInfo = TypeInfo<std::array<int32_t, 3>>::RtInfo();
    ASSERT_NE(arrInfo->containerInfo, nullptr);
    ASSERT_NE(arrInfo->containerInfo->fixedArrayView, nullptr);
    std::array<int32_t, 3> arr{4, 5, 6};
    EXPECT_EQ(arrInfo->containerInfo->fixedArrayView->Count(), 3u);
    EXPECT_EQ(*static_cast<const int32_t *>(arrInfo->containerInfo->fixedArrayView->GetConstByIndex(&arr, 2)), 6);
    EXPECT_EQ(arrInfo->containerInfo->fixedArrayView->GetConstByIndex(&arr, 3), nullptr);

    const auto *optInfo = TypeInfo<std::optional<std::string>>::RtInfo();
    ASSERT_TRUE(optInfo->staticInfo->isOptional);
    ASSERT_NE(optInfo->containerInfo, nullptr);
    ASSERT_NE(optInfo->containerInfo->optionalView, nullptr);
    std::optional<std::string> opt;
    EXPECT_FALSE(optInfo->containerInfo->optionalView->HasValue(&opt));
    auto *slot = static_cast<std::string *>(optInfo->containerInfo->optionalView->EmplaceDefault(&opt));
    ASSERT_NE(slot, nullptr);
    *slot = "engaged";
    EXPECT_TRUE(optInfo->containerInfo->optionalView->HasValue(&opt));
    EXPECT_EQ(*static_cast<const std::string *>(optInfo->containerInfo->optionalView->GetConstValue(&opt)), "engaged");
    optInfo->containerInfo->optionalView->Reset(&opt);
    EXPECT_FALSE(opt.has_value());

    const auto *mapInfo = TypeInfo<std::map<std::string, int32_t>>::RtInfo();
    ASSERT_NE(mapInfo->containerInfo, nullptr);
    ASSERT_NE(mapInfo->containerInfo->associativeView, nullptr);
    EXPECT_TRUE(mapInfo->containerInfo->associativeView->IsMap());
    std::map<std::string, int32_t> dict;
    const std::string              k = "alpha";
    auto                          *v = static_cast<int32_t *>(mapInfo->containerInfo->associativeView->EmplaceDefault(&dict, &k));
    ASSERT_NE(v, nullptr);
    *v = 99;
    EXPECT_EQ(mapInfo->containerInfo->associativeView->Count(&dict), 1u);
    EXPECT_EQ(*static_cast<const int32_t *>(mapInfo->containerInfo->associativeView->FindConst(&dict, &k)), 99);
    EXPECT_TRUE(mapInfo->containerInfo->associativeView->Erase(&dict, &k));
    EXPECT_EQ(dict.size(), 0u);

    const auto *setInfo = TypeInfo<std::set<std::string>>::RtInfo();
    ASSERT_NE(setInfo->containerInfo, nullptr);
    ASSERT_NE(setInfo->containerInfo->associativeView, nullptr);
    EXPECT_FALSE(setInfo->containerInfo->associativeView->IsMap());
    std::set<std::string> tags;
    EXPECT_EQ(setInfo->containerInfo->associativeView->EmplaceDefault(&tags, &k), nullptr);
    EXPECT_TRUE(setInfo->containerInfo->associativeView->InsertKey(&tags, &k));
    EXPECT_EQ(setInfo->containerInfo->associativeView->Count(&tags), 1u);
    EXPECT_EQ(setInfo->containerInfo->associativeView->Find(&tags, &k), nullptr);
    EXPECT_NE(setInfo->containerInfo->associativeView->FindConst(&tags, &k), nullptr);
}

TEST(TypeTest, Environment64BitKeysAndReentrantFindOrCreate)
{
    auto *env = Environment::Get();
    ASSERT_NE(env, nullptr);

    constexpr uint64_t keyLow  = 0x0000000012345678ULL;
    constexpr uint64_t keyHigh = 0x0000000112345678ULL;
    int                valLow  = 11;
    int                valHigh = 22;

    env->Register(keyLow, &valLow, "TestKeyLow");
    env->Register(keyHigh, &valHigh, "TestKeyHigh");
    EXPECT_EQ(env->Find(keyLow), &valLow);
    EXPECT_EQ(env->Find(keyHigh), &valHigh);
    EXPECT_EQ(env->UnRegister(keyLow), &valLow);
    EXPECT_EQ(env->UnRegister(keyHigh), &valHigh);
    EXPECT_EQ(env->Find(keyLow), nullptr);

    // Reentrant FindOrCreate: outer factory resolves inner singleton through the same Environment.
    static constexpr uint64_t keyInner = 0xA5A5A5A500000001ULL;
    static constexpr uint64_t keyOuter = 0xA5A5A5A500000002ULL;
    static int                innerObj = 7;
    static int                outerObj = 9;
    void                     *outer    = env->FindOrCreate(
        keyOuter,
        []() -> void * {
            void *inner = Environment::Get()->FindOrCreate(
                keyInner, []() -> void * { return &innerObj; }, "ReentrantInner");
            return inner == &innerObj ? &outerObj : nullptr;
        },
        "ReentrantOuter");
    EXPECT_EQ(outer, &outerObj);
    EXPECT_EQ(env->Find(keyInner), &innerObj);
    EXPECT_EQ(env->UnRegister(keyOuter), &outerObj);
    EXPECT_EQ(env->UnRegister(keyInner), &innerObj);
}