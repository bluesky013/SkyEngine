#include <core/archive/StreamArchive.h>
#include <core/math/Vector3.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>
#include <limits>
#include <sstream>
#include <string>

using namespace sky;

TEST(JsonNumberValidationTest, NamedAndRootScalarArraysPreserveTheirDestinations)
{
    const auto check = []<typename T>(const char *literal, const T &original) {
        for (const auto &array : {std::string("[]"), std::string("[") + literal + "]", std::string("[") + literal + "," + literal + "]"}) {
            for (const bool named : {false, true}) {
                SCOPED_TRACE(array);
                SCOPED_TRACE(named);
                std::stringstream text(named ? "{\"value\":" + array + "}" : array);
                IStreamArchive    input(text);
                JsonInputArchive  reader(input);
                T                 output = original;
                if (named)
                    reader.LoadKeyValue("value", output);
                else
                    reader.LoadValueObject(output);
                EXPECT_FALSE(reader.GetError().empty());
                EXPECT_EQ(output, original);
            }
        }
    };
    check("true", false);
    check("1", uint64_t{42});
    check("1", uint32_t{42});
    check("1", uint16_t{42});
    check("1", uint8_t{42});
    check("1", int64_t{42});
    check("1", int32_t{42});
    check("1", int16_t{42});
    check("1", int8_t{42});
    check("1", char{42});
    check("0.0000058", 0.5f);
    check("0.0000058", 0.5);
    check("\"new\"", std::string("retained"));

    enum class Unit : uint32_t { RELATIVE, PHYSICAL };
    std::stringstream text("{\"unit\":[1,999]}");
    IStreamArchive    input(text);
    JsonInputArchive  reader(input);
    Unit              output = Unit::RELATIVE;
    reader.LoadKeyValue("unit", output);
    EXPECT_FALSE(reader.GetError().empty());
    EXPECT_EQ(output, Unit::RELATIVE);
}

TEST(JsonNumberValidationTest, ScalarsAndExplicitElementsRetainTheirTypesAndRanges)
{
    const auto check = []<typename T>(const char *literal, const T &expected) {
        for (const bool namedStart : {false, true}) {
            std::stringstream text(std::string("{\"value\":") + literal + ",\"items\":[" + literal + "]}");
            IStreamArchive    input(text);
            JsonInputArchive  reader(input);
            T                 output{};
            reader.LoadKeyValue("value", output);
            ASSERT_TRUE(reader.GetError().empty()) << reader.GetError();
            EXPECT_EQ(output, expected);
            if (namedStart)
                ASSERT_TRUE(reader.Start("items"));
            else
                ASSERT_EQ(reader.StartArray("items"), 1u);
            output = {};
            reader.LoadArrayElement(output);
            ASSERT_TRUE(reader.GetError().empty()) << reader.GetError();
            EXPECT_EQ(output, expected);
            reader.End();
        }
    };
    check("true", true);
    check("18446744073709551615", std::numeric_limits<uint64_t>::max());
    check("4294967295", std::numeric_limits<uint32_t>::max());
    check("65535", std::numeric_limits<uint16_t>::max());
    check("255", std::numeric_limits<uint8_t>::max());
    check("-9223372036854775808", std::numeric_limits<int64_t>::lowest());
    check("-2147483648", std::numeric_limits<int32_t>::lowest());
    check("-32768", std::numeric_limits<int16_t>::lowest());
    check("-128", std::numeric_limits<int8_t>::lowest());
    check("65", char{65});
    check("0.0000058", 5.8e-6f);
    check("0.0000058", 5.8e-6);
    check("\"retained\"", std::string("retained"));
}

TEST(JsonNumberValidationTest, ScalarFailuresDoNotNarrowOrOverwriteValues)
{
    const auto check = []<typename T>(const char *literal, const T &original) {
        SCOPED_TRACE(literal);
        std::stringstream text(literal);
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        T                 output = original;
        reader.LoadValueObject(output);
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_EQ(output, original);
    };
    check("256", uint8_t{42});
    check("-1", uint8_t{42});
    check("65536", uint16_t{42});
    check("4294967296", uint32_t{42});
    check("-1", uint64_t{42});
    check("128", int8_t{42});
    check("-129", int8_t{42});
    check("32768", int16_t{42});
    check("2147483648", int32_t{42});
    check("9223372036854775808", int64_t{42});
    check("1", false);
    check("null", 0.5f);
    check("1e39", 0.5f);
    check("false", std::string("retained"));
}

TEST(JsonNumberValidationTest, CheckedUnsignedReaderRejectsNamedArraysAndExhaustedCursors)
{
    for (const char *array : {"[]", "[1]", "[1,999]"}) {
        std::stringstream text(std::string("{\"unit\":") + array + "}");
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        ASSERT_TRUE(reader.Start("unit"));
        uint64_t output = 42;
        EXPECT_FALSE(reader.TryLoadUint64(output));
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_EQ(output, 42u);
        reader.End();
    }
    for (const char *array : {"[]", "[1]"}) {
        std::stringstream text(array);
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        const auto        count  = reader.StartRootArray();
        uint64_t          output = 42;
        if (count) {
            ASSERT_TRUE(reader.TryLoadUint64(output));
            EXPECT_EQ(output, 1u);
            reader.NextArrayElement();
        }
        output = 42;
        EXPECT_FALSE(reader.TryLoadUint64(output));
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_EQ(output, 42u);
        reader.End();
    }
}

