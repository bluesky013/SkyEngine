#include <editor/render/UiSnapshotProducer.h>

#include <aurora/renderer/RendererTypes.h>
#include <gtest/gtest.h>

#include <limits>
#include <variant>
#include <vector>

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

TEST(UiSnapshotProducerTest, RecoverableTextureBudgetExhaustionDoesNotLatchFatalSnapshotError)
{
    UiSnapshotProducer    producer(1);
    ui::UIImageData       tiny{1, 1, {255, 255, 255, 255}};
    // Fill the 1024-entry count cap (slot 0 is the built-in white pixel).
    std::vector<ui::UITextureId> ids;
    ids.reserve(1024);
    for (uint32_t i = 0; i < 1023; ++i) {
        const auto id = producer.RegisterTexture(tiny);
        ASSERT_GE(id, 2u);
        ids.push_back(id);
    }
    EXPECT_EQ(producer.RegisterTexture(tiny), 0u);
    const auto snapshot = producer.Snapshot(Name("ui"), {0, 1}, {32, 32}, {}, {});
    EXPECT_TRUE(std::holds_alternative<aurora::FrameExtensionPayload>(snapshot));
    producer.ReleaseTexture(ids.back());
    EXPECT_GE(producer.RegisterTexture(tiny), 2u);
}
