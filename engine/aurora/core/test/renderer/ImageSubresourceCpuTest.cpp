#include "graph/FrameGraphBuilder.h"
#include <aurora/rdg/DeviceFrameContext.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace sky;
using namespace sky::aurora;

TEST(FrameGraphImports, ImagesUseOnePhysicalIdentityAndRejectConflictingDeclarations)
{
    FrameGraphBuilder builder;
    FrameGraphImage   image;
    image.image             = ImagePtr(new Image());
    image.descriptor.format = PixelFormat::RGBA8_UNORM;
    const auto imported     = builder.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(imported));
    const auto handle = std::get<GraphImageHandle>(imported);
    for (uint32_t i = 0; i < 4; ++i) {
        auto conflict = image;
        if (i == 0)
            conflict.initial = ImageLayout::TRANSFER_DST;
        else if (i == 1)
            conflict.final = ImageLayout::COLOR_ATTACHMENT;
        else if (i == 2)
            conflict.initialized = true;
        else
            ++conflict.descriptor.mipLevels;
        const auto rejected = builder.Import(conflict);
        ASSERT_TRUE(std::holds_alternative<FrameError>(rejected));
        EXPECT_EQ(std::get<FrameError>(rejected).code, FrameErrorCode::INVALID_ARGUMENT);
    }
    for (uint32_t i = 1; i < MAX_GRAPH_IMAGES; ++i) {
        auto other  = image;
        other.image = ImagePtr(new Image());
        ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(builder.Import(other)));
    }
#if SKY_ENABLE_RESOURCE_NAME
    image.descriptor.name = "same storage";
#endif
    const auto duplicate = builder.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(duplicate));
    EXPECT_EQ(std::get<GraphImageHandle>(duplicate), handle);
    auto frozen = builder.Freeze();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
    const auto &graph = std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen);
    EXPECT_EQ(graph->GetData().images.size(), MAX_GRAPH_IMAGES);
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(image)));
    auto data      = graph->GetData();
    data.images[1] = data.images[0];
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(graph->GetId(), std::move(data)))));
}

TEST(FrameGraphImports, PartialContentsUseCanonicalUnionAndRejectInvalidRanges)
{
    FrameGraphBuilder builder;
    FrameGraphImage   image;
    image.image                  = ImagePtr(new Image());
    image.descriptor.extent      = {16, 8, 1};
    image.descriptor.mipLevels   = 4;
    image.descriptor.arrayLayers = 3;
    image.descriptor.format      = PixelFormat::RGBA8_UNORM;
    image.initial = image.final = ImageLayout::GENERAL;
    image.initializedRanges     = {{1, 2, 1, 2, AspectFlagBit::COLOR_BIT}};
    const auto resolved         = ResolveInitializedImageContents(image);
    ASSERT_TRUE(std::holds_alternative<ResolvedImageContents>(resolved));
    EXPECT_EQ(std::get<ResolvedImageContents>(resolved).ranges, (std::vector<ImageContentSpan>{{298, 338}, {468, 508}}));
    const auto first = builder.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(first));
    auto split              = image;
    split.initializedRanges = {{2, 1, 1, 2, AspectFlagBit::COLOR_BIT},
                               {1, 1, 2, 1, AspectFlagBit::COLOR_BIT},
                               {1, 1, 1, 1, AspectFlagBit::COLOR_BIT},
                               {1, 2, 1, 1, AspectFlagBit::COLOR_BIT}};
    const auto duplicate    = builder.Import(split);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(duplicate));
    EXPECT_EQ(std::get<GraphImageHandle>(duplicate), std::get<GraphImageHandle>(first));
    split.initializedRanges.pop_back();
    split.initializedRanges.pop_back();
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(split)));
    for (uint32_t fault = 0; fault < 10; ++fault) {
        auto  invalid = image;
        auto &range   = invalid.initializedRanges.front();
        switch (fault) {
        case 0: invalid.initialized = true; break;
        case 1: invalid.initial = ImageLayout::UNDEFINED; break;
        case 2: invalid.transient = true; break;
        case 3: range.levels = 0; break;
        case 4: range.layers = 0; break;
        case 5: range.baseLevel = UINT32_MAX; break;
        case 6: range.baseLayer = 3; break;
        case 7: range.layers = UINT32_MAX; break;
        case 8: range.aspectMask = AspectFlagBit::DEPTH_BIT; break;
        case 9: invalid.initializedRanges.resize(257, range); break;
        }
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(invalid))) << fault;
        EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(invalid))) << fault;
    }
    FrameGraphBuilder complete;
    image.initialized = true;
    image.initializedRanges.clear();
    const auto full = complete.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(full));
    image.initialized       = false;
    image.initializedRanges = {{0, 4, 0, 3, AspectFlagBit::COLOR_BIT}};
    const auto equivalent   = complete.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(equivalent));
    EXPECT_EQ(std::get<GraphImageHandle>(equivalent), std::get<GraphImageHandle>(full));
}