TEST(JsonArrayBoundsTest, ActorHeaderErrorsPropagateWithoutComponents)
{
    const auto        id = Uuid::Create();
    std::stringstream text("{\"uuid\":\"" + id.ToString() + "\",\"name\":[\"actor\"],\"components\":[]}");
    IStreamArchive    input(text);
    JsonInputArchive  reader(input);
    Actor             actor;
    std::string       error;
    EXPECT_FALSE(actor.LoadJson(reader, &error));
    EXPECT_FALSE(reader.GetError().empty());
    EXPECT_EQ(error, reader.GetError());
}

TEST(JsonArrayBoundsTest, ReflectedObjectHeaderErrorsPreserveParentScopeAndDestination)
{
    const auto id = TypeInfo<TransformData>::RegisteredId().ToString();
    for (const auto &record :
         {std::string("{}"), "{\"classId\":[\"" + id + "\"],\"elements\":{}}", std::string("{\"classId\":\"invalid\",\"elements\":{}}"),
          "{\"classId\":\"" + id + "\"}", "{\"classId\":\"" + id + "\",\"elements\":[{}]}", "{\"classId\":\"" + id + "\",\"elements\":null}",
          "[{\"classId\":\"" + id + "\",\"elements\":{}}]"}) {
        SCOPED_TRACE(record);
        std::stringstream text("{\"value\":" + record + ",\"tail\":7}");
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        ASSERT_TRUE(reader.Start("value"));
        TransformData output;
        const auto    parent = Uuid::Create();
        output.parent        = parent;
        reader.LoadValueObject(output);
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_EQ(output.parent, parent);
        reader.End();
        EXPECT_TRUE(reader.HasMember("tail"));
    }
}

TEST(JsonNumberValidationTest, DoubleRejectsInvalidTypesWithoutChangingDestination)
{
    for (const char *value : {"null", "\"0.1\"", "false", "true", "{}", "[]", "[1]", "[1,2]", "1e309"}) {
        for (const bool named : {false, true}) {
            SCOPED_TRACE(value);
            SCOPED_TRACE(named);
            std::stringstream text(named ? std::string("{\"value\":") + value + "}" : value);
            IStreamArchive    input(text);
            JsonInputArchive  reader(input);
            double            output = 42.5;
            if (named)
                reader.LoadKeyValue("value", output);
            else
                reader.LoadValueObject(output);
            EXPECT_FALSE(reader.GetError().empty());
            EXPECT_DOUBLE_EQ(output, 42.5);
        }
    }
}

TEST(JsonNumberValidationTest, DoubleAcceptsFiniteRangeAndArrayElements)
{
    struct Case {
        const char *json;
        double      expected;
    };
    for (const auto &value :
         {Case{"0", 0.0}, Case{"-17", -17.0}, Case{"0.125", 0.125}, Case{"1.7976931348623157e308", std::numeric_limits<double>::max()},
          Case{"-1.7976931348623157e308", std::numeric_limits<double>::lowest()},
          Case{"2.2250738585072014e-308", std::numeric_limits<double>::min()}}) {
        SCOPED_TRACE(value.json);
        std::stringstream text(std::string("{\"value\":") + value.json + ",\"items\":[" + value.json + "]}");
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        double            output = 42.5;
        reader.LoadKeyValue("value", output);
        ASSERT_TRUE(reader.GetError().empty()) << reader.GetError();
        EXPECT_DOUBLE_EQ(output, value.expected);
        ASSERT_TRUE(reader.Start("items"));
        output = 42.5;
        reader.LoadArrayElement(output);
        EXPECT_TRUE(reader.GetError().empty()) << reader.GetError();
        EXPECT_DOUBLE_EQ(output, value.expected);
        reader.End();
    }
}

TEST(JsonArrayBoundsTest, VectorRejectsInvalidShapesWithoutChangingDestination)
{
    for (const char *value :
         {"null", "0.5", "\"gray\"", "{}", "[]", "[0.1]", "[0.1,0.2]", "[0.1,0.2,0.3,0.4]", "[[0.1,0.2,0.3],0.4,0.5]", "[0.1,\"gray\",0.3]"}) {
        for (const bool named : {false, true}) {
            SCOPED_TRACE(value);
            SCOPED_TRACE(named);
            std::stringstream text(named ? std::string("{\"value\":") + value + ",\"tail\":7}" : value);
            IStreamArchive    input(text);
            JsonInputArchive  reader(input);
            if (named)
                ASSERT_TRUE(reader.Start("value"));
            Vector3 output{7.f, 8.f, 9.f};
            reader.LoadValueObject(output);
            EXPECT_FALSE(reader.GetError().empty());
            EXPECT_EQ(output, (Vector3{7.f, 8.f, 9.f}));
            if (named) {
                reader.End();
                EXPECT_TRUE(reader.HasMember("tail"));
            }
        }
    }
}

