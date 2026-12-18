#include "SceneTransparentRenderer.h"

#include "SceneCopyPass.h"
#include "TransparentPass.h"
#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

namespace sky::aurora {
    namespace {
        constexpr float kFp16SnapshotClamp = 65000.f;
    } // namespace

    void SceneTransparentRenderer::Reset()
    {
        sceneCopyShader = nullptr;
        sceneCopyError.reset();
        colorSampler = nullptr;
        preparedInfo.reset();
    }

    void SceneTransparentRenderer::PrepareSceneCopy(FrameFeaturePrepareContext &context, const ShaderResources &shaders)
    {
        const auto info = context.GetRendererInfo();
        if (preparedInfo && (preparedInfo->backend != info.backend || preparedInfo->deviceEpoch != info.deviceEpoch))
            Reset();
        if (sceneCopyShader)
            return;

        preparedInfo = info;
        if (shaders.mode == ShaderResourceMode::DEVELOPMENT && !shaders.sources) {
            sceneCopyError = FrameError{FrameErrorCode::INVALID_ARGUMENT, "SceneCopy feature has no shader source provider"};
            return;
        }
        const ShaderTechnique technique{{"aurora/pipeline/SceneCopy.slang", "VSMain"}, {"aurora/pipeline/SceneCopy.slang", "FSMain"}};
        const auto            compiled = CompileShaderTechnique(shaders, info.backend, technique);
        if (const auto *error = std::get_if<RendererError>(&compiled)) {
            sceneCopyError = FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
            return;
        }
        const auto created = context.CreateShader(std::get<RenderTechniqueData>(compiled));
        if (const auto *error = std::get_if<FrameError>(&created)) {
            sceneCopyError = *error;
            return;
        }
        sceneCopyShader = std::get<ShaderPtr>(created);
        sceneCopyError.reset();
    }

    std::variant<FrameError, GraphImageHandle> SceneTransparentRenderer::CopySceneColor(FrameGraphBuildContext &context,
                                                                                        GraphImageHandle        source,
                                                                                        Extent2D                extent,
                                                                                        PixelFormat             sourceFormat)
    {
        if (!extent.width || !extent.height)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "SceneCopy requires a non-zero render target extent"};
        if (!sceneCopyShader) {
            if (sceneCopyError)
                return *sceneCopyError;
            return FrameError{FrameErrorCode::INVALID_STATE, "SceneCopy program was not prepared before graph construction"};
        }

        // Always snapshot into RGBA16_SFLOAT so refractive linear gSceneColorSampler works across all backends.
        Image::Descriptor desc;
        desc.format        = PixelFormat::RGBA16_SFLOAT;
        desc.extent        = {extent.width, extent.height, 1u};
        desc.usage         = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
        const auto created = context.CreateImage(desc);
        if (const auto *error = std::get_if<FrameError>(&created))
            return *error;
        const auto destination = std::get<GraphImageHandle>(created);

        const shared::SceneCopyParams params{{sourceFormat == PixelFormat::RGBA32_SFLOAT ? kFp16SnapshotClamp : 0.f, 0.f, 0.f, 0.f}};
        PassResourceBindings          bindings(shared::GetSceneCopyPassReflection());
        if (const auto result = bindings.UniformData(shared::SceneCopyPassBindings::gSceneCopy, params); std::holds_alternative<FrameError>(result))
            return std::get<FrameError>(result);
        if (const auto result = bindings.Image(shared::SceneCopyPassBindings::gSceneCopySource, source); std::holds_alternative<FrameError>(result))
            return std::get<FrameError>(result);

        RasterDraw draw;
        draw.shader              = sceneCopyShader;
        draw.command.vertexCount = 3u;
        draw.scissor.extent      = extent;
        const PassResourceBindings *groups[]{&bindings};
        if (const auto result = PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<FrameError>(result))
            return std::get<FrameError>(result);

        FrameRasterPass pass;
        pass.color        = destination;
        pass.profileLabel = "scene.color.copy";
        pass.draws.push_back(std::move(draw));
        if (const auto result = context.Fullscreen(std::move(pass)); std::holds_alternative<FrameError>(result))
            return std::get<FrameError>(result);
        return destination;
    }

    std::variant<FrameError, SamplerPtr> SceneTransparentRenderer::EnsureColorSampler(FrameGraphBuildContext &context)
    {
        if (!colorSampler) {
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
            colorSampler = std::get<SamplerPtr>(created);
        }
        return colorSampler;
    }

    void SceneTransparentRenderer::SortDrawsBackToFront(std::span<ResolvedRasterDraw> draws, const Vector3 &cameraPosition)
    {
        if (draws.size() <= 1)
            return;
        std::vector<double> keys(draws.size());
        for (size_t i = 0; i < draws.size(); ++i) {
            const double dx = static_cast<double>(draws[i].world.v[12]) - static_cast<double>(cameraPosition.x);
            const double dy = static_cast<double>(draws[i].world.v[13]) - static_cast<double>(cameraPosition.y);
            const double dz = static_cast<double>(draws[i].world.v[14]) - static_cast<double>(cameraPosition.z);
            const double d2 = dx * dx + dy * dy + dz * dz;
            keys[i]         = std::isfinite(d2) ? d2 : -std::numeric_limits<double>::infinity();
        }
        std::vector<size_t> order(draws.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return keys[a] > keys[b]; });

        std::vector<ResolvedRasterDraw> sorted;
        sorted.reserve(draws.size());
        for (const size_t idx : order)
            sorted.push_back(std::move(draws[idx]));
        for (size_t i = 0; i < draws.size(); ++i)
            draws[i] = std::move(sorted[i]);
    }

    FrameOperationResult SceneTransparentRenderer::BuildPassParams(const FrameRenderTarget       &target,
                                                                   const PreparedViewData        &view,
                                                                   API                            backend,
                                                                   bool                           reverseDepth,
                                                                   shared::TransparentPassParams &out)
    {
        if (!target.output.extent.width || !target.output.extent.height)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transparent pass requires a non-zero render target extent"};

        auto flip      = RenderIdentityMatrix();
        flip.v[5]      = -1.f;
        const auto vp  = target.logicalToClip * flip * view.view.projection * view.view.view;
        // Normalize native clip Y so top-left UV NDC (uv*float2(2,-2)+float2(-1,1)) matches across all backends.
        const auto normalizedVp = (backend == API::VULKAN ? flip : RenderIdentityMatrix()) * vp;
        const float det         = normalizedVp.Determinant();
        if (!std::isfinite(det) || std::abs(det) < 1e-12f)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transparent pass requires an invertible finite camera"};
        const auto invVp = normalizedVp.Inverse();
        if (!std::ranges::all_of(invVp.v, [](float value) { return std::isfinite(value); }))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transparent pass inverse camera matrix is non-finite"};

        const auto &proj = view.view.projection;
        const auto &cam  = view.view.cameraPosition;
        out              = shared::TransparentPassParams{
                         .viewProjection    = vp,
                         .uvViewProjection  = normalizedVp,
                         .invViewProjection = invVp,
                         .cameraPosition    = {cam.x, cam.y, cam.z, reverseDepth ? 1.f : 0.f},
                         .screenParams      = {static_cast<float>(target.output.extent.width), static_cast<float>(target.output.extent.height),
                                               1.f / static_cast<float>(target.output.extent.width), 1.f / static_cast<float>(target.output.extent.height)},
                         .projParams        = {proj.v[10], proj.v[11], proj.v[14], proj.v[15]},
        };
        return FrameOperationComplete{};
    }
} // namespace sky::aurora
