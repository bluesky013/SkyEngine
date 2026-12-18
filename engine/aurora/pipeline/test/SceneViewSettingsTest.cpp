#include "BloomPass.h"
#include "GlobalBlock.h"
#include "SceneBatch.h"
#include "SceneEnvironmentPass.h"
#include "SceneGiPass.h"
#include "SceneLightingPass.h"
#include "SceneSkyProbePass.h"
#include "SceneTransparentRenderer.h"
#include "SelectionMaskPass.h"
#include "SelectionOutlinePass.h"
#include "ShaderArtifactTest.h"
#include "ShaderSourcesFixture.h"
#include "TransparentPass.h"
#include <algorithm>
#include <aurora/pipeline/SceneHighlight.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <set>
#include <string_view>

using namespace sky;
using namespace sky::aurora;

TEST(SceneViewSettingsTest, SceneInputIgnoresPublicTsaaPaddingBytes)
{
    SceneViewSettings first{.hdr = 1}, second{.hdr = 1};
    first.tsaa               = {.mode          = SceneTsaaMode::TSAA,
                                .historyWeight = .73f,
                                .varianceGamma = 1.25f,
                                .sharpen       = .4f,
                                .debug         = SceneTsaaDebug::REJECTION_REASON,
                                .statistics    = true};
    second.tsaa              = first.tsaa;
    const size_t padding     = offsetof(SceneTsaaSettings, statistics) + sizeof(bool);
    auto         firstBytes  = std::as_writable_bytes(std::span{&first.tsaa, 1});
    auto         secondBytes = std::as_writable_bytes(std::span{&second.tsaa, 1});
    std::fill(firstBytes.begin() + padding, firstBytes.end(), std::byte{0xA5});
    std::fill(secondBytes.begin() + padding, secondBytes.end(), std::byte{0x5A});
    ASSERT_EQ(first.tsaa, second.tsaa);
    const auto encoded = SceneViewInput(Name("scene"), {0, 1}, first);
    EXPECT_EQ(encoded.bytes, SceneViewInput(Name("scene"), {0, 1}, second).bytes);
    EXPECT_FALSE(CreateSceneRenderFeature(Name("scene"))->Validate(encoded));
}

TEST(SceneViewSettingsTest, SceneInputPreservesTsaaFieldsAndRejectsMalformedWireValues)
{
    const Name        name("scene");
    const auto        feature = CreateSceneRenderFeature(name);
    SceneViewSettings settings{.hdr = 1};
    settings.tsaa      = {.mode          = SceneTsaaMode::TSAA,
                          .historyWeight = .73f,
                          .varianceGamma = 1.25f,
                          .sharpen       = .4f,
                          .debug         = SceneTsaaDebug::REJECTION_REASON,
                          .statistics    = true};
    const auto encoded = SceneViewInput(name, {0, 1}, settings);
    ASSERT_FALSE(feature->Validate(encoded));
    // The six TSAA words precede the three environment resource indices in the owned packet.
    constexpr size_t wordCount = 6;
    ASSERT_GE(encoded.bytes.size(), (wordCount + 3) * sizeof(uint32_t));
    const size_t                    offset = encoded.bytes.size() - (wordCount + 3) * sizeof(uint32_t);
    std::array<uint32_t, wordCount> words;
    std::memcpy(words.data(), encoded.bytes.data() + offset, sizeof(words));
    EXPECT_EQ(words[0], static_cast<uint32_t>(settings.tsaa.mode));
    EXPECT_EQ(std::bit_cast<float>(words[1]), settings.tsaa.historyWeight);
    EXPECT_EQ(std::bit_cast<float>(words[2]), settings.tsaa.varianceGamma);
    EXPECT_EQ(std::bit_cast<float>(words[3]), settings.tsaa.sharpen);
    EXPECT_EQ(words[4], static_cast<uint32_t>(settings.tsaa.debug));
    EXPECT_EQ(words[5], 1u);
    for (const uint32_t statistics : {0u, 1u, 2u, 256u, UINT32_MAX}) {
        auto changed = encoded;
        std::memcpy(changed.bytes.data() + offset + 5 * sizeof(uint32_t), &statistics, sizeof(statistics));
        EXPECT_EQ(feature->Validate(changed).has_value(), statistics > 1);
    }
    for (const auto &[word, value] :
         {std::pair{0u, static_cast<uint32_t>(SceneTsaaMode::END)}, std::pair{4u, static_cast<uint32_t>(SceneTsaaDebug::END)},
          std::pair{0u, UINT32_MAX}, std::pair{4u, UINT32_MAX}, std::pair{1u, std::bit_cast<uint32_t>(1.f)},
          std::pair{2u, std::bit_cast<uint32_t>(0.f)}, std::pair{3u, std::bit_cast<uint32_t>(2.f)}}) {
        auto changed = encoded;
        std::memcpy(changed.bytes.data() + offset + word * sizeof(uint32_t), &value, sizeof(value));
        EXPECT_TRUE(feature->Validate(changed)) << "wire word=" << word << " value=" << value;
    }
    settings.tsaa.statistics = false;
    auto disabled            = SceneViewInput(name, {0, 1}, settings);
    std::memcpy(&words[5], disabled.bytes.data() + offset + 5 * sizeof(uint32_t), sizeof(uint32_t));
    EXPECT_EQ(words[5], 0u);
    EXPECT_FALSE(feature->Validate(disabled));
}

