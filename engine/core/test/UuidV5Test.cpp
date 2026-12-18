//
// Created on 2026/12/02.
//

#include <core/util/Uuid.h>

#include <gtest/gtest.h>
#include <string>
#include <string_view>

namespace {
    constexpr auto DNS_NAMESPACE = sky::Uuid::CreateFromString("6BA7B810-9DAD-11D1-80B4-00C04FD430C8");

    void ExpectNameUuid(const sky::Uuid &nameSpace, std::string_view name, std::string_view expected)
    {
        const auto id = sky::Uuid::CreateNameV5(nameSpace, name);
        EXPECT_EQ(id.ToString(), expected);
        EXPECT_EQ(id.data[6] >> 4, 5);
        EXPECT_EQ(id.data[8] & 0xC0, 0x80);
        EXPECT_EQ(sky::Uuid::CreateFromString(id.ToString()), id);
    }
} // namespace

TEST(UuidV5Test, StandardDnsVectors)
{
    // RFC 9562 Appendix A.4; other fixed vectors use Python uuid/hashlib as the independent oracle.
    ExpectNameUuid(DNS_NAMESPACE, "www.example.com", "2ED6657D-E927-568B-95E1-2665A8AEA6A2");
    ExpectNameUuid(DNS_NAMESPACE, "www.widgets.com", "21F7F8DE-8051-5B89-8680-0195EF798B6A");
}

TEST(UuidV5Test, PaddingBoundariesAndLongNames)
{
    struct Vector {
        size_t           length;
        std::string_view expected;
    };
    // The 16 namespace bytes count towards the SHA-1 block and padding boundaries.
    constexpr Vector vectors[] = {
        {0, "4EBD0208-8328-5D69-8C44-EC50939C0967"},    {1, "4F3F2898-69E3-5A0D-820A-C4E87987DBCE"},
        {39, "5824F981-4282-59D4-9716-ACB6D741350E"},   {40, "39F39C20-DB47-5131-8879-62F8F67F9014"},
        {47, "660C273C-8A00-5941-B6F4-8D0AFED88966"},   {48, "7280CC42-274A-5C4A-91FC-AE23F853EEB7"},
        {49, "69349718-028B-5FF0-A00F-C024DED6E6EE"},   {103, "1CF1B329-74B7-50B0-A819-28E28C61C775"},
        {104, "31477A3F-211D-5651-B3CE-BE7C82999E70"},  {111, "5A333448-30C7-569B-AB96-842BDDFBE8CA"},
        {112, "AB683AD5-4DE4-5FAF-BF37-0788E34176DA"},  {113, "E266259E-D3B2-50CD-B9C3-A87855DFAA68"},
        {4096, "3D58B20C-B6BA-5689-98B0-8630688B7002"}, {1000000, "DD84949F-7D7C-5758-B9B0-F7135200CD5D"},
    };
    for (const auto &vector : vectors) {
        SCOPED_TRACE(vector.length);
        ExpectNameUuid(DNS_NAMESPACE, std::string(vector.length, 'a'), vector.expected);
    }
}

TEST(UuidV5Test, PreservesExactByteRange)
{
    ExpectNameUuid(DNS_NAMESPACE, std::string_view("a\0b", 3), "0A63F66B-E02F-5D2D-9FD4-AAD819CF5352");
    constexpr char slice[] = {'!', 'a', '?'};
    ExpectNameUuid(DNS_NAMESPACE, std::string_view(slice + 1, 1), "4F3F2898-69E3-5A0D-820A-C4E87987DBCE");
    ExpectNameUuid(DNS_NAMESPACE, "a\x80\xFFz", "F5C98DF1-ADF4-5E77-ACF7-10B4B5BC5AFD");

    std::string bytes;
    for (unsigned int i = 0; i < 256; ++i)
        bytes.push_back(static_cast<char>(i));
    ExpectNameUuid(DNS_NAMESPACE, bytes, "1B4145F3-8E10-5F5E-9A5D-4BB90029B5EF");
}

