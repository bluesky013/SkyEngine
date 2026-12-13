//
// Created by Zach Lee on 2021/12/3.
//

#include <core/environment/Singleton.h>
#include <core/hash/Fnv1a.h>
#include <core/util/ArrayBitFlag.h>
#include <core/util/BitUtil.h>
#include <core/util/ImmutableBytes.h>
#include <core/util/Memory.h>
#include <core/util/TimeBlend.h>
#include <core/util/Uuid.h>

#include <array>
#include <atomic>
#include <barrier>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <unordered_set>

static constexpr uint32_t hash32 = sky::Fnv1a32("SkyEngine");
static constexpr uint64_t hash64 = sky::Fnv1a64("SkyEngine");

using namespace sky;

TEST(ImmutableBytesTest, CopiesExternalBytesOnceAndSharesOnlyConstStorage)
{
    std::string input("first\0last", 10);
    const auto  sealed = ImmutableBytes::Copy(input);
    const auto  shared = sealed;
    input.assign("changed");
    EXPECT_EQ(sealed->String(), std::string("first\0last", 10));
    EXPECT_EQ(sealed->Bytes().size(), 10U);
    EXPECT_EQ(sealed->Bytes()[5], 0U);
    EXPECT_EQ(shared.get(), sealed.get());
    EXPECT_GE(sealed->RetainedBytes(), sealed->Bytes().size());
    EXPECT_TRUE(ImmutableBytes::Copy({})->Bytes().empty());
}

struct TestUuid {
    static constexpr Uuid ID = Uuid::CreateFromString("12345678-0123-4567-8901-234567890123");
};

namespace {
    class EnvironmentSingletonProbe final : public Singleton<EnvironmentSingletonProbe> {
    public:
        EnvironmentSingletonProbe() : generation(++constructions)
        {
        }
        ~EnvironmentSingletonProbe() override
        {
            ++destructions;
        }
        inline static std::atomic_uint32_t constructions = 0;
        inline static std::atomic_uint32_t destructions  = 0;
        uint32_t                           generation;
    };
    class NestedEnvironmentSingleton final : public Singleton<NestedEnvironmentSingleton> {
    public:
        NestedEnvironmentSingleton() : dependency(EnvironmentSingletonProbe::Get())
        {
        }
        EnvironmentSingletonProbe *dependency;
    };
    class SingletonEnvironmentTest : public testing::Test {
    protected:
        void SetUp() override
        {
            NestedEnvironmentSingleton::Destroy();
            EnvironmentSingletonProbe::Destroy();
            EnvironmentSingletonProbe::constructions = 0;
            EnvironmentSingletonProbe::destructions  = 0;
        }
        void TearDown() override
        {
            NestedEnvironmentSingleton::Destroy();
            EnvironmentSingletonProbe::Destroy();
        }
    };
} // namespace

TEST_F(SingletonEnvironmentTest, DestroyAndEnvironmentRemovalAllowFreshConstruction)
{
    auto *environment = Environment::Get();
    auto *first       = EnvironmentSingletonProbe::Get();
    ASSERT_EQ(first->generation, 1u);
    EXPECT_EQ(environment->Find(EnvironmentSingletonProbe::ID), first);
    EnvironmentSingletonProbe::Destroy();
    EXPECT_EQ(environment->Find(EnvironmentSingletonProbe::ID), nullptr);
    EXPECT_EQ(EnvironmentSingletonProbe::destructions.load(), 1u);

    auto *second = EnvironmentSingletonProbe::Get();
    ASSERT_EQ(second->generation, 2u);
    ASSERT_EQ(environment->UnRegister(EnvironmentSingletonProbe::ID), second);
    delete second;
    EXPECT_EQ(EnvironmentSingletonProbe::destructions.load(), 2u);

    auto *third = EnvironmentSingletonProbe::Get();
    EXPECT_EQ(third->generation, 3u);
    EXPECT_EQ(environment->Find(EnvironmentSingletonProbe::ID), third);
    EXPECT_EQ(EnvironmentSingletonProbe::constructions.load(), 3u);
}

TEST_F(SingletonEnvironmentTest, ConstructorCanResolveAnotherSingleton)
{
    auto *owner = NestedEnvironmentSingleton::Get();
    ASSERT_NE(owner->dependency, nullptr);
    EXPECT_EQ(owner->dependency, EnvironmentSingletonProbe::Get());
    EXPECT_EQ(Environment::Get()->Find(NestedEnvironmentSingleton::ID), owner);
    EXPECT_EQ(EnvironmentSingletonProbe::constructions.load(), 1u);
}

