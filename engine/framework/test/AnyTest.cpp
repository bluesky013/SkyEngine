//
// Created by Zach Lee on 2021/12/10.
//

#include <core/logger/Logger.h>
#include <framework/serialization/Any.h>
#include <gtest/gtest.h>

using namespace sky;

static const char *TAG = "AnyTest";

struct Test1 {
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    uint32_t f;
};

struct Test2 {
    uint64_t a;
    uint64_t b;
    uint64_t c;
    uint64_t d;
};

TEST(AnyTest, StorageTest)
{
    ASSERT_EQ(sizeof(Any), 32);

    Any any1(std::in_place_type<Test1>, 1u, 2u, 3u, 4u, 5u, 6u);
    ASSERT_EQ(&any1, any1.Data());

    Any any2(std::in_place_type<Test2>, 1ull, 2ull, 3ull, 4ull);
    ASSERT_NE(&any2, any2.Data());

    Any any3(std::in_place_type<float>, 5.f);
    ASSERT_EQ(&any3, any3.Data());
}

static uint32_t g_Counter = 0;
class AnyTestCls1 {
public:
    AnyTestCls1()
    {
        g_Counter++;
    }

    ~AnyTestCls1()
    {
        g_Counter--;
    }
};

class AnyTestCls2 {
public:
    AnyTestCls2()
    {
        g_Counter++;
    }

    ~AnyTestCls2()
    {
        g_Counter--;
    }

    char data[64];
};

TEST(AnyTest, CtorDtorTest)
{
    {
        Any any(std::in_place_type<AnyTestCls1>);
        ASSERT_EQ(g_Counter, 1);
    }
    ASSERT_EQ(g_Counter, 0);

    {
        Any any(std::in_place_type<AnyTestCls2>);
        ASSERT_EQ(g_Counter, 1);
    }
    ASSERT_EQ(g_Counter, 0);
}

struct AnyCopy1 {
    AnyCopy1() : a(0)
    {
    }

    explicit AnyCopy1(uint32_t v) : a(v)
    {
    }

    ~AnyCopy1() = default;

    AnyCopy1(const AnyCopy1 &any)
    {
        a = any.a;
    }

    AnyCopy1(AnyCopy1 &&any) noexcept
    {
        a = any.a;
    }

    uint32_t a;
};

struct AnyCopy2 {

    AnyCopy2() : a(0)
    {
    }

    explicit AnyCopy2(uint32_t v) : a(v)
    {
    }

    ~AnyCopy2()
    {
        a = 0;
    }

    AnyCopy2(const AnyCopy2 &any)
    {
        a = any.a;
    }

    AnyCopy2(AnyCopy2 &&any) noexcept
    {
        a = any.a;
    }

    uint32_t a;
    char     data[32];
};

TEST(AnyTest, CopyMoveTest)
{
    Any any1(std::in_place_type<AnyCopy1>, 1u);
    {
        AnyCopy1 *ptr = any1.GetAs<AnyCopy1>();
        ASSERT_EQ(ptr->a, 1);
    }
    {
        Any       tmp = any1;
        AnyCopy1 *ptr = tmp.GetAs<AnyCopy1>();
        ASSERT_NE(ptr, nullptr);
        ASSERT_EQ(ptr->a, 1);
    }

    Any any2(std::in_place_type<AnyCopy2>, 1u);
    {
        AnyCopy2 *ptr = any2.GetAs<AnyCopy2>();
        ASSERT_EQ(ptr->a, 1);
    }
    {
        Any       tmp(std::move(any2));
        AnyCopy2 *ptr1 = tmp.GetAs<AnyCopy2>();
        ASSERT_NE(ptr1, nullptr);
        ASSERT_EQ(ptr1->a, 1);

        AnyCopy2 *ptr2 = any2.GetAs<AnyCopy2>();
        ASSERT_EQ(ptr2, nullptr);
    }
}