TEST(UuidV5Test, DoesNotNormalizeText)
{
    ExpectNameUuid(DNS_NAMESPACE, "\xE5\x9F\x8E\xE5\xB8\x82/\xE8\xA1\x97\xE5\x8C\xBA", "AD4FA713-89A5-577D-A87E-1BF7BC23A3E2");
    ExpectNameUuid(DNS_NAMESPACE, "\xC3\xA9", "EBFE0AF8-3997-5ADE-B634-BA92CF69F557");
    ExpectNameUuid(DNS_NAMESPACE, "e\xCC\x81", "39004B7F-2A0B-588C-88F7-AA24552A7636");
    ExpectNameUuid(DNS_NAMESPACE, "Name", "D3204A62-8DE1-5BC7-929E-F30743F5FF2A");
    ExpectNameUuid(DNS_NAMESPACE, "name", "9B8EDCA0-90F2-5031-8E5D-3F708834696C");
}

TEST(UuidV5Test, AcceptsNilNamespaceAndEmptyName)
{
    ExpectNameUuid({}, {}, "E129F27C-5103-5C5C-844B-CDF0A15E160D");
    ExpectNameUuid({}, "www.example.com", "399FC331-BE2B-5B56-B676-D6F38DAE5AAA");
    ExpectNameUuid(DNS_NAMESPACE, {}, "4EBD0208-8328-5D69-8C44-EC50939C0967");
}

TEST(UuidV5Test, RepeatedCallsKeepIndependentState)
{
    const auto expected = sky::Uuid::CreateNameV5(DNS_NAMESPACE, "www.example.com");
    const auto seeded   = sky::Uuid::CreateWithSeed(123);
    for (int i = 0; i < 8; ++i) {
        const auto nested = sky::Uuid::CreateNameV5(expected, "www.example.com");
        EXPECT_FALSE(nested == expected);
        EXPECT_EQ(sky::Uuid::CreateNameV5(DNS_NAMESPACE, "www.example.com"), expected);
        EXPECT_EQ(sky::Uuid::CreateWithSeed(123), seeded);
    }
}

TEST(UuidV5Test, MatchesCityLabIdentityVectors)
{
    constexpr auto nameSpace = sky::Uuid::CreateFromString("57700DED-127D-4350-89E8-F3DAC4BC67B0");
    constexpr auto lowerCase = sky::Uuid::CreateFromString("57700ded-127d-4350-89e8-f3dac4bc67b0");
    EXPECT_EQ(lowerCase, nameSpace);
    ExpectNameUuid(lowerCase, "collision/ground", "55155C07-0674-5F18-ABAB-8EDEE84E8D01");
    ExpectNameUuid(nameSpace, "city.world", "CA6BDC8F-5AC4-50BC-AABB-6A5AF91F9BBB");
    ExpectNameUuid(nameSpace, "city-cell--1-0.glb", "7AF3FD02-EA50-5563-A3F1-D818AE79AC6C");
    ExpectNameUuid(nameSpace, "city-cell--2--2.glb", "067D45E6-AEFE-502D-A0FB-0605B94C3985");
    ExpectNameUuid(nameSpace, "city-cell--2--2", "82D5C7F5-FBA3-5079-9653-00E6F5A947E6");
    ExpectNameUuid(nameSpace, "collision/block-0-0", "328DBB2F-640B-5BF6-BF05-A5B9C1ABBC53");
}

TEST(UuidV5Test, ParsesEveryHexDigitInEitherCase)
{
    constexpr auto upper = sky::Uuid::CreateFromString("01234567-89AB-CDEF-ABCD-EF0123456789");
    constexpr auto lower = sky::Uuid::CreateFromString("01234567-89ab-cdef-abcd-ef0123456789");
    EXPECT_EQ(upper, lower);
    EXPECT_EQ(lower.ToString(), "01234567-89AB-CDEF-ABCD-EF0123456789");
    EXPECT_EQ(sky::GetDigit('g'), std::string::npos);
}