TEST(FrameGraphImports, ImageStateBudgetIsCheckedBeforeNativeAllocation)
{
    FrameGraphData data;
    for (uint32_t i = 0; i < 2; ++i) {
        FrameGraphImage image;
        image.image                  = ImagePtr(new Image());
        image.descriptor.format      = PixelFormat::RGBA8_UNORM;
        image.descriptor.arrayLayers = MAX_FRAME_IMAGE_SUBRESOURCES / 2 + 1;
        data.images.push_back(image);
    }
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    data.images[0].descriptor.arrayLayers = MAX_FRAME_IMAGE_SUBRESOURCES + 1;
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(data.images[0])));
    for (auto &image : data.images)
        image.descriptor.arrayLayers = 1;
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(data)))));
}

TEST(FrameGraphImports, RectangleRangesAndImageAddressesAreBoundedBeforeNativeAllocation)
{
    FrameGraphData  data;
    FrameGraphImage image;
    image.image             = ImagePtr(new Image());
    image.descriptor.format = PixelFormat::RGBA8_UNORM;
    image.descriptor.extent = {2, MAX_FRAME_IMAGE_COPY_RANGES, 1};
    data.images.push_back(image);
    FrameGraphBuffer buffer;
    buffer.buffer      = BufferPtr(new Buffer());
    buffer.size        = uint64_t(MAX_FRAME_IMAGE_COPY_RANGES) * 4;
    buffer.initialized = true;
    data.buffers.push_back(buffer);
    BufferImageCopyPass pass;
    pass.buffer             = {1, 0};
    pass.image              = {1, 0};
    pass.region.imageExtent = {1, MAX_FRAME_IMAGE_COPY_RANGES, 1};
    pass.sideEffect         = true;
    data.passes.push_back(pass);
    auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    const auto &budgetError = std::get<FrameError>(result);
    EXPECT_EQ(budgetError.code, FrameErrorCode::OUT_OF_MEMORY);
    EXPECT_NE(budgetError.message.find("Frame access work budget exceeded"), std::string::npos);
    EXPECT_NE(budgetError.message.find("pass=0"), std::string::npos);
    EXPECT_NE(budgetError.message.find("image=0"), std::string::npos);
    data.passes.clear();
    data.images[0].descriptor.extent      = {UINT32_MAX, 1073741824, 1};
    data.images[0].descriptor.arrayLayers = 5;
    result                                = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    const auto &addressError = std::get<FrameError>(result);
    EXPECT_EQ(addressError.code, FrameErrorCode::COMPILE_FAILED);
    EXPECT_NE(addressError.message.find("Image content address overflow"), std::string::npos);
    EXPECT_NE(addressError.message.find("image=0"), std::string::npos);
    data.images[0].descriptor.arrayLayers = 1;
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(data)))));
}

TEST(FrameGraphImports, RectangleImportsCompareCoverageRatherThanDeclarationShape)
{
    FrameGraphImage image;
    image.image                = ImagePtr(new Image());
    image.descriptor.format    = PixelFormat::RGBA8_UNORM;
    image.descriptor.extent    = {8, 4, 1};
    image.descriptor.mipLevels = image.descriptor.arrayLayers = 2;
    image.initial = image.final = ImageLayout::GENERAL;
    image.initializedRanges     = {{1, 1, 0, 1, AspectFlagBit::COLOR_BIT}};
    image.initializedRegions    = {{0, 1, {{0, 0}, {4, 4}}}};
    const auto partial          = ResolveInitializedImageContents(image);
    ASSERT_TRUE(std::holds_alternative<ResolvedImageContents>(partial));
    EXPECT_EQ(std::get<ResolvedImageContents>(partial).subresourceOffsets, (std::vector<uint64_t>{0, 32, 40, 72, 80}));
    EXPECT_EQ(std::get<ResolvedImageContents>(partial).ranges, (std::vector<ImageContentSpan>{{32, 44}, {48, 52}, {56, 60}, {64, 68}}));
    image.initializedRegions.push_back({0, 1, {{4, 0}, {4, 4}}});
    FrameGraphBuilder builder;
    const auto        first = builder.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(first));
    auto equivalent = image;
    equivalent.initializedRegions.clear();
    equivalent.initializedRanges.push_back({0, 1, 1, 1, AspectFlagBit::COLOR_BIT});
    const auto second = builder.Import(equivalent);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(second));
    EXPECT_EQ(std::get<GraphImageHandle>(first), std::get<GraphImageHandle>(second));
    std::reverse(image.initializedRegions.begin(), image.initializedRegions.end());
    image.initializedRegions.push_back({0, 1, {{2, 1}, {4, 2}}});
    EXPECT_TRUE(std::holds_alternative<GraphImageHandle>(builder.Import(image)));
    image.initializedRegions.pop_back();
    --image.initializedRegions.front().rectangle.extent.height;
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(image)));
}