TEST(AnyTest, AnyRefTest)
{
    Test1 t1 = {1, 2, 3, 4, 5, 6};
    Test2 t2 = {1, 2, 3, 4};

    Any rfa1(std::ref(t1));
    Any rfa2(std::ref(t2));

    Test1 *ref1 = *rfa1.GetAs<Test1 *>();
    Test2 *ref2 = *rfa2.GetAs<Test2 *>();

    ref1->a = 99;
    ref2->a = 99;

    ref1->f = 101;
    ref2->d = 101;

    ASSERT_EQ(t1.a, 99);
    ASSERT_EQ(t1.f, 101);

    ASSERT_EQ(t2.a, 99);
    ASSERT_EQ(t2.d, 101);
}

namespace {
    struct UnregisteredA {
        int a = 1;
    };

    struct UnregisteredB {
        int b = 2;
    };

    enum class AnySignedEnum : int8_t {
        NEG = -7,
        POS = 12
    };

    struct alignas(32) OverAlignedAnyValue {
        float data[4] = {1.f, 2.f, 3.f, 4.f};
    };

    struct alignas(32) TrackedOverAlignedValue {
        static inline int alive = 0;
        int               tag   = 0;

        explicit TrackedOverAlignedValue(int t = 0) : tag(t) { ++alive; }
        ~TrackedOverAlignedValue() { --alive; }
        TrackedOverAlignedValue(const TrackedOverAlignedValue &other) : tag(other.tag) { ++alive; }
        TrackedOverAlignedValue(TrackedOverAlignedValue &&other) noexcept : tag(other.tag)
        {
            other.tag = -1;
            ++alive;
        }
        TrackedOverAlignedValue &operator=(const TrackedOverAlignedValue &other) = default;
        TrackedOverAlignedValue &operator=(TrackedOverAlignedValue &&other) noexcept
        {
            tag       = other.tag;
            other.tag = -1;
            return *this;
        }
    };

    struct SmallTrackedValue {
        static inline int alive = 0;
        int               tag   = 0;

        explicit SmallTrackedValue(int t = 0) : tag(t) { ++alive; }
        ~SmallTrackedValue() { --alive; }
        SmallTrackedValue(const SmallTrackedValue &other) : tag(other.tag) { ++alive; }
        SmallTrackedValue(SmallTrackedValue &&other) noexcept : tag(other.tag)
        {
            other.tag = -1;
            ++alive;
        }
        SmallTrackedValue &operator=(const SmallTrackedValue &other) = default;
        SmallTrackedValue &operator=(SmallTrackedValue &&other) noexcept
        {
            tag       = other.tag;
            other.tag = -1;
            return *this;
        }
    };

    struct MoveOnlyAnyValue {
        static inline int alive = 0;
        int               value = 0;

        explicit MoveOnlyAnyValue(int v) : value(v) { ++alive; }
        ~MoveOnlyAnyValue() { --alive; }
        MoveOnlyAnyValue(const MoveOnlyAnyValue &)            = delete;
        MoveOnlyAnyValue &operator=(const MoveOnlyAnyValue &) = delete;
        MoveOnlyAnyValue(MoveOnlyAnyValue &&other) noexcept : value(other.value) { ++alive; }
        MoveOnlyAnyValue &operator=(MoveOnlyAnyValue &&other) noexcept
        {
            value = other.value;
            return *this;
        }
    };

    struct ForwardCounter {
        static inline int copies = 0;
        static inline int moves  = 0;
        int               value  = 0;

        explicit ForwardCounter(int v) : value(v) {}
        ForwardCounter(const ForwardCounter &other) : value(other.value) { ++copies; }
        ForwardCounter(ForwardCounter &&other) noexcept : value(other.value) { ++moves; }
    };
} // namespace