TEST_F(SingletonEnvironmentTest, ConcurrentFirstLookupConstructsOneSharedInstance)
{
    constexpr size_t                                 workers = 16;
    std::barrier                                     start(workers + 1);
    std::array<EnvironmentSingletonProbe *, workers> instances{};
    std::array<std::thread, workers>                 threads;
    for (size_t i = 0; i != workers; ++i) {
        threads[i] = std::thread([&, i] {
            start.arrive_and_wait();
            instances[i] = EnvironmentSingletonProbe::Get();
        });
    }
    start.arrive_and_wait();
    for (auto &thread : threads)
        thread.join();
    ASSERT_NE(instances.front(), nullptr);
    for (const auto *instance : instances)
        EXPECT_EQ(instance, instances.front());
    EXPECT_EQ(EnvironmentSingletonProbe::constructions.load(), 1u);
    EXPECT_EQ(Environment::Get()->Find(EnvironmentSingletonProbe::ID), instances.front());
}

TEST(UtilTest, TestFnv1aHash)
{
#ifdef MSVC
    ASSERT_EQ(hash32, std::hash<std::string>()("SkyEngine"));
#endif
}

TEST(UtilTest, UuIdTest)
{
    {
        Uuid id = Uuid::Create();
        std::cout << id.ToString() << std::endl;
    }

    {
        Uuid id;
        std::cout << id.ToString() << std::endl;
    }

    std::string str = TestUuid::ID.ToString();
    ASSERT_EQ(str, std::string("12345678-0123-4567-8901-234567890123"));

    auto u1 = Uuid::CreateFromString("3B059DFF-EBBC-4A29-9EDC-5CDBA0B5F52C");
    auto u2 = Uuid::CreateFromString("E9BB7A21-3B46-4A3D-83FA-E5155A5F14C7");
    auto u3 = Uuid::CreateFromString("B4559DB8-A21B-4216-9FA5-84CC4A52FAAB");

    auto v1 = std::hash<Uuid>()(u1);
    auto v2 = std::hash<Uuid>()(u2);
    auto v3 = std::hash<Uuid>()(u3);

    {
        std::unordered_set<Uuid> test;
        test.emplace(u1);
        test.emplace(u2);
        test.emplace(u3);

        ASSERT_NE(v1, v2);
        ASSERT_NE(v2, v3);
        ASSERT_NE(v1, v3);
    }

    {
        std::set<Uuid> test;
        test.emplace(u1);
        test.emplace(u2);
        test.emplace(u3);

        ASSERT_NE(v1, v2);
        ASSERT_NE(v2, v3);
        ASSERT_NE(v1, v3);
    }
}

TEST(UtilTest, UuidHexDigitsHaveTheSameValueInBothCases)
{
    constexpr std::string_view lower = "0123456789abcdef";
    constexpr std::string_view upper = "0123456789ABCDEF";
    for (size_t value = 0; value < lower.size(); ++value) {
        EXPECT_EQ(GetDigit(lower[value]), value);
        EXPECT_EQ(GetDigit(upper[value]), value);
        std::string lowerText = "00000000-0000-0000-0000-000000000000";
        auto        upperText = lowerText;
        for (size_t index = 0; index < lowerText.size(); ++index) {
            if (lowerText[index] != '-') {
                lowerText[index] = lower[value];
                upperText[index] = upper[value];
            }
        }
        const auto lowerId = Uuid::CreateFromString(lowerText);
        const auto upperId = Uuid::CreateFromString(upperText);
        EXPECT_EQ(lowerId, upperId);
        EXPECT_EQ(lowerId.ToString(), upperText);
        for (const auto byte : lowerId.data)
            EXPECT_EQ(byte, static_cast<uint8_t>((value << 4U) | value));
    }
}

TEST(UtilTest, UuidMixedCasePreservesCanonicalIdentity)
{
    constexpr auto lower = Uuid::CreateFromString("01234567-89ab-cdef-0123-456789abcdef");
    constexpr auto upper = Uuid::CreateFromString("01234567-89AB-CDEF-0123-456789ABCDEF");
    constexpr auto mixed = Uuid::CreateFromString("01234567-89aB-cDeF-0123-456789AbCdEf");
    static_assert(lower.data[5] == 0xAB && lower.data[6] == 0xCD && lower.data[7] == 0xEF);
    EXPECT_EQ(lower, upper);
    EXPECT_EQ(mixed, upper);
    EXPECT_EQ(lower.ToString(), "01234567-89AB-CDEF-0123-456789ABCDEF");
    EXPECT_EQ(std::hash<Uuid>()(lower), std::hash<Uuid>()(upper));
}