TEST(FrameGraphImports, RectangleImportValidationCannotBeBypassedByFrozenDeclarations)
{
    FrameGraphImage image;
    image.image                = ImagePtr(new Image());
    image.descriptor.format    = PixelFormat::RGBA8_UNORM;
    image.descriptor.extent    = {8, 4, 1};
    image.descriptor.mipLevels = image.descriptor.arrayLayers = 2;
    image.initial = image.final = ImageLayout::GENERAL;
    image.initializedRegions    = {{1, 1, {{1, 0}, {2, 2}}}};
    for (uint32_t fault = 0; fault < 21; ++fault) {
        auto  invalid = image;
        auto &region  = invalid.initializedRegions.front();
        switch (fault) {
        case 0: region.rectangle.offset.x = -1; break;
        case 1: region.rectangle.offset.y = -1; break;
        case 2: region.rectangle.extent.width = 0; break;
        case 3: region.rectangle.extent.height = 0; break;
        case 4: region.rectangle.offset.x = 4; break;
        case 5: region.rectangle.offset.y = 2; break;
        case 6: region.rectangle.extent.width = UINT32_MAX; break;
        case 7: region.rectangle.extent.height = UINT32_MAX; break;
        case 8: region.mip = UINT32_MAX; break;
        case 9: region.layer = 2; break;
        case 10: invalid.initialized = true; break;
        case 11: invalid.initial = ImageLayout::UNDEFINED; break;
        case 12: invalid.transient = true; break;
        case 13: invalid.descriptor.format = PixelFormat::D32; break;
        case 14: invalid.descriptor.samples = SampleCount::X2; break;
        case 15: invalid.descriptor.extent.depth = 2; break;
        case 16: invalid.descriptor.imageType = ImageType::IMAGE_3D; break;
        case 17: invalid.initializedRegions.resize(257, region); break;
        case 18: invalid.descriptor.mipLevels = 33; break;
        case 19: invalid.descriptor.extent.width = 0; break;
        case 20: invalid.initializedRanges.resize(256, {0, 1, 0, 1, AspectFlagBit::COLOR_BIT}); break;
        }
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(invalid))) << fault;
        FrameGraphBuilder builder;
        EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(invalid))) << fault;
        FrameGraphData data;
        data.images.push_back(std::move(invalid));
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(data))))) << fault;
    }
}

TEST(FrameGraphImports, InitialRectangleExpansionSharesOneGraphBudgetEvenForUnusedImages)
{
    FrameGraphImage image;
    image.image             = ImagePtr(new Image());
    image.descriptor.format = PixelFormat::RGBA8_UNORM;
    image.descriptor.extent = {2, MAX_FRAME_IMAGE_INITIAL_RANGES / 2 + 1, 1};
    image.initial = image.final = ImageLayout::GENERAL;
    image.initializedRegions    = {{0, 0, {{0, 0}, {1, image.descriptor.extent.height}}}};
    FrameGraphData data;
    data.images.push_back(image);
    image.image = ImagePtr(new Image());
    data.images.push_back(image);
    auto result = AnalyzeFrameGraph(FrozenFrameGraph(1, data));
    ASSERT_TRUE(std::holds_alternative<FrameError>(result));
    const auto &error = std::get<FrameError>(result);
    EXPECT_EQ(error.code, FrameErrorCode::COMPILE_FAILED);
    EXPECT_NE(error.message.find("Initial image content range budget exceeded"), std::string::npos);
    EXPECT_NE(error.message.find("image=1"), std::string::npos);
    for (auto &input : data.images)
        --input.initializedRegions.front().rectangle.extent.height;
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    image.descriptor.extent.height                           = UINT32_MAX;
    image.initializedRegions.front().rectangle.extent.height = UINT32_MAX;
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(image)));
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(image, UINT32_MAX)));
    image.initializedRegions.front().rectangle.extent.width = 2;
    const auto contiguous                                   = ResolveInitializedImageContents(image, 1);
    ASSERT_TRUE(std::holds_alternative<ResolvedImageContents>(contiguous));
    EXPECT_EQ(std::get<ResolvedImageContents>(contiguous).ranges, (std::vector<ImageContentSpan>{{0, uint64_t(UINT32_MAX) * 2}}));
}