TEST(AnyTest, TypeSafetyForUnregisteredAndEnumTypes)
{
    Any a(UnregisteredA{42});
    ASSERT_NE(a.GetAsConst<UnregisteredA>(), nullptr);
    EXPECT_EQ(a.GetAsConst<UnregisteredA>()->a, 42);
    EXPECT_EQ(a.GetAsConst<UnregisteredB>(), nullptr);
    EXPECT_EQ(a.GetAsConst<std::string_view>(), nullptr);
    EXPECT_EQ(a.GetAsConst<int *>(), nullptr);

    Any sv(std::string_view("hello"));
    ASSERT_NE(sv.GetAsConst<std::string_view>(), nullptr);
    EXPECT_EQ(*sv.GetAsConst<std::string_view>(), "hello");
    EXPECT_EQ(sv.GetAsConst<UnregisteredA>(), nullptr);

    Any e(AnySignedEnum::NEG);
    ASSERT_NE(e.GetAsConst<AnySignedEnum>(), nullptr);
    EXPECT_EQ(*e.GetAsConst<AnySignedEnum>(), AnySignedEnum::NEG);
    EXPECT_EQ(e.GetAsConst<float>(), nullptr);
    EXPECT_EQ(e.GetAsConst<int8_t>(), nullptr);
    EXPECT_EQ(e.GetAsConst<uint32_t>(), nullptr);
    EXPECT_EQ(e.GetAsConst<std::string>(), nullptr);

    int64_t signedRaw = 0;
    ASSERT_TRUE(e.TryReadEnumInt64(signedRaw));
    EXPECT_EQ(signedRaw, -7);

    Any created = Any::CreateEnum(TypeInfo<AnySignedEnum>::RtInfo(), 12);
    ASSERT_NE(created.GetAsConst<AnySignedEnum>(), nullptr);
    EXPECT_EQ(*created.GetAsConst<AnySignedEnum>(), AnySignedEnum::POS);
}

TEST(AnyTest, OverAlignedAndLifetimeEdgeCases)
{
    Any aligned(OverAlignedAnyValue{});
    ASSERT_NE(aligned.Data(), nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(aligned.Data()) % 32u, 0u);
    Any alignedCopy = aligned;
    EXPECT_EQ(reinterpret_cast<uintptr_t>(alignedCopy.Data()) % 32u, 0u);
    ASSERT_NE(alignedCopy.GetAsConst<OverAlignedAnyValue>(), nullptr);
    EXPECT_FLOAT_EQ(alignedCopy.GetAsConst<OverAlignedAnyValue>()->data[2], 3.f);

    Any large(std::in_place_type<AnyCopy2>, 99u);
    Any moved(std::move(large));
    EXPECT_EQ(large.Info(), nullptr);
    EXPECT_EQ(large.Data(), nullptr);
    Any copyOfMoved(large);
    EXPECT_FALSE(static_cast<bool>(copyOfMoved));
    EXPECT_EQ(copyOfMoved.Info(), nullptr);
    ASSERT_NE(moved.GetAsConst<AnyCopy2>(), nullptr);
    EXPECT_EQ(moved.GetAsConst<AnyCopy2>()->a, 99u);

    MoveOnlyAnyValue::alive = 0;
    {
        Any moveOnly(std::in_place_type<MoveOnlyAnyValue>, 11);
        EXPECT_EQ(MoveOnlyAnyValue::alive, 1);
        Any copyAttempt(moveOnly);
        EXPECT_FALSE(static_cast<bool>(copyAttempt));
        EXPECT_EQ(copyAttempt.Info(), nullptr);
        EXPECT_EQ(MoveOnlyAnyValue::alive, 1);
    }
    EXPECT_EQ(MoveOnlyAnyValue::alive, 0);

    Any nullCreate = Any::Create(TypeInfo<std::string>::RtInfo(), nullptr);
    EXPECT_FALSE(static_cast<bool>(nullCreate));
    EXPECT_EQ(nullCreate.Info(), nullptr);

    ForwardCounter::copies = 0;
    ForwardCounter::moves  = 0;
    Any forwarded(ForwardCounter(5));
    EXPECT_EQ(ForwardCounter::copies, 0);
    EXPECT_GE(ForwardCounter::moves, 1);
    ASSERT_NE(forwarded.GetAsConst<ForwardCounter>(), nullptr);
    EXPECT_EQ(forwarded.GetAsConst<ForwardCounter>()->value, 5);
}