TEST(SceneViewSettingsTest, RejectsMalformedAndNonFiniteDisplayInputs)
{
    const Name name("scene");
    auto       feature = CreateSceneRenderFeature(name);
    auto       input   = SceneViewInput(name, {0, 1}, {1, 0});
    EXPECT_FALSE(feature->Validate(input));
    for (float exposure : {-17.f, 17.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
        EXPECT_TRUE(feature->Validate(SceneViewInput(name, {0, 1}, {1, exposure})));
    EXPECT_TRUE(feature->Validate(SceneViewInput(name, {0, 1}, {2, 0})));
    input.bytes.pop_back();
    EXPECT_TRUE(feature->Validate(input));
    input = SceneViewInput(name, {0, 1}, {});
    input.outputs.clear();
    EXPECT_TRUE(feature->Validate(input));
}

TEST(SceneViewSettingsTest, PhysicalExposureCalibratesLuxAndPreservesLegacyStops)
{
    SceneViewSettings settings{1, 15.f, 1.f, RenderExposureMode::EV100};
    const auto        feature = CreateSceneRenderFeature(Name("scene"));
    EXPECT_FLOAT_EQ(settings.lensTransmittance, 0.65f);
    EXPECT_EQ(settings.toneMap, RenderToneMapMode::REINHARD);
    EXPECT_FALSE(feature->Validate(SceneViewInput(Name("scene"), {0, 1}, settings)));
    const float gain          = std::exp2(SceneExposureLog2(settings));
    const float grayLuminance = 120000.f * .18f / 3.14159265f;
    EXPECT_NEAR(grayLuminance / PHYSICAL_LUMINANCE_SCALE * gain, .17485285f, .000001f);
    settings.lensTransmittance = 0.78f;
    EXPECT_NEAR(std::exp2(SceneExposureLog2(settings)) / gain, 1.2f, .000002f);
    settings.lensTransmittance = 0.65f;
    settings.exposure += 1;
    EXPECT_NEAR(std::exp2(SceneExposureLog2(settings)), gain * .5f, .000001f);
    settings.exposure = 32;
    EXPECT_FALSE(ValidateSceneExposure(settings));
    settings.hdr = 0;
    EXPECT_TRUE(ValidateSceneExposure(settings));
    settings.hdr          = 1;
    settings.exposureMode = RenderExposureMode::RELATIVE_STOPS;
    settings.exposure     = 1;
    for (const float lens : {0.01f, 0.65f, 0.78f, 1.f}) {
        settings.lensTransmittance = lens;
        EXPECT_FLOAT_EQ(std::exp2(SceneExposureLog2(settings)), 2.f);
    }
    for (auto value : {static_cast<uint32_t>(RenderExposureMode::END), UINT32_MAX}) {
        settings.exposureMode = static_cast<RenderExposureMode>(value);
        EXPECT_TRUE(feature->Validate(SceneViewInput(Name("scene"), {0, 1}, settings)));
    }
}

TEST(SceneViewSettingsTest, LensTransmittanceAndToneMapRejectUnsupportedDisplayInputs)
{
    const Name        name("scene");
    const auto        feature = CreateSceneRenderFeature(name);
    SceneViewSettings settings{.hdr = 1};
    for (const float lens : {0.01f, 1.f}) {
        settings.lensTransmittance = lens;
        EXPECT_FALSE(feature->Validate(SceneViewInput(name, {0, 1}, settings)));
    }
    for (const float lens : {0.f, 0.009f, 1.01f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        settings.lensTransmittance = lens;
        EXPECT_TRUE(feature->Validate(SceneViewInput(name, {0, 1}, settings)));
    }
    settings.lensTransmittance = 0.65f;
    for (const auto mode : {RenderToneMapMode::END, static_cast<RenderToneMapMode>(UINT32_MAX)}) {
        settings.toneMap = mode;
        EXPECT_TRUE(feature->Validate(SceneViewInput(name, {0, 1}, settings)));
    }
    for (const auto mode : {RenderToneMapMode::ACES_FITTED, RenderToneMapMode::FILMIC_CALIBRATED}) {
        settings.toneMap = mode;
        settings.hdr     = 1;
        EXPECT_FALSE(feature->Validate(SceneViewInput(name, {0, 1}, settings)));
        settings.hdr = 0;
        EXPECT_TRUE(feature->Validate(SceneViewInput(name, {0, 1}, settings)));
    }
    settings.toneMap = RenderToneMapMode::REINHARD;
    EXPECT_FALSE(feature->Validate(SceneViewInput(name, {0, 1}, settings)));
}

TEST(SceneViewSettingsTest, ReferenceMediumFlagAcceptsOnlyBooleanValues)
{
    const Name        name("scene");
    const auto        feature = CreateSceneRenderFeature(name);
    SceneViewSettings settings;
    EXPECT_EQ(settings.referenceMedium, 0u);
    for (uint32_t reference : {0u, 1u, 2u, UINT32_MAX}) {
        settings.referenceMedium = reference;
        EXPECT_EQ(feature->Validate(SceneViewInput(name, {0, 1}, settings)).has_value(), reference > 1);
    }
}

TEST(SceneViewSettingsTest, EnvironmentLightingFlagAcceptsOnlyBooleanValues)
{
    const Name        name("scene");
    const auto        feature = CreateSceneRenderFeature(name);
    SceneViewSettings settings;
    EXPECT_EQ(settings.environmentEnabled, 1u);
    for (uint32_t enabled : {0u, 1u, 2u, UINT32_MAX}) {
        settings.environmentEnabled = enabled;
        EXPECT_EQ(feature->Validate(SceneViewInput(name, {0, 1}, settings)).has_value(), enabled > 1);
    }
}

TEST(SceneViewSettingsTest, AtmosphereMultipleScatteringFlagAcceptsOnlyBooleanValues)
{
    const Name        name("scene");
    const auto        feature = CreateSceneRenderFeature(name);
    SceneViewSettings settings;
    EXPECT_EQ(settings.atmosphereMultipleScattering, 1u);
    for (uint32_t enabled : {0u, 1u, 2u, UINT32_MAX}) {
        settings.atmosphereMultipleScattering = enabled;
        EXPECT_EQ(feature->Validate(SceneViewInput(name, {0, 1}, settings)).has_value(), enabled > 1);
    }
}

TEST(SceneViewSettingsTest, MediumLightingValidatesCloudFlagAndEveryAlbedoChannel)
{
    const Name        name("scene");
    const auto        feature = CreateSceneRenderFeature(name);
    SceneViewSettings settings;
    SceneHeightFog    medium;
    EXPECT_EQ(settings.cloudMultipleScattering, 1u);
    EXPECT_TRUE(medium.volume.cloudMultipleScattering);
    for (uint32_t channel = 0; channel < 3; ++channel) {
        EXPECT_FLOAT_EQ(settings.groundAlbedo[channel], 0.f);
        EXPECT_FLOAT_EQ(medium.volume.groundAlbedo[channel], 0.f);
    }
    for (uint32_t enabled : {0u, 1u, 2u, UINT32_MAX}) {
        settings.cloudMultipleScattering = enabled;
        EXPECT_EQ(feature->Validate(SceneViewInput(name, {0, 1}, settings)).has_value(), enabled > 1);
    }
    for (const bool enabled : {false, true}) {
        medium.volume.cloudMultipleScattering = enabled;
        EXPECT_FALSE(ValidateSceneHeightFog(medium));
    }
    settings.cloudMultipleScattering = 1;
    for (uint32_t channel = 0; channel < 3; ++channel) {
        for (float value : {0.f, 0.5f, 1.f, -0.01f, 1.01f, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                            std::numeric_limits<float>::quiet_NaN()}) {
            settings.groundAlbedo[channel] = medium.volume.groundAlbedo[channel] = value;
            const bool invalid                                                   = !std::isfinite(value) || value < 0.f || value > 1.f;
            EXPECT_EQ(feature->Validate(SceneViewInput(name, {0, 1}, settings)).has_value(), invalid);
            EXPECT_EQ(ValidateSceneHeightFog(medium).has_value(), invalid);
        }
        settings.groundAlbedo[channel] = medium.volume.groundAlbedo[channel] = 0.f;
    }
}

TEST(SceneViewSettingsTest, MediumLightingPackingRetainsSixteenVectorsAndLightValues)
{
    SceneHeightFog medium;
    medium.volume.cloudMultipleScattering = true;
    medium.volume.groundAlbedo            = {0.1f, 0.25f, 0.75f};
    medium.volume.cloudOffset             = {3.f, 4.f};
    medium.volume.ambient                 = 0.2f;
    medium.volume.sunDirection            = {1.f, 0.f, 0.f};
    medium.volume.sunRadiance             = {2.f, 3.f, 4.f};
    medium.volume.moonDirection           = {0.f, 0.f, -1.f};
    const auto packed                     = PackSceneMedium(medium);
    EXPECT_EQ(packed.size(), 16u);
    EXPECT_FLOAT_EQ(packed[6].x, 3.f);
    EXPECT_FLOAT_EQ(packed[6].y, 4.f);
    EXPECT_FLOAT_EQ(packed[6].z, 0.2f);
    EXPECT_FLOAT_EQ(packed[6].w, 1.f);
    for (uint32_t channel = 0; channel < 3; ++channel) {
        EXPECT_FLOAT_EQ(packed[7][channel], medium.volume.sunDirection[channel]);
        EXPECT_FLOAT_EQ(packed[8][channel], medium.volume.sunRadiance[channel]);
        EXPECT_FLOAT_EQ(packed[9][channel], medium.volume.moonDirection[channel]);
        EXPECT_FLOAT_EQ(packed[7 + channel].w, medium.volume.groundAlbedo[channel]);
    }
    EXPECT_FLOAT_EQ(packed[14].w, 0.f);
    EXPECT_FLOAT_EQ(packed[15].x, 0.f);
    medium.volume.cloudMultipleScattering = false;
    EXPECT_FLOAT_EQ(PackSceneMedium(medium)[6].w, 0.f);
}

TEST(SceneViewSettingsTest, MediumPackingSharesDeclarationLengthAndRetainsFogCacheSlots)
{
    EXPECT_EQ(SCENE_MEDIUM_VECTOR_COUNT, 16u);
    EXPECT_EQ(sizeof(shared::SceneEnvironmentParams::medium), sizeof(PackedSceneMedium));
    EXPECT_EQ(sizeof(shared::SceneSkyProbeParams::medium), sizeof(PackedSceneMedium));
    SceneHeightFog medium;
    medium.extinction                          = 0.05f;
    medium.baseHeight                          = 30.f;
    medium.scaleHeight                         = 200.f;
    medium.maxDistance                         = 8000.f;
    medium.color                               = {0.1f, 0.2f, 0.3f};
    medium.directionalExponent                 = 8.f;
    medium.directionalStartDistance            = 250.f;
    medium.volume.cloudColor                   = {0.4f, 0.5f, 0.6f};
    medium.volume.skyRadiance                  = {2.f, 3.f, 4.f};
    medium.volume.atmosphereMultipleScattering = true;
    medium.volume.cachedLighting               = true;
    medium.volume.lightingCacheOrigin          = {20.f, 30.f, 40.f};
    const auto    packed                       = PackSceneMedium(medium);
    const Vector4 expected[]                   = {
        {0.05f, 30.f, 1.f / 200.f, 8000.f}, {0.1f, 0.2f, 0.3f, 8.f}, {0.4f, 0.5f, 0.6f, 250.f}, {2.f, 3.f, 4.f, 1.f}, {1.f, 20.f, 30.f, 40.f}};
    for (uint32_t slot = 0; slot < std::size(expected); ++slot) {
        for (uint32_t channel = 0; channel < 4; ++channel) {
            EXPECT_FLOAT_EQ(packed[11 + slot][channel], expected[slot][channel]);
        }
    }
}

TEST(SceneViewSettingsTest, HighlightsRejectInvalidStyleIdentityAndPayload)
{
    const Name                   name("scene");
    const auto                   feature = CreateSceneRenderFeature(name);
    std::vector<RenderEntityRef> entities{{{0, 1}, {0, 1}}, {{0, 1}, {1, 1}}};
    EXPECT_FALSE(feature->Validate(SceneHighlightInput(name, {0, 1}, entities)));
    EXPECT_FALSE(feature->Validate(SceneHighlightInput(name, {0, 1}, {})));
    SceneHighlightStyle style;
    for (float width : {0.f, 5.f, std::numeric_limits<float>::quiet_NaN()}) {
        style.width = width;
        EXPECT_TRUE(feature->Validate(SceneHighlightInput(name, {0, 1}, entities, style)));
    }
    style            = {};
    style.occluded.w = std::numeric_limits<float>::infinity();
    EXPECT_TRUE(feature->Validate(SceneHighlightInput(name, {0, 1}, entities, style)));
    entities.back() = entities.front();
    EXPECT_TRUE(feature->Validate(SceneHighlightInput(name, {0, 1}, entities)));
    entities.back().entity.generation = 0;
    EXPECT_TRUE(feature->Validate(SceneHighlightInput(name, {0, 1}, entities)));
    auto input = SceneHighlightInput(name, {0, 1}, {});
    input.bytes.pop_back();
    EXPECT_TRUE(feature->Validate(input));
    entities.resize(8193);
    EXPECT_TRUE(feature->Validate(SceneHighlightInput(name, {0, 1}, entities)));
}

namespace {
    class SceneHighlightUniforms : public testing::TestWithParam<ShaderTarget> {};

    template <class T>
    void CheckSelectionUniform(const ShaderReflection &reflection, ShaderUniformSlot<T> slot, const T &value)
    {
        const auto block =
            std::ranges::find_if(reflection.blocks, [&](const auto &item) { return item.set == slot.set && item.binding == slot.binding; });
        ASSERT_NE(block, reflection.blocks.end());
        const auto       &cpu = T::Schema();
        UniformUploadPlan plan;
        std::string       error;
        ASSERT_TRUE(BuildUniformUploadPlan(cpu, *block, 1, plan, error)) << error;
        std::vector<std::byte> encoded;
        const auto             source = std::as_bytes(std::span{&value, 1});
        ASSERT_TRUE(EncodeShaderUniform(plan, source, encoded, error)) << error;
        ASSERT_EQ(encoded.size(), block->size);
        for (const auto &field : cpu.fields) {
            const auto target = std::ranges::find(block->members, field.name, &ShaderBlockMember::name);
            ASSERT_NE(target, block->members.end());
            const bool matrix = field.kind == ShaderTypeKind::MATRIX;
            for (uint32_t row = 0; row < field.rows; ++row) {
                for (uint32_t column = 0; column < field.cols; ++column) {
                    const auto sourceOffset = field.offset + (matrix ? column * field.matrixStride + row * 4 : column * 4);
                    const auto targetOffset = target->offset + (matrix ? (target->matrixLayout == ShaderMatrixLayout::COLUMN_MAJOR
                                                                              ? column * target->matrixStride + row * 4
                                                                              : row * target->matrixStride + column * 4)
                                                                       : column * 4);
                    ASSERT_LE(sourceOffset + sizeof(float), source.size());
                    ASSERT_LE(targetOffset + sizeof(float), encoded.size());
                    float expected = 0, actual = 0;
                    std::memcpy(&expected, source.data() + sourceOffset, sizeof(float));
                    std::memcpy(&actual, encoded.data() + targetOffset, sizeof(float));
                    EXPECT_FLOAT_EQ(actual, expected) << field.name << '[' << row << ',' << column << ']';
                }
            }
        }
    }
} // namespace

TEST_P(SceneHighlightUniforms, TargetArtifactsEncodeTypedMaskBatchAndOutlineData)
{
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    ShaderCompilerSlang compiler;
    Matrix4             projection, world;
    for (uint32_t i = 0; i < 16; ++i) {
        projection.v[i] = float(i + 1);
        world.v[i]      = float(i + 21);
    }
    const shared::SelectionMaskParams    mask{projection};
    const shared::SceneBatchParams       batch{world};
    const shared::SelectionOutlineParams outline{{.1f, .2f, .3f, .4f}, {.5f, .6f, .7f, .8f}, {1280, 720, 3, 0}};
    for (const char *path : {"aurora/pipeline/SelectionMask.slang", "aurora/pipeline/SelectionOutline.slang"}) {
        SCOPED_TRACE(path);
        ShaderReflection program;
        std::string      error;
        for (const bool vertex : {true, false}) {
            ShaderCompileDesc desc;
            ASSERT_TRUE(files.ReadFile(path, desc.source));
            desc.sourcePath = path;
            desc.entry      = vertex ? "VSMain" : "FSMain";
            desc.stage      = vertex ? ShaderStageFlagBit::VS : ShaderStageFlagBit::FS;
            desc.target     = GetParam();
            desc.fileSystem = &files;
            ShaderCompileResult result;
            ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
            ASSERT_TRUE(MergeShaderReflections(result.reflection, program, error)) << error;
        }
        ShaderParameterTable parameters;
        ASSERT_TRUE(BuildShaderParameterTable(program, 1, {}, parameters, error)) << error;
        ShaderParameterHandle handle;
        if (std::string_view(path).ends_with("SelectionMask.slang")) {
            EXPECT_EQ(parameters.Resolve(Name("gSelectionMask.viewProjection"), 1, handle), ShaderParameterLookup::READY);
            EXPECT_EQ(parameters.Resolve(Name("gSceneBatch.world"), shared::SceneBatchBindings::gSceneBatch.set, handle),
                      ShaderParameterLookup::READY);
            CheckSelectionUniform(program, shared::SelectionMaskPassBindings::gSelectionMask, mask);
            CheckSelectionUniform(program, shared::SceneBatchBindings::gSceneBatch, batch);
            PassResourceBindings bindings(shared::GetSelectionMaskPassReflection());
            EXPECT_TRUE(
                std::holds_alternative<FrameOperationComplete>(bindings.UniformData(shared::SelectionMaskPassBindings::gSelectionMask, mask)));
        } else {
            EXPECT_EQ(parameters.Resolve(Name("gSelectionOutline.visible"), 1, handle), ShaderParameterLookup::READY);
            EXPECT_EQ(parameters.Resolve(Name("gSelectionOutline.occluded"), 1, handle), ShaderParameterLookup::READY);
            EXPECT_EQ(parameters.Resolve(Name("gSelectionOutline.metrics"), 1, handle), ShaderParameterLookup::READY);
            CheckSelectionUniform(program, shared::SelectionOutlinePassBindings::gSelectionOutline, outline);
            PassResourceBindings bindings(shared::GetSelectionOutlinePassReflection());
            EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(
                bindings.UniformData(shared::SelectionOutlinePassBindings::gSelectionOutline, outline)));
        }
    }
}

#if defined(_WIN32)
INSTANTIATE_TEST_SUITE_P(ShaderTargets, SceneHighlightUniforms, testing::Values(ShaderTarget::SPIRV, ShaderTarget::MSL, ShaderTarget::DXIL));
#else
INSTANTIATE_TEST_SUITE_P(ShaderTargets, SceneHighlightUniforms, testing::Values(ShaderTarget::SPIRV, ShaderTarget::MSL));
#endif

TEST(SceneViewSettingsTest, ScenePolicyRequestsOnlyRegisteredChoices)
{
    ShaderVariantSchema schema;
    schema.sources   = {{Name("pipeline"), 0, 34}};
    schema.totalBits = 34;
    schema.entries   = {
        {Name("SHADOWS"), Name("pipeline"), 0, 1, 0}, {Name("IBL"), Name("pipeline"), 1, 1, 0}, {Name("CUSTOM"), Name("pipeline"), 2, 32, 17}};
    for (auto &entry : schema.entries)
        entry.domain = ShaderVariantDomain::PIPELINE;
    ASSERT_TRUE(schema.Validate());
    const auto requests = ScenePipelineRequests(schema);
    ASSERT_EQ(requests.size(), 4u);
    for (const auto &request : requests) {
        ShaderVariantSelection selection;
        std::string            error;
        ASSERT_TRUE(ResolveShaderVariant(schema, {}, &request, nullptr, selection, error)) << error;
        const auto custom = std::ranges::find(selection.identity, "CUSTOM", &ShaderVariantValue::name);
        ASSERT_NE(custom, selection.identity.end());
        EXPECT_EQ(custom->value, 17u);
    }
    schema.entries.erase(schema.entries.begin(), schema.entries.begin() + 2);
    EXPECT_EQ(ScenePipelineRequests(schema).size(), 1u);
}

TEST(SceneViewSettingsTest, ScenePassAdvertisesStageSupport)
{
    EXPECT_TRUE(CreateSceneRenderFeature(Name("scene"))->SupportsSceneExtensions());
}

namespace {
    class SceneStageContext final : public FrameGraphBuildContext, public FrameFeaturePrepareContext {
    public:
        SceneStageContext()
        {
            frame           = std::make_shared<PreparedFrame>();
            inputs.prepared = frame;
            target.output   = {{0, 1}, 1, {32, 24}, PixelFormat::RGBA8_UNORM};
            target.color    = {1, 0};
        }
        RendererInfo GetRendererInfo() const override
        {
            return {API::VULKAN, 1};
        }
        const FrameBuildInputs &GetInputs() const override
        {
            return inputs;
        }
        std::optional<FrameRenderTarget> GetOutput(ViewportId id) const override
        {
            return id == target.output.viewport ? std::optional{target} : std::nullopt;
        }
        std::optional<GraphImageHandle> ResolveViewOutput(ViewOutputRef) const override
        {
            return {};
        }
        std::optional<GraphImageHandle> ResolveImage(const RenderResourceKey &) const override
        {
            return {};
        }
        std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &program) override
        {
            if (program.fragment)
                shaderRequests.push_back(program.fragment->identity.sourcePath);
            return Unsupported();
        }
        std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &) override
        {
            return Unsupported();
        }
        std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte>, BufferUsageFlags, uint64_t = 0) override
        {
            return Unsupported();
        }
        std::variant<FrameError, RasterUniformBinding> WriteUniform(uint32_t, uint32_t, std::span<const std::byte>, ShaderResourceType) override
        {
            return Unsupported();
        }
        std::variant<FrameError, std::vector<ResolvedRasterDraw>> ResolveDraws(Name, Rect2D, PreparedDrawList, const ShaderVariant *pipeline) override
        {
            pipelineValues = pipeline ? *pipeline : ShaderVariant{};
            return std::vector<ResolvedRasterDraw>{};
        }
        std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &) override
        {
            return Unsupported();
        }
        std::variant<FrameError, GraphImageHandle> CreateImage(const Image::Descriptor &desc) override
        {
            images.push_back(desc);
            return GraphImageHandle{1, static_cast<uint32_t>(images.size())};
        }
        FrameOperationResult Copy(BufferCopyPass) override
        {
            return Unsupported();
        }
        FrameOperationResult Copy(BufferImageCopyPass) override
        {
            return Unsupported();
        }
        FrameOperationResult Custom(FrameCustomPass) override
        {
            return Unsupported();
        }
        FrameOperationResult ClearImage(ClearImagePass pass) override
        {
            clears.push_back(std::move(pass));
            return FrameOperationComplete{};
        }
        FrameOperationResult Export(GraphBufferExport) override
        {
            return Unsupported();
        }
        FrameOperationResult Export(GraphImageHandle image) override
        {
            if (image != target.color)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT};
            target.exportRequested = true;
            return FrameOperationComplete{};
        }
        FrameOperationResult Raster(FrameRasterPass pass) override
        {
            passes.push_back(std::move(pass));
            return FrameOperationComplete{};
        }
        FrameOperationResult Compute(FrameComputePass) override
        {
            return Unsupported();
        }
        static FrameError Unsupported()
        {
            return {FrameErrorCode::UNSUPPORTED, "Unexpected stage test operation"};
        }
        std::shared_ptr<PreparedFrame> frame;
        FrameBuildInputs               inputs;
        FrameRenderTarget              target;
        std::vector<Image::Descriptor> images;
        std::vector<FrameRasterPass>   passes;
        std::vector<ClearImagePass>    clears;
        std::vector<std::string>       shaderRequests;
        ShaderVariant                  pipelineValues;
    };
    class SceneExtensionCapture final : public ISceneRenderExtension {
    public:
        bool RequiresSampledDepth() const override
        {
            return sampled;
        }
        std::variant<RendererError, std::optional<SceneHeightFog>> DescribeMedium(const FrameExtensionPayload &) const override
        {
            return provided;
        }
        Name GetName() const override
        {
            return Name("capture");
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &) const override
        {
            return {};
        }
        FrameOperationResult
        Build(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &payload) override
        {
            ++calls;
            color    = stage.color;
            depth    = stage.depth;
            bytes    = payload.bytes;
            received = stage.medium;
            lighting = stage.mediumLighting;
            if (fail)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Stage rejected"};
            FrameRasterPass pass;
            pass.color = color;
            pass.load  = clearColor ? LoadOp::CLEAR : LoadOp::LOAD;
            pass.depth = RasterDepthAttachment{depth, LoadOp::LOAD, StoreOp::STORE, 1.f};
            return context.Raster(std::move(pass));
        }
        bool                          fail    = false;
        bool                          sampled = false;
        std::optional<SceneHeightFog> provided, received;
        bool                          clearColor = false;
        uint32_t                      calls      = 0;
        GraphImageHandle              color, depth;
        SceneMediumLightingResources  lighting;
        std::vector<uint8_t>          bytes;
    };
} // namespace

