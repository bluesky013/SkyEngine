#include "SceneBloomRenderer.h"

#include "BloomPass.h"
#include <algorithm>
#include <array>
#include <aurora/pipeline/SceneBloom.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace sky::aurora {
    namespace {
        constexpr uint32_t kMaxBloomMips          = 5u;
        constexpr uint32_t kMaxAnamorphicStreakW  = 384u;

        Image::Descriptor BloomImageDesc(Extent2D extent, PixelFormat format)
        {
            Image::Descriptor desc;
            desc.format = format;
            desc.extent = {extent.width, extent.height, 1u};
            desc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
            return desc;
        }
    } // namespace

    void SceneBloomRenderer::Reset()
    {
        prefilter         = nullptr;
        prefilter32f      = nullptr;
        downsample        = nullptr;
        anamorphicBlur    = nullptr;
        anamorphicCombine = nullptr;
        upsample          = nullptr;
        composite         = nullptr;
        composite32f      = nullptr;
        linearSampler     = nullptr;
        preparedInfo.reset();
    }

    FrameOperationResult SceneBloomRenderer::Prepare(FrameFeaturePrepareContext &context, const ShaderResources &shaders)
    {
        const auto info = context.GetRendererInfo();
        if (preparedInfo && (preparedInfo->backend != info.backend || preparedInfo->deviceEpoch != info.deviceEpoch))
            Reset();
        if (shaders.mode == ShaderResourceMode::DEVELOPMENT && !shaders.sources)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene bloom feature has no shader source provider"};

        constexpr std::array<const char *, 8> kEntries{
            "FSPrefilter", "FSPrefilter32F", "FSDownsample", "FSAnamorphicBlur",
            "FSAnamorphicCombine", "FSUpsample", "FSComposite", "FSComposite32F",
        };
        std::array<ShaderPtr, 8> staged{
            prefilter, prefilter32f, downsample, anamorphicBlur, anamorphicCombine, upsample, composite, composite32f,
        };
        for (size_t i = 0; i < kEntries.size(); ++i) {
            if (staged[i])
                continue;
            const ShaderTechnique technique{{"aurora/pipeline/Bloom.slang", "VSMain"}, {"aurora/pipeline/Bloom.slang", kEntries[i]}};
            const auto            compiled = CompileShaderTechnique(shaders, info.backend, technique);
            if (const auto *error = std::get_if<RendererError>(&compiled))
                return FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
            const auto created = context.CreateShader(std::get<RenderTechniqueData>(compiled));
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            staged[i] = std::get<ShaderPtr>(created);
        }
        // Commit all prepared programs atomically so partial failure never leaves stale epoch shaders.
        prefilter         = std::move(staged[0]);
        prefilter32f      = std::move(staged[1]);
        downsample        = std::move(staged[2]);
        anamorphicBlur    = std::move(staged[3]);
        anamorphicCombine = std::move(staged[4]);
        upsample          = std::move(staged[5]);
        composite         = std::move(staged[6]);
        composite32f      = std::move(staged[7]);
        preparedInfo      = info;
        return FrameOperationComplete{};
    }

    FrameOperationResult SceneBloomRenderer::EnsureSampler(FrameGraphBuildContext &context)
    {
        if (!linearSampler) {
            Sampler::Descriptor desc;
            desc.minFilter    = Filter::LINEAR;
            desc.magFilter    = Filter::LINEAR;
            desc.mipmapMode   = MipFilter::NEAREST;
            desc.addressModeU = WrapMode::CLAMP_TO_EDGE;
            desc.addressModeV = WrapMode::CLAMP_TO_EDGE;
            desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
            const auto created = context.CreateSampler(desc);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            linearSampler = std::get<SamplerPtr>(created);
        }
        return FrameOperationComplete{};
    }

    FrameOperationResult SceneBloomRenderer::RunFullscreen(FrameGraphBuildContext    &context,
                                                           const ShaderPtr           &shader,
                                                           const shared::BloomParams &params,
                                                           GraphImageHandle           source,
                                                           GraphImageHandle           secondary,
                                                           bool                       bindSampler,
                                                           GraphImageHandle           destination,
                                                           Extent2D                   destinationExtent,
                                                           const char                *profileLabel)
    {
        PassResourceBindings bindings(shared::GetBloomPassReflection());
        if (const auto result = bindings.UniformData(shared::BloomPassBindings::gBloom, params); std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = bindings.Image(shared::BloomPassBindings::gBloomSource, source); std::holds_alternative<FrameError>(result))
            return result;
        if (secondary.graph != 0) {
            if (const auto result = bindings.Image(shared::BloomPassBindings::gBloomSecondary, secondary);
                std::holds_alternative<FrameError>(result))
                return result;
        }
        if (bindSampler) {
            if (const auto result = bindings.Sampler(shared::BloomPassBindings::gBloomSampler, linearSampler);
                std::holds_alternative<FrameError>(result))
                return result;
        }

        RasterDraw draw;
        draw.shader              = shader;
        draw.command.vertexCount = 3u;
        draw.scissor.extent      = destinationExtent;
        const PassResourceBindings *groups[]{&bindings};
        if (const auto result = PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<FrameError>(result))
            return result;

        FrameRasterPass pass;
        pass.color        = destination;
        pass.profileLabel = profileLabel;
        pass.draws.push_back(std::move(draw));
        return context.Fullscreen(std::move(pass));
    }

    std::variant<FrameError, GraphImageHandle> SceneBloomRenderer::Apply(FrameGraphBuildContext   &context,
                                                                         GraphImageHandle          hdrColor,
                                                                         Extent2D                  extent,
                                                                         PixelFormat               hdrFormat,
                                                                         const SceneBloomSettings &settings,
                                                                         float                     exposureLog2)
    {
        if (!settings.enabled || settings.intensity <= 0.f || extent.width < 2u || extent.height < 2u)
            return hdrColor;
        if (!prefilter || !prefilter32f || !downsample || !anamorphicBlur || !anamorphicCombine || !upsample || !composite || !composite32f)
            return FrameError{FrameErrorCode::INVALID_STATE, "Bloom programs were not prepared before graph construction"};
        if (const auto result = EnsureSampler(context); const auto *error = std::get_if<FrameError>(&result))
            return *error;

        std::vector<Extent2D>         mipExtents;
        std::vector<GraphImageHandle> downMips;
        mipExtents.reserve(kMaxBloomMips);
        downMips.reserve(kMaxBloomMips);

        uint32_t mipW = std::max(1u, extent.width / 2u);
        uint32_t mipH = std::max(1u, extent.height / 2u);
        for (uint32_t level = 0; level < kMaxBloomMips; ++level) {
            mipExtents.push_back({mipW, mipH});
            const auto created = context.CreateImage(BloomImageDesc({mipW, mipH}, PixelFormat::RGBA16_SFLOAT));
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            downMips.push_back(std::get<GraphImageHandle>(created));
            if (mipW <= 2u && mipH <= 2u)
                break;
            mipW = std::max(1u, mipW / 2u);
            mipH = std::max(1u, mipH / 2u);
        }

        const bool  isFloat32Hdr = hdrFormat == PixelFormat::RGBA32_SFLOAT;
        const float safeExpLog2  = std::isfinite(exposureLog2) ? std::clamp(exposureLog2, -32.f, 32.f) : 0.f;
        const float exposureGain = std::exp2(safeExpLog2);
        const float invExposure  = std::exp2(-safeExpLog2);
        const float threshold    = settings.threshold;
        const float knee         = std::max(threshold * settings.softKnee, 1e-5f);

        const shared::BloomParams prefilterParams{
            .texelSize      = {1.f / static_cast<float>(extent.width), 1.f / static_cast<float>(extent.height),
                               1.f / static_cast<float>(mipExtents[0].width), 1.f / static_cast<float>(mipExtents[0].height)},
            .curve          = {threshold, threshold - knee, 2.f * knee, 0.25f / knee},
            .params         = {settings.scatter, settings.intensity, settings.clamp, settings.anamorphicRatio},
            .anamorphicTint = {settings.anamorphicTint.x, settings.anamorphicTint.y, settings.anamorphicTint.z, 1.f},
            .exposure       = {exposureGain, invExposure, isFloat32Hdr ? 1.f : 0.f, 0.f},
        };
        if (const auto result = RunFullscreen(context, isFloat32Hdr ? prefilter32f : prefilter, prefilterParams, hdrColor, {}, !isFloat32Hdr,
                                              downMips[0], mipExtents[0], "scene.bloom.prefilter");
            const auto *error = std::get_if<FrameError>(&result))
            return *error;

        for (size_t i = 1; i < downMips.size(); ++i) {
            shared::BloomParams downParams = prefilterParams;
            downParams.texelSize           = {1.f / static_cast<float>(mipExtents[i - 1].width),
                                              1.f / static_cast<float>(mipExtents[i - 1].height),
                                              1.f / static_cast<float>(mipExtents[i].width),
                                              1.f / static_cast<float>(mipExtents[i].height)};
            if (const auto result = RunFullscreen(context, downsample, downParams, downMips[i - 1], {}, true, downMips[i], mipExtents[i],
                                                  "scene.bloom.downsample");
                const auto *error = std::get_if<FrameError>(&result))
                return *error;
        }

        GraphImageHandle bloomImage = downMips.back();
        for (size_t i = downMips.size(); i > 1; --i) {
            const size_t srcIdx = i - 1;
            const size_t dstIdx = i - 2;
            const auto   upImg  = context.CreateImage(BloomImageDesc(mipExtents[dstIdx], PixelFormat::RGBA16_SFLOAT));
            if (const auto *error = std::get_if<FrameError>(&upImg))
                return *error;
            const auto          dstHandle = std::get<GraphImageHandle>(upImg);
            shared::BloomParams upParams  = prefilterParams;
            upParams.texelSize            = {1.f / static_cast<float>(mipExtents[srcIdx].width),
                                             1.f / static_cast<float>(mipExtents[srcIdx].height),
                                             1.f / static_cast<float>(mipExtents[dstIdx].width),
                                             1.f / static_cast<float>(mipExtents[dstIdx].height)};
            if (const auto result = RunFullscreen(context, upsample, upParams, bloomImage, downMips[dstIdx], true, dstHandle, mipExtents[dstIdx],
                                                  "scene.bloom.upsample");
                const auto *error = std::get_if<FrameError>(&result))
                return *error;
            bloomImage = dstHandle;
        }

        if (settings.anamorphicRatio > 0.001f) {
            // Select the coarsest mip near <=384px wide so glare width stays resolution-independent and Nyquist-covered.
            size_t streakIdx = downMips.size() >= size_t{2} ? size_t{1} : size_t{0};
            while (streakIdx + 1 < downMips.size() && mipExtents[streakIdx].width > kMaxAnamorphicStreakW)
                ++streakIdx;
            const Extent2D streakExtent = mipExtents[streakIdx];
            const auto     streakAImg   = context.CreateImage(BloomImageDesc(streakExtent, PixelFormat::RGBA16_SFLOAT));
            if (const auto *error = std::get_if<FrameError>(&streakAImg))
                return *error;
            const auto streakBImg = context.CreateImage(BloomImageDesc(streakExtent, PixelFormat::RGBA16_SFLOAT));
            if (const auto *error = std::get_if<FrameError>(&streakBImg))
                return *error;
            const auto streakA = std::get<GraphImageHandle>(streakAImg);
            const auto streakB = std::get<GraphImageHandle>(streakBImg);

            shared::BloomParams blurParams = prefilterParams;
            blurParams.texelSize           = {1.f / static_cast<float>(streakExtent.width), 1.f / static_cast<float>(streakExtent.height),
                                              1.f / static_cast<float>(streakExtent.width), 1.f / static_cast<float>(streakExtent.height)};
            blurParams.exposure.w          = 1.15f;
            if (const auto result = RunFullscreen(context, anamorphicBlur, blurParams, downMips[streakIdx], {}, true, streakA, streakExtent,
                                                  "scene.bloom.anamorphic.blur0");
                const auto *error = std::get_if<FrameError>(&result))
                return *error;

            blurParams.exposure.w = 2.65f;
            if (const auto result = RunFullscreen(context, anamorphicBlur, blurParams, streakA, {}, true, streakB, streakExtent,
                                                  "scene.bloom.anamorphic.blur1");
                const auto *error = std::get_if<FrameError>(&result))
                return *error;

            const auto combinedImg = context.CreateImage(BloomImageDesc(mipExtents[0], PixelFormat::RGBA16_SFLOAT));
            if (const auto *error = std::get_if<FrameError>(&combinedImg))
                return *error;
            const auto          combinedHandle = std::get<GraphImageHandle>(combinedImg);
            shared::BloomParams combineParams  = prefilterParams;
            combineParams.texelSize            = {1.f / static_cast<float>(mipExtents[0].width), 1.f / static_cast<float>(mipExtents[0].height),
                                                  1.f / static_cast<float>(mipExtents[0].width), 1.f / static_cast<float>(mipExtents[0].height)};
            if (const auto result = RunFullscreen(context, anamorphicCombine, combineParams, bloomImage, streakB, true, combinedHandle,
                                                  mipExtents[0], "scene.bloom.anamorphic.combine");
                const auto *error = std::get_if<FrameError>(&result))
                return *error;
            bloomImage = combinedHandle;
        }

        const auto compositedImg = context.CreateImage(BloomImageDesc(extent, hdrFormat));
        if (const auto *error = std::get_if<FrameError>(&compositedImg))
            return *error;
        const auto          compositedHandle = std::get<GraphImageHandle>(compositedImg);
        shared::BloomParams compositeParams  = prefilterParams;
        compositeParams.texelSize            = {1.f / static_cast<float>(mipExtents[0].width), 1.f / static_cast<float>(mipExtents[0].height),
                                                1.f / static_cast<float>(extent.width), 1.f / static_cast<float>(extent.height)};
        if (const auto result = RunFullscreen(context, isFloat32Hdr ? composite32f : composite, compositeParams, hdrColor, bloomImage, !isFloat32Hdr,
                                              compositedHandle, extent, "scene.bloom.composite");
            const auto *error = std::get_if<FrameError>(&result))
            return *error;
        return compositedHandle;
    }
} // namespace sky::aurora
