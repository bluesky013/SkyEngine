#include <editor/render/UiSnapshotProducer.h>

#include <aurora/renderer/RendererTypes.h>
#include <gtest/gtest.h>

#include <variant>

using namespace sky;
using namespace sky::editor;

TEST(UiSnapshotProducerTest, B14InvalidAtlasUpdateReportsErrorWithoutReplacingOwnedPixels)
{
    UiSnapshotProducer producer(1);
    const auto         texture = producer.RegisterTexture({1, 1, {255, 0, 0, 255}});
    ASSERT_GE(texture, 2u);
    producer.UpdateTexture(texture, {2, 2, {0, 0, 255, 255}});
    EXPECT_EQ(producer.CpuBytes(), 8u);
    const auto result = producer.Snapshot(Name("ui"), {0, 1}, {32, 32}, {}, {});
    ASSERT_TRUE(std::holds_alternative<aurora::RendererError>(result));
    EXPECT_EQ(std::get<aurora::RendererError>(result).code, aurora::RendererErrorCode::INVALID_ARGUMENT);
}