TEST(SceneViewSettingsTest, GiPreparesOnlyTheRequestedShaderFamily)
{
    struct CompilerScope {
        test::TestShaderCompiler compiler;
        IShaderCompiler         *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    for (const auto method : {SceneGiMethod::PROBES, SceneGiMethod::VCT, SceneGiMethod::VCT_PROBES}) {
        SceneStageContext context;
        SceneViewSettings settings;
        settings.gi.method        = method;
        const auto feature        = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
        context.frame->extensions = {SceneViewInput(Name("scene"), {0, 1}, settings)};
        EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->Prepare(context)));
        EXPECT_TRUE(context.shaderRequests.empty());
        settings.gi.enabled       = 1;
        context.frame->extensions = {SceneViewInput(Name("scene"), {0, 1}, settings)};
        const auto result         = feature->Prepare(context);
        ASSERT_TRUE(std::holds_alternative<FrameError>(result));
        EXPECT_EQ(std::get<FrameError>(result).message, SceneStageContext::Unsupported().message);
        ASSERT_EQ(context.shaderRequests.size(), 1u);
        EXPECT_EQ(context.shaderRequests.front(), method == SceneGiMethod::VCT ? "aurora/pipeline/SceneVct.slang" : "aurora/pipeline/SceneGi.slang");
    }
}