TEST(FrameGraphImports, ImageBoundaryTablesCompareSemanticLayoutsAndRequireExactCoverage)
{
    FrameGraphImage image;
    image.image                  = ImagePtr(new Image());
    image.descriptor.extent      = {8, 4, 1};
    image.descriptor.mipLevels   = 3;
    image.descriptor.arrayLayers = 2;
    image.descriptor.format      = PixelFormat::RGBA8_UNORM;
    image.initial = image.final = ImageLayout::GENERAL;
    FrameGraphBuilder builder;
    const auto        first = builder.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(first));
    image.initial         = ImageBoundaryState{std::vector<ImageLayout>(6, ImageLayout::GENERAL)};
    image.final           = image.initial;
    const auto equivalent = builder.Import(image);
    ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(equivalent));
    EXPECT_EQ(std::get<GraphImageHandle>(first), std::get<GraphImageHandle>(equivalent));
    std::get<std::vector<ImageLayout>>(image.final.layouts)[5] = ImageLayout::TRANSFER_DST;
    EXPECT_TRUE(std::holds_alternative<FrameError>(builder.Import(image)));
    for (uint32_t fault = 0; fault < 6; ++fault) {
        auto  invalid = image;
        auto &initial = std::get<std::vector<ImageLayout>>(invalid.initial.layouts);
        auto &final   = std::get<std::vector<ImageLayout>>(invalid.final.layouts);
        switch (fault) {
        case 0: initial.clear(); break;
        case 1: initial.pop_back(); break;
        case 2: initial.push_back(ImageLayout::GENERAL); break;
        case 3: initial[5] = static_cast<ImageLayout>(UINT32_MAX); break;
        case 4: final[5] = ImageLayout::UNDEFINED; break;
        case 5: final[5] = static_cast<ImageLayout>(UINT32_MAX); break;
        }
        FrameGraphBuilder rejected;
        EXPECT_TRUE(std::holds_alternative<FrameError>(rejected.Import(invalid))) << fault;
        FrameGraphData data;
        data.images.push_back(invalid);
        EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, std::move(data))))) << fault;
    }
    EXPECT_TRUE(ValidateImageBoundaryState(image.initial, MAX_FRAME_IMAGE_SUBRESOURCES + uint64_t{1}));
    EXPECT_TRUE(ValidateImageBoundaryState(ImageLayout::GENERAL, uint64_t{UINT32_MAX} * UINT32_MAX));
}

TEST(FrameGraphImports, MixedUndefinedLayoutsOnlyRejectContentsOnUndefinedSubresources)
{
    FrameGraphImage image;
    image.image                  = ImagePtr(new Image());
    image.descriptor.extent      = {4, 4, 1};
    image.descriptor.mipLevels   = 2;
    image.descriptor.arrayLayers = 2;
    image.descriptor.format      = PixelFormat::RGBA8_UNORM;
    image.initial            = ImageBoundaryState{{ImageLayout::UNDEFINED, ImageLayout::GENERAL, ImageLayout::UNDEFINED, ImageLayout::TRANSFER_SRC}};
    image.final              = ImageLayout::GENERAL;
    image.initializedRanges  = {{1, 1, 0, 1, AspectFlagBit::COLOR_BIT}};
    image.initializedRegions = {{1, 1, {{0, 0}, {1, 1}}}};
    EXPECT_TRUE(std::holds_alternative<ResolvedImageContents>(ResolveInitializedImageContents(image)));
    FrameGraphData data;
    data.images.push_back(image);
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    for (uint32_t fault = 0; fault < 3; ++fault) {
        auto invalid = image;
        if (fault == 0)
            invalid.initializedRanges.front().baseLevel = 0;
        if (fault == 1)
            invalid.initializedRegions.front().mip = 0;
        if (fault == 2) {
            invalid.initializedRanges.clear();
            invalid.initializedRegions.clear();
            invalid.initialized = true;
        }
        EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveInitializedImageContents(invalid))) << fault;
    }
    data.imageExports.push_back({1, 0});
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    data.imageExports.clear();
    data.images.front().image     = {};
    data.images.front().transient = true;
    data.images.front().initializedRanges.clear();
    data.images.front().initializedRegions.clear();
    data.images.front().descriptor.usage = ImageUsageFlagBit::TRANSFER_DST;
    data.images.front().initial          = ImageBoundaryState{std::vector<ImageLayout>(4, ImageLayout::UNDEFINED)};
    data.images.front().final            = ImageBoundaryState{std::vector<ImageLayout>(4, ImageLayout::GENERAL)};
    EXPECT_TRUE(std::holds_alternative<FrameGraphAnalysis>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
    std::get<std::vector<ImageLayout>>(data.images.front().final.layouts)[3] = ImageLayout::TRANSFER_DST;
    EXPECT_TRUE(std::holds_alternative<FrameError>(AnalyzeFrameGraph(FrozenFrameGraph(1, data))));
}