static Uuid MakeUuidOrdering(uint64_t w0, uint64_t w1)
{
    Uuid id;
    id.word[0] = w0;
    id.word[1] = w1;
    return id;
}

TEST(UtilTest, UuidStrictOrdering)
{
    Uuid a = MakeUuidOrdering(1, 5);
    Uuid b = MakeUuidOrdering(1, 3);
    Uuid c = MakeUuidOrdering(2, 0);

    ASSERT_TRUE(b < a);
    ASSERT_TRUE(a < c);
    ASSERT_FALSE(a < a);

    // A partial-dominance comparator (w0<v0 && w1<v1) would report x,z as incomparable here.
    Uuid x = MakeUuidOrdering(1, 1);
    Uuid z = MakeUuidOrdering(5, 1);
    ASSERT_TRUE(x < z);
    ASSERT_FALSE(z < x);

    std::set<Uuid> ordered{a, b, c, x, z};
    auto           it   = ordered.begin();
    Uuid           prev = *it;
    ++it;
    for (; it != ordered.end(); ++it) {
        ASSERT_TRUE(prev < *it);
        prev = *it;
    }
}

TEST(UtilTest, AlignTest)
{
    ASSERT_EQ(Align(3, 4), 4);
    ASSERT_EQ(Align(5, 4), 8);
    ASSERT_EQ(Align(3, 8), 8);
}

enum ArrayBitTestE : uint32_t { VAL1 = 1, VAL4 = 4, VAL32 = 32, VAL33 = 33, MAX };
TEST(UtilTest, ArrayBitTest)
{
    ArrayBit<ArrayBitTestE, ArrayBitTestE::MAX> bit;
    bit.SetBit(ArrayBitTestE::VAL4);
    bit.SetBit(ArrayBitTestE::VAL33);
    ASSERT_EQ(bit.CheckBit(ArrayBitTestE::VAL1), false);
    ASSERT_EQ(bit.CheckBit(ArrayBitTestE::VAL4), true);
    ASSERT_EQ(bit.CheckBit(ArrayBitTestE::VAL32), false);
    ASSERT_EQ(bit.CheckBit(ArrayBitTestE::VAL33), true);

    bit.ResetBit(ArrayBitTestE::VAL4);
    ASSERT_EQ(bit.CheckBit(ArrayBitTestE::VAL4), false);

    bit.ResetBit(ArrayBitTestE::VAL33);
    ASSERT_EQ(bit.CheckBit(ArrayBitTestE::VAL33), false);
}

struct MemoryBuf {
    std::vector<uint8_t> data;
};

TEST(UtilTest, MemoryStreamTest)
{
}

TEST(TimeBlendTest, TimeBlendTest01)
{
    TimeBlend blend(1.f);

    blend.Update(0.2f);
    ASSERT_FLOAT_EQ(blend.GetAlpha(), 0.2f);

    blend.Update(0.2f);
    ASSERT_FLOAT_EQ(blend.GetAlpha(), 0.4f);

    blend.Update(0.3f);
    ASSERT_FLOAT_EQ(blend.GetAlpha(), 0.7f);

    blend.Update(0.5f);
    ASSERT_FLOAT_EQ(blend.GetAlpha(), 1.0f);

    blend.SetDesiredValue(0.5f);
    blend.SetBlendTime(0.5f);
    blend.Update(0.25f);
    ASSERT_FLOAT_EQ(blend.GetAlpha(), 0.75f);

    blend.Update(0.3f);
    ASSERT_FLOAT_EQ(blend.GetAlpha(), 0.5f);
}

TEST(UtilTest, BitUtil_CountBits)
{
    using sky::CountBits;

    uint8_t data0[4] = {0, 0, 0, 0};
    ASSERT_EQ(CountBits(data0, 4), 0u);

    uint8_t data1[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    ASSERT_EQ(CountBits(data1, 4), 32u);

    uint8_t data2[2] = {0x0F, 0xF0}; // 00001111, 11110000
    ASSERT_EQ(CountBits(data2, 2), 8u);

    uint8_t data3[1] = {0x01};
    ASSERT_EQ(CountBits(data3, 1), 1u);
    uint8_t data4[1] = {0x80};
    ASSERT_EQ(CountBits(data4, 1), 1u);

    ASSERT_EQ(CountBits(nullptr, 10), 0u);
    ASSERT_EQ(CountBits(data0, 0), 0u);
}