TEST(SceneViewSettingsTest, InvalidEnvironmentBudgetsFailBeforeGraphPreparation)
{
    SceneStageContext context;
    const auto        reject = [&](const char *reason, const SceneEnvironmentQuality &quality) {
        SCOPED_TRACE(reason);
        const auto error = ValidateSceneEnvironmentQuality(quality);
        ASSERT_TRUE(error);
        EXPECT_EQ(error->code, RendererErrorCode::INVALID_ARGUMENT);
        const auto feature  = CreateSceneRenderFeature(Name("scene"), {}, {}, quality);
        const auto prepared = feature->Prepare(context);
        ASSERT_TRUE(std::holds_alternative<FrameError>(prepared));
        EXPECT_EQ(std::get<FrameError>(prepared).code, FrameErrorCode::INVALID_ARGUMENT);
        EXPECT_TRUE(context.images.empty());
        EXPECT_TRUE(context.passes.empty());
    };
    SceneEnvironmentQuality quality;
    EXPECT_FALSE(ValidateSceneEnvironmentQuality(quality));
    quality.transmittanceExtent.width = 0;
    reject("empty lookup", quality);
    quality                   = {};
    quality.brdfExtent.height = SceneEnvironmentQuality::MAX_IMAGE_DIMENSION + 1;
    reject("image budget", quality);
    quality                              = {};
    quality.cloudScatteringExtent.height = 2;
    reject("cloud lookup endpoint rows", quality);
    quality               = {};
    quality.diffuseExtent = {32, 32};
    reject("latitude-longitude aspect", quality);
    quality = {};
    for (const uint32_t mips : {1u, 7u, UINT32_MAX}) {
        quality.specularMipLevels = mips;
        reject("roughness endpoints and hemisphere texels", quality);
    }
    quality             = {};
    quality.brdfSamples = 0;
    reject("empty integration", quality);
    quality                      = {};
    quality.transmittanceSamples = SceneEnvironmentQuality::MAX_INTEGRATION_SAMPLES + 1;
    reject("integration budget", quality);
    quality                    = {};
    quality.lookupCacheEntries = 0;
    reject("empty cache", quality);
    quality                  = {};
    quality.brdfCacheEntries = SceneEnvironmentQuality::MAX_CACHE_ENTRIES + 1;
    reject("cache budget", quality);
    quality = {};
    for (const uint32_t divisor : {0u, SceneEnvironmentQuality::MAX_RESOLUTION_DIVISOR + 1}) {
        quality.medium.resolutionDivisor = divisor;
        reject("integration resolution", quality);
    }
    quality                                    = {};
    quality.medium.continuityRelativeTolerance = 0.f;
    reject("zero reconstruction tolerance", quality);
    quality                               = {};
    quality.medium.depthRelativeTolerance = std::numeric_limits<float>::quiet_NaN();
    reject("non-finite reconstruction tolerance", quality);
    quality                              = {};
    quality.medium.opticalDepthTolerance = 1.01f;
    reject("unbounded optical tolerance", quality);
}