TEST(JsonArrayBoundsTest, RootNamedAndSequenceVectorsKeepTheirOwnScopes)
{
    for (const bool named : {false, true}) {
        std::stringstream text(named ? "{\"value\":[0.1,0.2,0.3],\"tail\":7}" : "[0.1,0.2,0.3]");
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        if (named)
            ASSERT_TRUE(reader.Start("value"));
        Vector3 output;
        reader.LoadValueObject(output);
        EXPECT_TRUE(reader.GetError().empty());
        EXPECT_EQ(output, (Vector3{0.1f, 0.2f, 0.3f}));
        if (named) {
            reader.End();
            uint32_t tail = 0;
            reader.LoadKeyValue("tail", tail);
            EXPECT_EQ(tail, 7u);
            EXPECT_TRUE(reader.GetError().empty());
        }
    }
    for (const bool namedStart : {false, true}) {
        std::stringstream text("{\"items\":[[1,2,3],[4,5,6]],\"tail\":7}");
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        if (namedStart) {
            ASSERT_TRUE(reader.Start("items"));
        } else {
            ASSERT_EQ(reader.StartArray("items"), 2u);
        }
        Vector3 first, second;
        reader.LoadArrayElement(first);
        reader.LoadArrayElement(second);
        EXPECT_TRUE(reader.GetError().empty());
        EXPECT_EQ(first, (Vector3{1.f, 2.f, 3.f}));
        EXPECT_EQ(second, (Vector3{4.f, 5.f, 6.f}));
        reader.End();
        uint32_t tail = 0;
        reader.LoadKeyValue("tail", tail);
        EXPECT_EQ(tail, 7u);
        EXPECT_TRUE(reader.GetError().empty());
    }
}

TEST(JsonArrayBoundsTest, EmptyAndExhaustedArraysRejectReadsAndAdvancement)
{
    for (const bool namedStart : {false, true}) {
        for (const char *array : {"[]", "[1,2]"}) {
            std::stringstream text(std::string("{\"items\":") + array + ",\"tail\":7}");
            IStreamArchive    input(text);
            JsonInputArchive  reader(input);
            const uint32_t    count = array[1] == ']' ? 0u : 2u;
            if (namedStart)
                ASSERT_TRUE(reader.Start("items"));
            else
                ASSERT_EQ(reader.StartArray("items"), count);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t value = 0;
                reader.LoadArrayElement(value);
                EXPECT_EQ(value, i + 1);
            }
            EXPECT_TRUE(reader.GetError().empty());
            uint32_t retained = 42;
            reader.LoadArrayElement(retained);
            EXPECT_FALSE(reader.GetError().empty());
            EXPECT_EQ(retained, 42u);
            reader.NextArrayElement();
            reader.End();
            EXPECT_TRUE(reader.HasMember("tail"));
        }
    }
    std::stringstream text("[1]");
    IStreamArchive    input(text);
    JsonInputArchive  reader(input);
    ASSERT_EQ(reader.StartRootArray(), 1u);
    reader.NextArrayElement();
    EXPECT_TRUE(reader.GetError().empty());
    reader.NextArrayElement();
    EXPECT_FALSE(reader.GetError().empty());
    reader.End();
    EXPECT_TRUE(reader.IsRootArray());
}

TEST(JsonArrayBoundsTest, FailedElementDoesNotAdvanceAndAbsentArraysDoNotPush)
{
    std::stringstream text("{\"items\":[{\"first\":1},{\"second\":2}]}");
    IStreamArchive    input(text);
    JsonInputArchive  reader(input);
    ASSERT_EQ(reader.StartArray("items"), 2u);
    uint32_t output = 42;
    reader.LoadArrayElement(output);
    EXPECT_FALSE(reader.GetError().empty());
    EXPECT_EQ(output, 42u);
    EXPECT_TRUE(reader.HasMember("first"));
    reader.NextArrayElement();
    EXPECT_TRUE(reader.HasMember("first"));
    reader.End();
    EXPECT_TRUE(reader.HasMember("items"));

    std::stringstream validText("{\"scalar\":3,\"tail\":7}");
    IStreamArchive    validInput(validText);
    JsonInputArchive  validReader(validInput);
    EXPECT_EQ(validReader.StartArray("missing"), 0u);
    EXPECT_EQ(validReader.StartArray("scalar"), 0u);
    EXPECT_EQ(validReader.StartRootArray(), 0u);
    EXPECT_TRUE(validReader.GetError().empty());
    uint32_t tail = 0;
    validReader.LoadKeyValue("tail", tail);
    EXPECT_EQ(tail, 7u);
    EXPECT_TRUE(validReader.GetError().empty());
}
