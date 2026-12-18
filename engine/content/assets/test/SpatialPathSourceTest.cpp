//
// Created on 2026/12/02.
//

#include <content/assets/SpatialPathSource.h>
#include <gtest/gtest.h>

namespace {
    const std::string source = R"({"schema":1,"closed":false,"segments":[{"label":"a","kind":1,"control":[[0,0,0],[0,0,10],[10,0,10],[10,0,0]]}]})";
}
TEST(SpatialPathSource, RoundTripPreservesDoubleAndLabels)
{
    sky::content::SpatialPathSource value;
    std::string                     error, first, second;
    ASSERT_TRUE(sky::content::ParseSpatialPathSource(source, value, error)) << error;
    value.path.segments[0].control[1][2] = 10.123456789123;
    ASSERT_TRUE(sky::content::WriteSpatialPathSource(value, first, error));
    ASSERT_TRUE(sky::content::ParseSpatialPathSource(first, value, error));
    ASSERT_TRUE(sky::content::WriteSpatialPathSource(value, second, error));
    EXPECT_EQ(first, second);
    EXPECT_EQ(value.labels[0], "a");
    EXPECT_DOUBLE_EQ(value.path.segments[0].control[1][2], 10.123456789123);
}
TEST(SpatialPathSource, InvalidVersionEnumAndOversizePreserveOutput)
{
    sky::content::SpatialPathSource value;
    std::string                     error, before, after;
    ASSERT_TRUE(sky::content::ParseSpatialPathSource(source, value, error));
    ASSERT_TRUE(sky::content::WriteSpatialPathSource(value, before, error));
    for (const auto n : {2u, 256u, 4294967295u}) {
        auto input = source;
        input.replace(input.find("\"kind\":1"), 8, "\"kind\":" + std::to_string(n));
        EXPECT_FALSE(sky::content::ParseSpatialPathSource(input, value, error));
    }
    EXPECT_FALSE(sky::content::ParseSpatialPathSource(R"({"schema":2,"closed":false,"segments":[]})", value, error));
    EXPECT_FALSE(sky::content::ParseSpatialPathSource(std::string(1024 * 1024 + 1, ' '), value, error));
    ASSERT_TRUE(sky::content::WriteSpatialPathSource(value, after, error));
    EXPECT_EQ(before, after);
}