TEST(SceneViewSettingsTest, StageConsumesOnlyItsOutputPayloadAndSharesOpaqueAttachments)
{
    SceneStageContext context;
    auto              feature   = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
    auto              extension = std::make_shared<SceneExtensionCapture>();
    context.inputs.sceneExtensions.push_back({Name("scene"), extension});
    context.frame->extensions.push_back({Name("capture"), {1}, {{8, 1}}, {}});
    context.frame->extensions.push_back({Name("capture"), {2}, {{0, 1}}, {}});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->Prepare(context)));
    PreparedViewData view;
    view.view.output = {0, 1};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildView(context, view)));
    ASSERT_EQ(context.clears.size(), 4u);
    ASSERT_EQ(context.passes.size(), 2u);
    ASSERT_TRUE(context.passes.front().depth);
    EXPECT_TRUE(context.target.exportRequested);
    EXPECT_EQ(extension->calls, 1u);
    EXPECT_EQ(extension->bytes, std::vector<uint8_t>{2});
    EXPECT_EQ(extension->color, context.passes.front().color);
    EXPECT_EQ(extension->depth, context.passes.front().depth->image);
    EXPECT_EQ(extension->lighting.transmittance, context.clears[0].image);
    EXPECT_EQ(extension->lighting.cloudOpticalDepth, context.clears[2].image);
    EXPECT_EQ(extension->lighting.atmosphereIncident, context.clears[1].image);
    EXPECT_EQ(extension->lighting.cloudScattering, context.clears[3].image);
    ASSERT_EQ(context.images.size(), 5u);
    EXPECT_EQ(context.images.front().format, PixelFormat::RGBA16_SFLOAT);
    EXPECT_EQ(context.images.front().extent.width, 1u);
    EXPECT_EQ(context.images.front().extent.height, 1u);
    for (float value : context.clears[0].color.color.float32)
        EXPECT_FLOAT_EQ(value, 0.f);
    EXPECT_EQ(context.images[1].format, PixelFormat::RGBA16_SFLOAT);
    EXPECT_EQ(context.images[1].extent.width, 1u);
    EXPECT_EQ(context.images[1].extent.height, 1u);
    for (float value : context.clears[1].color.color.float32)
        EXPECT_FLOAT_EQ(value, 0.f);
    EXPECT_EQ(context.images[2].format, PixelFormat::RGBA16_SFLOAT);
    EXPECT_EQ(context.images[2].extent.width, 1u);
    EXPECT_EQ(context.images[2].extent.height, 1u);
    for (size_t i = 0; i < 4; ++i)
        EXPECT_FLOAT_EQ(context.clears[2].color.color.float32[i], i % 2 ? -1.f : 0.f);
    EXPECT_EQ(context.images[3].format, PixelFormat::RGBA16_SFLOAT);
    EXPECT_EQ(context.images[3].extent.width, 1u);
    EXPECT_EQ(context.images[3].extent.height, 1u);
    for (float value : context.clears[3].color.color.float32)
        EXPECT_FLOAT_EQ(value, 0.f);
    EXPECT_EQ(context.passes.back().load, LoadOp::LOAD);
    EXPECT_EQ(context.passes.back().depth->load, LoadOp::LOAD);
    extension->clearColor = true;
    context.passes.clear();
    context.clears.clear();
    EXPECT_TRUE(std::holds_alternative<FrameError>(feature->BuildView(context, view)));
    EXPECT_EQ(context.clears.size(), 4u);
    EXPECT_EQ(context.passes.size(), 1u);
    extension->clearColor = false;
    extension->fail       = true;
    context.passes.clear();
    context.clears.clear();
    EXPECT_TRUE(std::holds_alternative<FrameError>(feature->BuildView(context, view)));
    EXPECT_EQ(context.clears.size(), 4u);
    EXPECT_EQ(context.passes.size(), 1u);
}