TEST(AnyTest, AnyRefAndAnyConstRefViews)
{
    Test1      t1{1, 2, 3, 4, 5, 6};
    AnyRef     ref  = AnyRef::From(t1);
    AnyConstRef cref = ref.AsConst();
    ASSERT_TRUE(static_cast<bool>(ref));
    ASSERT_TRUE(static_cast<bool>(cref));
    ASSERT_EQ(ref.GetAs<Test1>(), &t1);
    EXPECT_EQ(ref.GetAs<Test2>(), nullptr);
    EXPECT_EQ(cref.GetAsConst<Test2>(), nullptr);

    ref.GetAs<Test1>()->c = 77;
    EXPECT_EQ(t1.c, 77u);
    Any copied = cref.ToAny();
    ASSERT_NE(copied.GetAsConst<Test1>(), nullptr);
    EXPECT_EQ(copied.GetAsConst<Test1>()->c, 77u);
}

TEST(AnyTest, OverAlignedAndSmallMoveAssignLifetimeAndNestedAnyEquals)
{
    TrackedOverAlignedValue::alive = 0;
    {
        Any a(std::in_place_type<TrackedOverAlignedValue>, 10);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(a.Data()) % 32u, 0u);
        EXPECT_EQ(TrackedOverAlignedValue::alive, 1);

        Any b(std::in_place_type<TrackedOverAlignedValue>, 20);
        b = a;
        EXPECT_EQ(reinterpret_cast<uintptr_t>(b.Data()) % 32u, 0u);
        EXPECT_EQ(b.GetAsConst<TrackedOverAlignedValue>()->tag, 10);
        EXPECT_EQ(TrackedOverAlignedValue::alive, 2);

        Any c(std::move(b));
        EXPECT_EQ(b.Info(), nullptr);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(c.Data()) % 32u, 0u);
        EXPECT_EQ(c.GetAsConst<TrackedOverAlignedValue>()->tag, 10);
        EXPECT_EQ(TrackedOverAlignedValue::alive, 2);

        a = std::move(c);
        EXPECT_EQ(c.Info(), nullptr);
        EXPECT_EQ(a.GetAsConst<TrackedOverAlignedValue>()->tag, 10);
        EXPECT_EQ(TrackedOverAlignedValue::alive, 1);
    }
    EXPECT_EQ(TrackedOverAlignedValue::alive, 0);

    SmallTrackedValue::alive = 0;
    {
        Any a(std::in_place_type<SmallTrackedValue>, 3);
        Any b(std::in_place_type<SmallTrackedValue>, 4);
        b = std::move(a);
        EXPECT_EQ(a.Info(), nullptr);
        EXPECT_EQ(b.GetAsConst<SmallTrackedValue>()->tag, 3);
        EXPECT_EQ(SmallTrackedValue::alive, 1);
        b = std::move(b);
        EXPECT_EQ(b.GetAsConst<SmallTrackedValue>()->tag, 3);
        EXPECT_EQ(SmallTrackedValue::alive, 1);
    }
    EXPECT_EQ(SmallTrackedValue::alive, 0);

    // Any::Equals on empty, mismatched types, and nested Any.
    Any emptyA;
    Any emptyB;
    Any intA(int32_t{5});
    Any intB(int32_t{5});
    Any floatA(5.f);
    EXPECT_TRUE(emptyA.Equals(emptyB));
    EXPECT_FALSE(emptyA.Equals(intA));
    EXPECT_FALSE(intA.Equals(floatA));
    EXPECT_TRUE(intA.Equals(intB));

    Any nested1(std::in_place_type<Any>, int32_t{7});
    Any nested2(std::in_place_type<Any>, int32_t{7});
    Any nested3(std::in_place_type<Any>, int32_t{8});
    EXPECT_TRUE(nested1.Equals(nested2));
    EXPECT_FALSE(nested1.Equals(nested3));
}