TEST(SceneViewSettingsTest, MediumIsPerOutputAndSampledDepthIsExplicit)
{
    SceneStageContext context;
    auto              feature   = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
    auto              extension = std::make_shared<SceneExtensionCapture>();
    context.inputs.sceneExtensions.push_back({Name("scene"), extension});
    context.frame->extensions.push_back({Name("capture"), {}, {{0, 1}}, {}});
    PreparedViewData view;
    view.view.output = {0, 1};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->Prepare(context)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildView(context, view)));
    ASSERT_EQ(context.images.size(), 5u);
    EXPECT_FALSE(context.images.back().usage & ImageUsageFlagBit::SAMPLED);
    EXPECT_FALSE(extension->received);
    const auto firstLighting                        = extension->lighting;
    extension->sampled                              = true;
    extension->provided                             = SceneHeightFog{};
    extension->provided->extinction                 = 0.25f;
    extension->provided->volume.lightingCacheOrigin = {999.f, 999.f, 999.f};
    view.view.view                                  = RenderIdentityMatrix();
    view.view.view.v[12]                            = -120.f;
    view.view.view.v[13]                            = -35.f;
    view.view.view.v[14]                            = 80.f;
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildView(context, view)));
    EXPECT_TRUE(context.images.back().usage & ImageUsageFlagBit::SAMPLED);
    ASSERT_TRUE(extension->received);
    EXPECT_FLOAT_EQ(extension->received->extinction, 0.25f);
    EXPECT_FALSE(extension->received->volume.cachedLighting);
    EXPECT_FALSE(extension->received->volume.atmosphereMultipleScattering);
    EXPECT_NE(extension->lighting.transmittance, firstLighting.transmittance);
    EXPECT_NE(extension->lighting.cloudOpticalDepth, firstLighting.cloudOpticalDepth);
    EXPECT_NE(extension->lighting.atmosphereIncident, firstLighting.atmosphereIncident);
    EXPECT_NE(extension->lighting.cloudScattering, firstLighting.cloudScattering);
    const auto cache = PackSceneMedium(*extension->received)[15];
    EXPECT_FLOAT_EQ(cache.x, 0.f);
    EXPECT_FLOAT_EQ(cache.y, 120.f);
    EXPECT_FLOAT_EQ(cache.z, 35.f);
    EXPECT_FLOAT_EQ(cache.w, -80.f);
    context.frame->extensions.push_back({Name("capture"), {}, {{8, 1}}, {}});
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildView(context, view)));
    context.frame->extensions.back().outputs = {{0, 1}};
    EXPECT_TRUE(std::holds_alternative<FrameError>(feature->BuildView(context, view)));
    context.frame->extensions.pop_back();
    extension->provided->extinction = -1.f;
    EXPECT_TRUE(std::holds_alternative<FrameError>(feature->BuildView(context, view)));
}

TEST(SceneViewSettingsTest, EnvironmentLightingFlagControlsAuthoredIblVariant)
{
    SceneStageContext      context;
    const auto             feature = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
    SceneEnvironmentInputs images;
    images[0] = RenderResourceKey{Uuid::CreateWithSeed(603), 1, 1, 1};
    SceneViewSettings settings;
    PreparedViewData  view;
    view.view.output = {0, 1};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->Prepare(context)));
    for (uint32_t enabled : {1u, 0u, 1u}) {
        settings.environmentEnabled = enabled;
        context.frame->extensions   = {SceneViewInput(Name("scene"), {0, 1}, settings, images)};
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildView(context, view)));
        const auto ibl = std::ranges::find(context.pipelineValues.entries, Name("IBL"), &ShaderVariantEntry::key);
        EXPECT_EQ(ibl == context.pipelineValues.entries.end() ? 0u : ibl->value, enabled);
    }
}

TEST(SceneViewSettingsTest, ViewMediumLightingOverridesProviderWithoutMutatingIt)
{
    SceneStageContext context;
    const auto        feature   = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
    const auto        extension = std::make_shared<SceneExtensionCapture>();
    extension->provided         = SceneHeightFog{};
    context.inputs.sceneExtensions.push_back({Name("scene"), extension});
    context.frame->extensions.push_back({Name("capture"), {}, {{0, 1}}, {}});
    SceneViewSettings settings;
    settings.atmosphereMultipleScattering = 0;
    settings.cloudMultipleScattering      = 0;
    settings.groundAlbedo                 = {0.1f, 0.2f, 0.3f};
    context.frame->extensions.push_back(SceneViewInput(Name("scene"), {0, 1}, settings));
    PreparedViewData view;
    view.view.output = {0, 1};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->Prepare(context)));
    for (uint32_t reference : {0u, 1u}) {
        settings.referenceMedium         = reference;
        context.frame->extensions.back() = SceneViewInput(Name("scene"), {0, 1}, settings);
        ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(feature->BuildView(context, view)));
        ASSERT_TRUE(extension->received);
        EXPECT_FALSE(extension->received->volume.atmosphereMultipleScattering);
        EXPECT_FALSE(extension->received->volume.cloudMultipleScattering);
        EXPECT_TRUE(extension->provided->volume.cloudMultipleScattering);
        for (uint32_t channel = 0; channel < 3; ++channel) {
            EXPECT_FLOAT_EQ(extension->received->volume.groundAlbedo[channel], settings.groundAlbedo[channel]);
            EXPECT_FLOAT_EQ(extension->provided->volume.groundAlbedo[channel], 0.f);
        }
    }
}

TEST(SceneViewSettingsTest, SceneBloomSettingsValidationAndWireEncoding)
{
    const Name        name("scene");
    const auto        feature = CreateSceneRenderFeature(name);
    SceneViewSettings first{.hdr = 1}, second{.hdr = 1};
    first.bloom  = {.enabled         = true,
                    .threshold       = 1.25f,
                    .softKnee        = 0.6f,
                    .intensity       = 0.75f,
                    .scatter         = 0.72f,
                    .clamp           = 24.f,
                    .anamorphicRatio = 0.45f,
                    .anamorphicTint  = {1.0f, 0.88f, 0.72f}};
    second.bloom = first.bloom;

    // Public struct bool padding must not alter deterministic wire bytes.
    const size_t padding    = offsetof(SceneBloomSettings, enabled) + sizeof(bool);
    const size_t nextField  = offsetof(SceneBloomSettings, threshold);
    const auto   firstBytes = std::as_writable_bytes(std::span{&first.bloom, 1});
    const auto   secBytes   = std::as_writable_bytes(std::span{&second.bloom, 1});
    std::fill(firstBytes.begin() + padding, firstBytes.begin() + nextField, std::byte{0xA5});
    std::fill(secBytes.begin() + padding, secBytes.begin() + nextField, std::byte{0x5A});
    EXPECT_EQ(SceneViewInput(name, {0, 1}, first).bytes, SceneViewInput(name, {0, 1}, second).bytes);
    EXPECT_FALSE(feature->Validate(SceneViewInput(name, {0, 1}, first)));

    // Bloom requires HDR when enabled.
    SceneViewSettings ldrBloom = first;
    ldrBloom.hdr               = 0;
    EXPECT_TRUE(feature->Validate(SceneViewInput(name, {0, 1}, ldrBloom)));

    // Disabled bloom is allowed on LDR.
    ldrBloom.bloom.enabled = false;
    EXPECT_FALSE(feature->Validate(SceneViewInput(name, {0, 1}, ldrBloom)));

    // Reject out-of-range and non-finite bloom fields.
    SceneBloomSettings invalid;
    EXPECT_FALSE(invalid.SetThreshold(-0.1f));
    EXPECT_FALSE(invalid.SetThreshold(65.f));
    EXPECT_FALSE(invalid.SetThreshold(std::numeric_limits<float>::quiet_NaN()));
    EXPECT_FALSE(invalid.SetSoftKnee(-0.1f));
    EXPECT_FALSE(invalid.SetSoftKnee(1.1f));
    EXPECT_FALSE(invalid.SetIntensity(-0.1f));
    EXPECT_FALSE(invalid.SetIntensity(9.f));
    EXPECT_FALSE(invalid.SetScatter(0.01f));
    EXPECT_FALSE(invalid.SetScatter(0.99f));
    EXPECT_FALSE(invalid.SetClamp(-1.f));
    EXPECT_FALSE(invalid.SetClamp(2048.f));
    EXPECT_FALSE(invalid.SetAnamorphicRatio(-0.1f));
    EXPECT_FALSE(invalid.SetAnamorphicRatio(1.1f));
    EXPECT_FALSE(invalid.SetAnamorphicTint({-0.1f, 1.f, 1.f}));
    EXPECT_FALSE(invalid.SetAnamorphicTint({1.f, 5.f, 1.f}));
    EXPECT_FALSE(ValidateSceneBloom(invalid));

    // Malformed wire bloomEnabled (> 1) must be rejected.
    const auto encoded = SceneViewInput(name, {0, 1}, first);
    // 10 bloom words immediately precede the 6 TSAA words + 3 environment resource indices.
    constexpr size_t bloomOffsetWords = 10 + 6 + 3;
    ASSERT_GE(encoded.bytes.size(), bloomOffsetWords * sizeof(uint32_t));
    const size_t bloomOffset = encoded.bytes.size() - bloomOffsetWords * sizeof(uint32_t);
    for (const uint32_t flag : {0u, 1u, 2u, 99u, UINT32_MAX}) {
        auto mutated = encoded;
        std::memcpy(mutated.bytes.data() + bloomOffset, &flag, sizeof(flag));
        EXPECT_EQ(feature->Validate(mutated).has_value(), flag > 1);
    }
}

TEST(SceneViewSettingsTest, SceneBloomPreparesShadersOnlyWhenEnabled)
{
    struct CompilerScope {
        test::TestShaderCompiler compiler;
        IShaderCompiler         *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;

    // With bloom disabled, Prepare compiles ToneMap first and never requests Bloom.slang.
    {
        SceneStageContext context;
        SceneViewSettings settings{.hdr = 1};
        const auto        feature = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
        context.frame->extensions = {SceneViewInput(Name("scene"), {0, 1}, settings)};
        const auto result         = feature->Prepare(context);
        ASSERT_TRUE(std::holds_alternative<FrameError>(result));
        EXPECT_EQ(std::get<FrameError>(result).message, SceneStageContext::Unsupported().message);
        ASSERT_EQ(context.shaderRequests.size(), 1u);
        EXPECT_EQ(context.shaderRequests.front(), "aurora/pipeline/ToneMap.slang");
    }

    // With bloom enabled and intensity > 0, Prepare immediately requests Bloom.slang.
    {
        SceneStageContext context;
        SceneViewSettings settings{.hdr = 1};
        settings.bloom.enabled         = true;
        settings.bloom.intensity       = 0.65f;
        settings.bloom.anamorphicRatio = 0.5f;
        const auto feature             = CreateSceneRenderFeature(Name("scene"), TestShaderSources());
        context.frame->extensions      = {SceneViewInput(Name("scene"), {0, 1}, settings)};
        const auto result              = feature->Prepare(context);
        ASSERT_TRUE(std::holds_alternative<FrameError>(result));
        EXPECT_EQ(std::get<FrameError>(result).message, SceneStageContext::Unsupported().message);
        ASSERT_EQ(context.shaderRequests.size(), 1u);
        EXPECT_EQ(context.shaderRequests.front(), "aurora/pipeline/Bloom.slang");
    }
}

TEST(SceneViewSettingsTest, TransparentAndBloomPassBindingsDoNotCollideWithInvariantSets)
{
    std::set<std::pair<uint32_t, uint32_t>> occupied;
    const ShaderReflection                 *invariantPasses[]{
        &shared::GetGlobalBlockReflection(),
        &shared::GetTransparentPassReflection(),
        &shared::GetSceneLightingPassReflection(),
        &shared::GetSceneEnvironmentPassReflection(),
        &shared::GetSceneGiPassReflection(),
    };
    for (const auto *schema : invariantPasses) {
        for (const auto &res : schema->resources) {
            EXPECT_LT(res.binding, 32u) << res.name;
            EXPECT_TRUE(occupied.emplace(res.set, res.binding).second)
                << "Duplicate invariant binding (" << res.set << ", " << res.binding << ") for " << res.name;
        }
    }

    // GlobalBlock owns Set 0 (including gPointClampSampler for D32 depth reads); TransparentPass stays strictly in Set 1.
    const auto &globalResources = shared::GetGlobalBlockReflection().resources;
    EXPECT_TRUE(std::ranges::all_of(globalResources, [](const auto &res) { return res.set == 0u; }));
    EXPECT_TRUE(std::ranges::any_of(globalResources, [](const auto &res) { return res.name == "gPointClampSampler"; }));

    const auto &transparentResources = shared::GetTransparentPassReflection().resources;
    EXPECT_TRUE(std::ranges::all_of(transparentResources, [](const auto &res) { return res.set == 1u; }));
    EXPECT_TRUE(std::ranges::any_of(transparentResources, [](const auto &res) { return res.name == "gSceneColor"; }));
    EXPECT_TRUE(std::ranges::any_of(transparentResources, [](const auto &res) { return res.name == "gSceneDepth"; }));
    EXPECT_TRUE(std::ranges::any_of(transparentResources, [](const auto &res) { return res.name == "gSceneColorSampler"; }));

    // BloomPass exposes a single linear sampler; RGBA32F passes use sampler-free .Load() entry points.
    const auto &bloomResources = shared::GetBloomPassReflection().resources;
    EXPECT_TRUE(std::ranges::any_of(bloomResources, [](const auto &res) { return res.name == "gBloomSampler"; }));
    EXPECT_EQ(std::ranges::count_if(bloomResources, [](const auto &res) { return res.type == ShaderResourceType::SAMPLER; }), 1);
}

TEST(SceneViewSettingsTest, TransparentRendererSortsSafelyWithNaNAndNormalizesVulkanInverseVp)
{
    const auto makeDraw = [](uint32_t id, float z) {
        ResolvedRasterDraw d;
        d.subMesh     = id;
        d.world       = RenderIdentityMatrix();
        d.world.v[14] = z;
        return d;
    };
    std::vector<ResolvedRasterDraw> draws{
        makeDraw(1u, -2.f),
        makeDraw(2u, std::numeric_limits<float>::quiet_NaN()),
        makeDraw(3u, -10.f),
        makeDraw(4u, -5.f),
    };
    SceneTransparentRenderer::SortDrawsBackToFront(draws, {0.f, 0.f, 0.f});
    ASSERT_EQ(draws.size(), 4u);
    EXPECT_EQ(draws[0].subMesh, 3u);
    EXPECT_EQ(draws[1].subMesh, 4u);
    EXPECT_EQ(draws[2].subMesh, 1u);
    EXPECT_EQ(draws[3].subMesh, 2u);

    // Vulkan logicalToClip leaves Y unflipped (+1); Metal/DX12 flips Y (-1). Both must reconstruct identical top-of-screen world Y.
    PreparedViewData view;
    view.view.view       = RenderIdentityMatrix();
    view.view.projection = RenderIdentityMatrix();
    view.view.cameraPosition = {0.f, 0.f, 5.f};

    FrameRenderTarget vkTarget;
    vkTarget.output.extent = {1280u, 720u};
    vkTarget.logicalToClip = RenderIdentityMatrix();

    FrameRenderTarget mtlTarget = vkTarget;
    mtlTarget.logicalToClip.v[5] = -1.f;

    shared::TransparentPassParams vkParams{}, mtlParams{};
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
        SceneTransparentRenderer::BuildPassParams(vkTarget, view, API::VULKAN, true, vkParams)));
    ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(
        SceneTransparentRenderer::BuildPassParams(mtlTarget, view, API::METAL, true, mtlParams)));

    // Top-center screen UV (0.5, 0.0) -> top-left UV NDC (0, +1, 0.5, 1) must map to the exact same world position
    // and round-trip back through uvViewProjection identically on Vulkan and Metal.
    const Vector4 topNdc{0.f, 1.f, 0.5f, 1.f};
    const Vector4 vkWorld  = vkParams.invViewProjection * topNdc;
    const Vector4 mtlWorld = mtlParams.invViewProjection * topNdc;
    EXPECT_NEAR(vkWorld.x, mtlWorld.x, 1e-5f);
    EXPECT_NEAR(vkWorld.y, mtlWorld.y, 1e-5f);
    EXPECT_NEAR(vkWorld.z, mtlWorld.z, 1e-5f);
    EXPECT_GT(vkWorld.y, 0.f);
    EXPECT_FLOAT_EQ(vkParams.cameraPosition.w, 1.f);

    const Vector4 vkReproj  = vkParams.uvViewProjection * vkWorld;
    const Vector4 mtlReproj = mtlParams.uvViewProjection * mtlWorld;
    EXPECT_NEAR(vkReproj.x / vkReproj.w, topNdc.x, 1e-5f);
    EXPECT_NEAR(vkReproj.y / vkReproj.w, topNdc.y, 1e-5f);
    EXPECT_NEAR(vkReproj.z / vkReproj.w, topNdc.z, 1e-5f);
    EXPECT_NEAR(mtlReproj.x / mtlReproj.w, topNdc.x, 1e-5f);
    EXPECT_NEAR(mtlReproj.y / mtlReproj.w, topNdc.y, 1e-5f);
    EXPECT_NEAR(mtlReproj.z / mtlReproj.w, topNdc.z, 1e-5f);

    // Reject singular camera matrices and zero-extent targets.
    PreparedViewData singular = view;
    singular.view.projection  = Matrix4{};
    EXPECT_TRUE(std::holds_alternative<FrameError>(
        SceneTransparentRenderer::BuildPassParams(mtlTarget, singular, API::METAL, false, mtlParams)));
    FrameRenderTarget zeroTarget = mtlTarget;
    zeroTarget.output.extent     = {0u, 720u};
    EXPECT_TRUE(std::holds_alternative<FrameError>(
        SceneTransparentRenderer::BuildPassParams(zeroTarget, view, API::METAL, false, mtlParams)));
}
