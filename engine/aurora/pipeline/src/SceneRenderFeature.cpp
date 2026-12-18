//
// Created on 2026/10/20.
//

#include <aurora/pipeline/SceneRenderFeature.h>

#include "GlobalBlock.h"
#include "MaterialBlock.h"
#include "InstanceBatch.h"
#include "OpaquePass.h"
#include "SceneBatch.h"
#include "SceneBloomRenderer.h"
#include "SceneDecalRenderer.h"
#include "SceneEnvironmentPass.h"
#include "SceneEnvironmentRenderer.h"
#include "SceneGiRenderer.h"
#include "SceneHighlightRenderer.h"
#include "SceneLightClusterer.h"
#include "SceneLightingPass.h"
#include "SceneMaterialBindings.h"
#include "ScenePostProcessRenderer.h"
#include "SceneShadow.h"
#include "SceneSurfaceBatch.h"
#include "SceneTransparentRenderer.h"
#include "SceneTsaaRenderer.h"
#include "ShadowPass.h"
#include "SkinningBatch.h"
#include "ToneMapPass.h"
#include "TransparentPass.h"
#include <algorithm>
#include <aurora/pipeline/GlobalVariantLayout.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/renderer/RenderCommands.h>
#include <aurora/rhi/Device.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <tuple>

namespace sky::aurora {
    namespace {
        ShaderReflection BuildMaterialReflection(const Shader &shader)
        {
            ShaderReflection material        = shader.GetReflection();
            const auto       outsideMaterial = [](const auto &value) { return value.set != shared::MaterialBlockBindings::gMaterial.set; };
            std::erase_if(material.resources, outsideMaterial);
            std::erase_if(material.declarations, outsideMaterial);
            std::erase_if(material.blocks, outsideMaterial);
            std::erase_if(material.declaredBlocks, outsideMaterial);
            std::erase_if(material.nativeBindings, outsideMaterial);
            for (const auto &declaration : material.declarations) {
                const auto present = std::ranges::any_of(
                    material.resources, [&](const auto &resource) { return resource.set == declaration.set && resource.binding == declaration.binding; });
                if (!present)
                    material.resources.push_back(declaration);
            }
            return material;
        }
        std::optional<FrameError> ValidateMaterialParameters(const Shader &shader, const RenderMaterialParameters &parameters)
        {
            if (parameters.set != shared::MaterialBlockBindings::gMaterial.set &&
                (!parameters.values.empty() || !parameters.images.empty() || !parameters.samplers.empty()))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material parameters must belong to the Material set"};
            const auto add = [&](Name name) -> std::optional<FrameError> {
                ShaderParameterHandle handle;
                const auto            status = shader.GetParameterTable().Resolve(name, shared::MaterialBlockBindings::gMaterial.set, handle);
                if (status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material parameter is unknown or ambiguous: " + std::string(name.GetStr())};
                const ShaderParameterEntry *entry = nullptr;
                shader.GetParameterTable().Resolve(handle, entry);
                if (!entry)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material parameter handle is stale"};
                return {};
            };
            for (const auto &value : parameters.values)
                if (const auto error = add(value.name))
                    return *error;
            for (const auto &image : parameters.images)
                if (const auto error = add(image.name))
                    return *error;
            for (const auto &sampler : parameters.samplers)
                if (const auto error = add(sampler.name))
                    return *error;
            return {};
        }
    } // namespace

    const ShaderReflection *SceneMaterialReflectionCache::FindOrBuild(const Shader &shader)
    {
        const Key key{&shader, shader.GetParameterTable().generation};
        if (const auto found = entries.find(key); found != entries.end())
            return &found->second;
        if (entries.size() >= kMaxEntries)
            entries.clear();
        const auto [inserted, _] = entries.emplace(key, BuildMaterialReflection(shader));
        return &inserted->second;
    }

    std::variant<FrameError, ShaderReflection> SceneMaterialSchema(const Shader &shader, const RenderMaterialParameters &parameters)
    {
        if (const auto error = ValidateMaterialParameters(shader, parameters))
            return *error;
        return BuildMaterialReflection(shader);
    }

    std::variant<FrameError, const ShaderReflection *>
    SceneMaterialSchemaRef(const Shader &shader, const RenderMaterialParameters &parameters, SceneMaterialReflectionCache &cache)
    {
        if (const auto error = ValidateMaterialParameters(shader, parameters))
            return *error;
        return cache.FindOrBuild(shader);
    }
    FrameOperationResult
    BindSceneMaterial(FrameGraphBuildContext &context, const RenderMaterialParameters &parameters, PassResourceBindings &bindings)
    {
        for (const auto &value : parameters.values)
            if (const auto result = bindings.Data(value.name, value.value); std::holds_alternative<FrameError>(result))
                return result;
        for (const auto &value : parameters.images) {
            const auto image = context.ResolveImage(value.resource);
            if (!image)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material image version is not available in this graph"};
            if (const auto result = bindings.Image(value.name, *image); std::holds_alternative<FrameError>(result))
                return result;
        }
        for (const auto &value : parameters.samplers) {
            auto sampler = context.CreateSampler(value.descriptor);
            if (const auto *error = std::get_if<FrameError>(&sampler))
                return *error;
            if (const auto result = bindings.Sampler(value.name, std::get<SamplerPtr>(std::move(sampler)));
                std::holds_alternative<FrameError>(result))
                return result;
        }
        return FrameOperationComplete{};
    }

    namespace {
        bool MatchesViewExtension(const FrameExtensionPayload &payload, Name feature, ViewportId output)
        {
            return payload.feature == feature && std::ranges::find(payload.outputs, output) != payload.outputs.end();
        }

        struct SceneInput {
            uint32_t                hdr;
            float                   exposure, environmentIntensity;
            RenderExposureMode      exposureMode;
            uint32_t                referenceMedium;
            float                   lensTransmittance;
            RenderToneMapMode       toneMap;
            uint32_t                atmosphereMultipleScattering, cloudMultipleScattering;
            Vector3                 groundAlbedo;
            uint32_t                environmentEnabled;
            SceneGiSettings         gi;
            uint32_t                bloomEnabled;
            float                   bloomThreshold, bloomSoftKnee, bloomIntensity, bloomScatter, bloomClamp, bloomAnamorphicRatio;
            Vector3                 bloomAnamorphicTint;
            uint32_t                tsaaMode;
            float                   historyWeight, varianceGamma, sharpen;
            uint32_t                tsaaDebug, statistics;
            std::array<uint32_t, 3> images{};
        };
        // Every wire field occupies whole 32-bit words; public settings may contain bool padding.
        static_assert(sizeof(Vector3) == 3 * sizeof(uint32_t) && sizeof(SceneGiSettings) == 20 * sizeof(uint32_t));
        static_assert(sizeof(SceneInput) == 52 * sizeof(uint32_t));

        std::optional<RendererError> ReadSceneSettings(const SceneInput &input, SceneViewSettings &settings)
        {
            if (input.bloomEnabled > 1)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid bloom enabled flag"};
            if (input.tsaaMode >= static_cast<uint32_t>(SceneTsaaMode::END) || input.tsaaDebug >= static_cast<uint32_t>(SceneTsaaDebug::END) ||
                input.statistics > 1)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid TSAA mode, debug view or statistics flag"};
            settings = {.hdr                          = input.hdr,
                        .exposure                     = input.exposure,
                        .environmentIntensity         = input.environmentIntensity,
                        .exposureMode                 = input.exposureMode,
                        .referenceMedium              = input.referenceMedium,
                        .lensTransmittance            = input.lensTransmittance,
                        .toneMap                      = input.toneMap,
                        .atmosphereMultipleScattering = input.atmosphereMultipleScattering,
                        .cloudMultipleScattering      = input.cloudMultipleScattering,
                        .groundAlbedo                 = input.groundAlbedo,
                        .environmentEnabled           = input.environmentEnabled,
                        .gi                           = input.gi,
                        .tsaa                         = {.mode          = static_cast<SceneTsaaMode>(input.tsaaMode),
                                                         .historyWeight = input.historyWeight,
                                                         .varianceGamma = input.varianceGamma,
                                                         .sharpen       = input.sharpen,
                                                         .debug         = static_cast<SceneTsaaDebug>(input.tsaaDebug),
                                                         .statistics    = input.statistics != 0},
                        .bloom                        = {.enabled         = input.bloomEnabled != 0,
                                                         .threshold       = input.bloomThreshold,
                                                         .softKnee        = input.bloomSoftKnee,
                                                         .intensity       = input.bloomIntensity,
                                                         .scatter         = input.bloomScatter,
                                                         .clamp           = input.bloomClamp,
                                                         .anamorphicRatio = input.bloomAnamorphicRatio,
                                                         .anamorphicTint  = input.bloomAnamorphicTint}};
            return {};
        }
        FrameOperationResult BindGlobal(FrameGraphBuildContext &context,
                                        PassResourceBindings   &bindings,
                                        SamplerPtr             &pointClampSampler,
                                        bool                    needsPointSampler)
        {
            const auto                &frame = *context.GetInputs().prepared;
            const shared::GlobalParams params{{static_cast<float>(frame.timeSeconds), frame.deltaSeconds, 0, 0}};
            if (!std::isfinite(params.frameTime.x) || !std::isfinite(params.frameTime.y)) {
                return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Frame time exceeds shader float range"};
            }
            if (const auto result = bindings.UniformData(shared::GlobalBlockBindings::gGlobal, params); std::holds_alternative<FrameError>(result))
                return result;
            if (needsPointSampler) {
                if (!pointClampSampler) {
                    Sampler::Descriptor desc;
                    desc.minFilter    = desc.magFilter = Filter::NEAREST;
                    desc.mipmapMode   = MipFilter::NEAREST;
                    desc.addressModeU = desc.addressModeV = desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
                    const auto created                                        = context.CreateSampler(desc);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    pointClampSampler = std::get<SamplerPtr>(created);
                }
                return bindings.Sampler(shared::GlobalBlockBindings::gPointClampSampler, pointClampSampler);
            }
            return FrameOperationComplete{};
        }

        bool AnyDrawUsesSlot(std::span<const ResolvedRasterDraw> draws, uint32_t set, uint32_t binding)
        {
            return std::ranges::any_of(draws, [set, binding](const ResolvedRasterDraw &draw) {
                const auto &resources = draw.draw.shader->GetReflection().resources;
                return std::ranges::any_of(resources,
                                           [set, binding](const auto &res) { return res.set == set && res.binding == binding; });
            });
        }

        FrameOperationResult BindSkinning(FrameGraphBuildContext                 &context,
                                          const ResolvedRasterDraw               &draw,
                                          PassResourceBindings                   &bindings,
                                          SceneTsaaRenderer::SkinningUploadCache &skinningCache)
        {
            const auto  slot      = shared::SkinningBatchBindings::gSkinningPalette;
            const auto &resources = draw.draw.shader->GetReflection().resources;
            const auto  declared =
                std::ranges::find_if(resources, [&](const auto &value) { return value.set == slot.set && value.binding == slot.binding; });
            if (bool(draw.skinning) != (declared != resources.end())) {
                return FrameError{FrameErrorCode::UNSUPPORTED, "Scene material skin input does not match its skeletal instance"};
            }
            if (!draw.skinning) {
                return FrameOperationComplete{};
            }
            if (const auto found = skinningCache.find(draw.skinning.get()); found != skinningCache.end()) {
                return bindings.Storage(slot, found->second);
            }
            auto uploaded = context.Upload(std::as_bytes(std::span{draw.skinning->matrices}), BufferUsageFlagBit::STORAGE);
            if (const auto *error = std::get_if<FrameError>(&uploaded)) {
                return *error;
            }
            const auto range = std::get<RasterBufferRange>(uploaded);
            skinningCache.emplace(draw.skinning.get(), range);
            return bindings.Storage(slot, range);
        }

        FrameOperationResult BindInstances(FrameGraphBuildContext                 &context,
                                           const ResolvedRasterDraw               &draw,
                                           PassResourceBindings                   &bindings,
                                           SceneTsaaRenderer::InstanceUploadCache &instanceCache)
        {
            const auto  slot      = shared::InstanceBatchBindings::gInstanceTransforms;
            const auto &resources = draw.draw.shader->GetReflection().resources;
            const auto  declared =
                std::ranges::find_if(resources, [&](const auto &value) { return value.set == slot.set && value.binding == slot.binding; });
            if (bool(draw.instances) != (declared != resources.end())) {
                return FrameError{FrameErrorCode::UNSUPPORTED, "Scene material instance input does not match its instanced draw"};
            }
            if (!draw.instances) {
                return FrameOperationComplete{};
            }
            if (const auto found = instanceCache.find(draw.instances.get()); found != instanceCache.end()) {
                return bindings.Storage(slot, found->second);
            }
            auto uploaded = context.Upload(std::as_bytes(std::span{draw.instances->transforms}), BufferUsageFlagBit::STORAGE);
            if (const auto *error = std::get_if<FrameError>(&uploaded)) {
                return *error;
            }
            const auto range = std::get<RasterBufferRange>(uploaded);
            instanceCache.emplace(draw.instances.get(), range);
            return bindings.Storage(slot, range);
        }

        std::variant<FrameError, ShaderPtr> CreateSceneShader(FrameFeaturePrepareContext &context,
                                                              const ShaderResources      &shaders,
                                                              API                         backend,
                                                              const char                 *path,
                                                              const char                 *fragment = "FSMain")
        {
            if (shaders.mode == ShaderResourceMode::DEVELOPMENT && !shaders.sources) {
                return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Scene feature has no shader source provider"};
            }
            const ShaderTechnique technique{.vertex   = {.relativePath = path, .entry = "VSMain"},
                                            .fragment = {.relativePath = path, .entry = fragment}};
            const auto            compiled = CompileShaderTechnique(shaders, backend, technique);
            if (const auto *error = std::get_if<RendererError>(&compiled)) {
                return FrameError{.code = FrameErrorCode::COMPILE_FAILED, .message = error->message};
            }
            return context.CreateShader(std::get<RenderTechniqueData>(compiled));
        }

        class SceneExtensionContext final : public ForwardingFrameGraphBuildContext {
        public:
            SceneExtensionContext(FrameGraphBuildContext &context,
                                  GraphImageHandle        color,
                                  GraphImageHandle        depth,
                                  GraphImageHandle        temporalResponse = {},
                                  bool                    readOnly         = false)
                : ForwardingFrameGraphBuildContext(context), color(color), depth(depth), temporalResponse(temporalResponse), readOnly(readOnly)
            {
            }
            using ForwardingFrameGraphBuildContext::Copy;
            FrameOperationResult Copy(BufferImageCopyPass pass) override
            {
                if (pass.direction == ImageCopyDirection::BUFFER_TO_IMAGE && IsSceneAttachment(pass.image))
                    return InvalidAttachmentWrite();
                return target.Copy(std::move(pass));
            }
            FrameOperationResult Raster(FrameRasterPass pass) override
            {
                if (const auto error = ValidateAttachments(pass))
                    return *error;
                return target.Raster(std::move(pass));
            }
            FrameOperationResult Compute(FrameComputePass pass) override
            {
                if (const auto error = ValidateBindingGroups(pass.shader.Get(), pass.groups))
                    return *error;
                for (const auto &image : ResolveComputeBindings(pass).images)
                    if (IsSceneAttachment(image.image) && !PreservesAttachment(image.access))
                        return InvalidAttachmentWrite();
                return target.Compute(std::move(pass));
            }
            FrameOperationResult Custom(FrameCustomPass pass) override
            {
                for (const auto &image : pass.images)
                    if (IsSceneAttachment(image.image) && !PreservesAttachment(image.access))
                        return InvalidAttachmentWrite();
                return target.Custom(std::move(pass));
            }
            FrameOperationResult ClearImage(ClearImagePass pass) override
            {
                if (IsSceneAttachment(pass.image))
                    return InvalidAttachmentWrite();
                return target.ClearImage(std::move(pass));
            }

        private:
            FrameError InvalidAttachmentWrite() const
            {
                return {FrameErrorCode::INVALID_ARGUMENT,
                        readOnly ? "Scene metering cannot write scene attachments" : "Scene extensions must load and preserve shared attachments"};
            }
            bool PreservesAttachment(FrameAccessMode access) const
            {
                return access == FrameAccessMode::READ || (!readOnly && access == FrameAccessMode::READ_WRITE);
            }
            bool IsSceneAttachment(GraphImageHandle image) const
            {
                return image == color || (depth.graph != 0 && image == depth) || (temporalResponse.graph != 0 && image == temporalResponse);
            }
            std::optional<FrameError> ValidateAttachments(const FrameRasterPass &pass) const
            {
                const auto resolvedColors = ResolveColorAttachments(pass);
                if (const auto *error = std::get_if<FrameError>(&resolvedColors))
                    return *error;
                const auto &resolved = std::get<ResolvedRasterColors>(resolvedColors);
                for (uint32_t i = 0; i < resolved.count; ++i) {
                    const auto &att = resolved.attachments[i];
                    if (att.resolve && IsSceneAttachment(att.resolve->image))
                        return InvalidAttachmentWrite();
                    if (readOnly && IsSceneAttachment(att.image))
                        return InvalidAttachmentWrite();
                    if ((att.image == color || (temporalResponse.graph != 0 && att.image == temporalResponse)) &&
                        (att.load != LoadOp::LOAD || att.store != StoreOp::STORE))
                        return InvalidAttachmentWrite();
                }
                if ((pass.depth && pass.depth->resolve && IsSceneAttachment(pass.depth->resolve->image)) ||
                    (readOnly && pass.depth && IsSceneAttachment(pass.depth->image)))
                    return InvalidAttachmentWrite();
                if (pass.depth && pass.depth->image == depth && (pass.depth->load != LoadOp::LOAD || pass.depth->store != StoreOp::STORE))
                    return InvalidAttachmentWrite();
                return {};
            }
            GraphImageHandle color, depth, temporalResponse;
            bool             readOnly = false;
        };

        class SceneRenderFeature final : public IFrameGraphFeature {
        public:
            SceneRenderFeature(Name name, ShaderResources inShaders, const SceneEnvironmentQuality &quality)
                : name(name), shaders(std::move(inShaders)), environmentRenderer(quality)
            {
                if (!shaders.sources) {
                    shaders.sources = std::make_shared<ShaderFileSystem>();
                }
            }
            Name GetName() const override
            {
                return name;
            }
            bool SupportsSceneExtensions() const override
            {
                return true;
            }
            bool HasSceneExtensions(const FrameGraphBuildContext &context, ViewportId output, bool requireDepth, bool requireSampling = false) const
            {
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name || (requireDepth && !entry.extension->RequiresDepth() && !entry.extension->RequiresSampledDepth()) ||
                        (requireSampling && !entry.extension->RequiresSampledDepth()))
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions)
                        if (MatchesViewExtension(payload, entry.extension->GetName(), output))
                            return true;
                }
                return false;
            }
            FrameOperationResult ReadSceneMedium(FrameGraphBuildContext &context, const PreparedViewData &view, std::optional<SceneHeightFog> &medium)
            {
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (!MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                            continue;
                        auto described = entry.extension->DescribeMedium(payload);
                        if (const auto *error = std::get_if<RendererError>(&described))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        const auto &value = std::get<std::optional<SceneHeightFog>>(described);
                        if (!value)
                            continue;
                        if (medium)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Multiple scene medium providers for one view"};
                        if (const auto error = ValidateSceneHeightFog(*value))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        medium = value;
                    }
                }
                if (medium) {
                    const auto inverseView = view.view.view.Inverse();
                    for (uint32_t i = 0; i < 16; ++i)
                        if (!std::isfinite(inverseView.v[i]))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene medium requires an invertible view"};
                    medium->volume.lightingCacheOrigin = {inverseView.v[12], inverseView.v[13], inverseView.v[14]};
                }
                return FrameOperationComplete{};
            }
            FrameOperationResult BuildSceneExtensions(FrameGraphBuildContext              &context,
                                                      const PreparedViewData              &view,
                                                      GraphImageHandle                     color,
                                                      GraphImageHandle                     depth,
                                                      Extent2D                             extent,
                                                      const std::optional<SceneHeightFog> &medium,
                                                      const SceneMediumLightingResources  &mediumLighting,
                                                      bool                                 referenceMedium,
                                                      GraphImageHandle                     temporalResponse = {})
            {
                auto mediumQuality = environmentRenderer.GetQuality().medium;
                if (referenceMedium)
                    mediumQuality.resolutionDivisor = 1;
                const SceneRenderStageContext stage{view, color, depth, extent, medium, mediumLighting, mediumQuality, temporalResponse};
                SceneExtensionContext         declarations(context, color, depth, temporalResponse);
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (!MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                            continue;
                        if (view.view.depthMode == RenderDepthMode::REVERSE &&
                            (entry.extension->RequiresDepth() || entry.extension->RequiresSampledDepth()) && !entry.extension->SupportsReverseDepth())
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Scene extension does not support reverse depth"};
                        const auto result = entry.extension->Build(declarations, stage, payload);
                        if (std::holds_alternative<FrameError>(result))
                            return result;
                    }
                }
                return FrameOperationComplete{};
            }
            FrameOperationResult MeasureSceneExtensions(FrameGraphBuildContext              &context,
                                                        const PreparedViewData              &view,
                                                        GraphImageHandle                     color,
                                                        GraphImageHandle                     depth,
                                                        Extent2D                             extent,
                                                        const std::optional<SceneHeightFog> &medium,
                                                        const SceneMediumLightingResources  &mediumLighting,
                                                        bool                                 referenceMedium,
                                                        bool                                 hdr,
                                                        GraphImageHandle                     temporalResponse = {})
            {
                if (!hdr)
                    return FrameOperationComplete{};
                auto mediumQuality = environmentRenderer.GetQuality().medium;
                if (referenceMedium)
                    mediumQuality.resolutionDivisor = 1;
                const SceneRenderStageContext stage{view, color, depth, extent, medium, mediumLighting, mediumQuality, temporalResponse};
                SceneExtensionContext         metering(context, color, depth, temporalResponse, true);
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (!MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                            continue;
                        const auto measured = entry.extension->MeasureSceneColor(metering, stage, payload);
                        if (std::holds_alternative<FrameError>(measured))
                            return measured;
                    }
                }
                return FrameOperationComplete{};
            }
            std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
            {
                if (IsSceneHighlightInput(payload))
                    return ValidateSceneHighlightInput(payload);
                if (IsSceneDecalInput(payload))
                    return ValidateSceneDecalInput(payload);
                if (IsScenePostProcessInput(payload))
                    return ValidateScenePostProcessInput(payload);
                if (payload.outputs.size() != 1 || payload.resources.size() > 3 || payload.bytes.size() != sizeof(SceneInput)) {
                    return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene view settings require one output"};
                }
                SceneInput input;
                std::memcpy(&input, payload.bytes.data(), sizeof(input));
                SceneViewSettings settings;
                if (const auto error = ReadSceneSettings(input, settings))
                    return error;
                if (auto error = ValidateSceneExposure(settings))
                    return error;
                if (auto error = ValidateSceneGi(settings.gi))
                    return error;
                if (payload.conservativeRasterVisibility != (settings.tsaa.mode == SceneTsaaMode::TSAA))
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "TSAA requires conservative raster visibility"};
                if (payload.requireSceneGeometry != (settings.gi.enabled != 0))
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "GI requires matching scene geometry extraction"};
                if (!std::isfinite(settings.environmentIntensity) || settings.environmentIntensity < 0 || settings.environmentIntensity > 64) {
                    return RendererError{.code    = RendererErrorCode::INVALID_ARGUMENT,
                                         .message = "Environment intensity must be finite and between 0 and 64"};
                }
                uint32_t used = 0;
                for (const auto index : input.images) {
                    if (index > payload.resources.size()) {
                        return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Environment image index is invalid"};
                    }
                    if (index != 0u) {
                        used |= 1u << (index - 1);
                    }
                }
                if (used != (1u << payload.resources.size()) - 1) {
                    return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Environment input has unused resource versions"};
                }
                return {};
            }
            FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
            {
                if (const auto error = ValidateSceneEnvironmentQuality(environmentRenderer.GetQuality()))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                const auto info = context.GetRendererInfo();
                if (preparedInfo && (preparedInfo->backend != info.backend || preparedInfo->deviceEpoch != info.deviceEpoch))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene feature must belong to one renderer device epoch"};
                PipelineLayout();
                if (!pipelineReady)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, pipelineError};
                bool                                  hdr = false, highlight = false, decals = false, authoredSpecular = false, temporal = false,
                                                      bloom = false;
                ScenePostProcessRenderer::Requirements postRequirements;
                std::vector<ViewportId>               giOutputs;
                SceneGiRenderer::Requirements         giRequirements;
                for (const auto &payload : context.GetInputs().prepared->extensions) {
                    if (payload.feature != name)
                        continue;
                    if (IsSceneHighlightInput(payload)) {
                        highlight = true;
                    } else if (IsSceneDecalInput(payload)) {
                        decals = true;
                    } else if (IsScenePostProcessInput(payload)) {
                        if (const auto error = ValidateScenePostProcessInput(payload))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        uint32_t gtaoFlag = 0, ssrFlag = 0;
                        std::memcpy(&gtaoFlag, payload.bytes.data() + sizeof(uint32_t), sizeof(uint32_t));
                        std::memcpy(&ssrFlag, payload.bytes.data() + 8 * sizeof(uint32_t), sizeof(uint32_t));
                        postRequirements.gtao |= gtaoFlag != 0u;
                        postRequirements.ssr |= ssrFlag != 0u;
                    } else if (payload.bytes.size() == sizeof(SceneInput)) {
                        SceneInput input;
                        std::memcpy(&input, payload.bytes.data(), sizeof(input));
                        SceneViewSettings settings;
                        if (const auto error = ReadSceneSettings(input, settings))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        hdr      = hdr || settings.hdr != 0;
                        temporal = temporal || settings.tsaa.mode == SceneTsaaMode::TSAA;
                        bloom    = bloom || (settings.hdr != 0 && settings.bloom.enabled && settings.bloom.intensity > 0.f);
                        if (settings.gi.enabled) {
                            giOutputs.insert(giOutputs.end(), payload.outputs.begin(), payload.outputs.end());
                            giRequirements.probes |= settings.gi.method == SceneGiMethod::PROBES;
                            giRequirements.vct |= settings.gi.method == SceneGiMethod::VCT;
                            giRequirements.cachedVct |= settings.gi.method == SceneGiMethod::VCT_PROBES;
                        }
                        authoredSpecular = authoredSpecular || (settings.environmentEnabled && input.images[1] != 0);
                    }
                }
                if (temporal) {
                    const auto result = tsaaRenderer.Prepare(context, shaders);
                    if (const auto *error = std::get_if<FrameError>(&result))
                        return *error;
                }
                if (bloom) {
                    const auto result = bloomRenderer.Prepare(context, shaders);
                    if (const auto *error = std::get_if<FrameError>(&result))
                        return *error;
                }
                auto toneMap = toneMapShader;
                if (const auto result = giRenderer.Prepare(context, shaders, giOutputs, giRequirements);
                    std::holds_alternative<FrameError>(result))
                    return result;
                if (hdr && !toneMap) {
                    const auto created = CreateSceneShader(context, shaders, info.backend, "aurora/pipeline/ToneMap.slang");
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    toneMap = std::get<ShaderPtr>(created);
                }
                if (hdr) {
                    transparentRenderer.PrepareSceneCopy(context, shaders);
                }
                if (highlight) {
                    const auto prepared = highlights.Prepare(context, shaders);
                    if (const auto *error = std::get_if<FrameError>(&prepared))
                        return *error;
                }
                if (decals) {
                    const auto prepared = decalRenderer.Prepare(context, shaders);
                    if (const auto *error = std::get_if<FrameError>(&prepared))
                        return *error;
                }
                if (postRequirements.gtao || postRequirements.ssr) {
                    const auto prepared = postProcessRenderer.Prepare(context, shaders, postRequirements);
                    if (const auto *error = std::get_if<FrameError>(&prepared))
                        return *error;
                }
                bool physicalSky = false, physicalMedium = false, physicalCloud = false;
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (payload.feature != entry.extension->GetName())
                            continue;
                        bool hasSkyGeometry = false;
                        for (const auto &view : context.GetInputs().prepared->views) {
                            if (view.draws.empty() || std::ranges::find(payload.outputs, view.view.output) == payload.outputs.end())
                                continue;
                            SceneViewSettings      settings;
                            SceneEnvironmentInputs images;
                            if (const auto error = ReadViewSettings(context.GetInputs(), view.view.output, settings, images))
                                return *error;
                            hasSkyGeometry |= settings.environmentEnabled != 0;
                        }
                        const auto described = entry.extension->DescribeMedium(payload);
                        if (const auto *error = std::get_if<RendererError>(&described))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        const auto &medium   = std::get<std::optional<SceneHeightFog>>(described);
                        const bool  physical = medium && medium->volume.steps != 0;
                        physicalMedium       = physicalMedium || physical;
                        physicalSky          = physicalSky || (physical && hasSkyGeometry);
                        physicalCloud = physicalCloud || (physical && medium->volume.cloudCoverage > 0.f && medium->volume.cloudExtinction > 0.f);
                    }
                }
                const auto preparedEnvironment =
                    environmentRenderer.Prepare(context, shaders, physicalSky, authoredSpecular, physicalMedium, physicalCloud);
                if (const auto *error = std::get_if<FrameError>(&preparedEnvironment))
                    return *error;
                toneMapShader = std::move(toneMap);
                preparedInfo  = info;
                return FrameOperationComplete{};
            }
            FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
            {
                return FrameOperationComplete{};
            }
            FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
            {
                const auto target = context.GetOutput(view.view.output);
                if (!target) {
                    return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Scene pass requires its view output"};
                }
                if (skinningCacheLease != context.GetInputs().lease || skinningCacheGraph != target->color.graph) {
                    skinningCache.clear();
                    instanceCache.clear();
                    skinningCacheLease = context.GetInputs().lease;
                    skinningCacheGraph = target->color.graph;
                }
                std::optional<SceneHeightFog> medium;
                if (auto result = ReadSceneMedium(context, view, medium); std::holds_alternative<FrameError>(result))
                    return result;
                SceneViewSettings      settings;
                SceneEnvironmentInputs environmentImages;
                if (const auto error = ReadViewSettings(context.GetInputs(), view.view.output, settings, environmentImages)) {
                    return *error;
                }
                if (!pipelineReady || !preparedInfo)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene feature was not prepared before graph construction"};
                if (medium) {
                    medium->volume.cachedLighting =
                        medium->volume.steps != 0 && settings.referenceMedium == 0 && environmentRenderer.GetQuality().cachedLighting;
                    medium->volume.atmosphereMultipleScattering = medium->volume.steps != 0 && settings.atmosphereMultipleScattering != 0;
                    medium->volume.cloudMultipleScattering      = settings.cloudMultipleScattering != 0;
                    medium->volume.groundAlbedo                 = settings.groundAlbedo;
                    medium->volume.skyRadiance                  = medium->volume.atmosphereMultipleScattering
                                                                      ? Vector3{}
                                                                      : EvaluateSceneSkyRadiance(*medium, medium->volume.lightingCacheOrigin);
                }
                const bool dynamicSky =
                    settings.environmentEnabled && medium && medium->volume.steps && !environmentImages[0] && !environmentImages[1];
                const auto pipelineValues = PipelineValues(settings, environmentImages, view, dynamicSky);
                auto       resolved       = context.ResolveDraws(Name("opaque"), {.offset = {.x = 0, .y = 0}, .extent = target->output.extent},
                                                                 PreparedDrawList::VISIBLE, &pipelineValues);
                if (const auto *error = std::get_if<FrameError>(&resolved)) {
                    return *error;
                }
                auto resolvedTransparent = context.ResolveDraws(Name("transparent"), {.offset = {.x = 0, .y = 0}, .extent = target->output.extent},
                                                                PreparedDrawList::VISIBLE, &pipelineValues);
                if (const auto *error = std::get_if<FrameError>(&resolvedTransparent)) {
                    return *error;
                }
                auto      &draws            = std::get<std::vector<ResolvedRasterDraw>>(resolved);
                auto      &transparentDraws = std::get<std::vector<ResolvedRasterDraw>>(resolvedTransparent);
                const auto decalInput       = ReadSceneDecalInput(context, name, view.view.output);
                if (const auto *error = std::get_if<FrameError>(&decalInput))
                    return *error;
                const auto &decals    = std::get<std::vector<SceneDecalDesc>>(decalInput);
                const auto  postInput = ReadScenePostProcessInput(context, name, view.view.output);
                if (const auto *error = std::get_if<FrameError>(&postInput))
                    return *error;
                const auto &postSettings       = std::get<ScenePostProcessSettings>(postInput);
                const auto  shaderDeclaresSlot = [](const Shader &shader, auto slot) {
                    const auto &resources = shader.GetReflection().resources;
                    return std::any_of(resources.begin(), resources.end(),
                                       [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                };
                bool transparentUsesSceneColor      = false;
                bool transparentUsesSceneDepth      = false;
                bool transparentUsesDepthAttachment = false;
                bool transparentWritesDepth         = false;
                for (const auto &td : transparentDraws) {
                    transparentUsesSceneColor |= shaderDeclaresSlot(*td.draw.shader, shared::TransparentPassBindings::gSceneColor);
                    transparentUsesSceneDepth |= shaderDeclaresSlot(*td.draw.shader, shared::TransparentPassBindings::gSceneDepth);
                    transparentUsesDepthAttachment |= td.draw.depth.test || td.draw.depth.write;
                    transparentWritesDepth |= td.draw.depth.write;
                }
                const bool transparentNeedsDepth = transparentUsesDepthAttachment || transparentUsesSceneDepth;
                FrameRasterPass pass;
                pass.color        = target->color;
                pass.profileLabel = "scene.opaque";
                pass.load         = target->exportRequested ? LoadOp::LOAD : LoadOp::CLEAR;
                // Scene projections are Y-up; output mapping consumes top-left logical coordinates.
                auto sceneToLogical = RenderIdentityMatrix();
                sceneToLogical.v[5] = -1;
                shared::OpaquePassParams params{
                    .viewProjection = target->logicalToClip * sceneToLogical * view.view.projection * view.view.view,
                    .cameraPosition = {view.view.cameraPosition.x, view.view.cameraPosition.y, view.view.cameraPosition.z, 1}};
                const auto highlightInput = ReadSceneHighlightInput(context, name, view.view.output);
                if (const auto *error = std::get_if<FrameError>(&highlightInput))
                    return *error;
                const auto                     &highlight = std::get<SceneHighlightData>(highlightInput);
                std::vector<ResolvedRasterDraw> selected;
                if (!highlight.entities.empty()) {
                    const auto key = [](const RenderEntityRef &id) {
                        return std::tuple{id.scene.index, id.scene.generation, id.entity.index, id.entity.generation};
                    };
                    std::set<decltype(key(RenderEntityRef{}))> selectedIds;
                    for (const auto &id : highlight.entities)
                        selectedIds.insert(key(id));
                    for (const auto &draw : draws)
                        if (selectedIds.contains(key(draw.entity)))
                            selected.push_back(draw);
                }
                const bool reverseDepth = view.view.depthMode == RenderDepthMode::REVERSE;
                const auto orientDepth  = [reverseDepth](std::vector<RasterDraw> &draws) {
                    if (!reverseDepth)
                        return;
                    for (auto &draw : draws) {
                        switch (draw.depth.compare) {
                        case CompareOp::LESS: draw.depth.compare = CompareOp::GREATER; break;
                        case CompareOp::LESS_OR_EQUAL: draw.depth.compare = CompareOp::GREATER_OR_EQUAL; break;
                        case CompareOp::GREATER: draw.depth.compare = CompareOp::LESS; break;
                        case CompareOp::GREATER_OR_EQUAL: draw.depth.compare = CompareOp::LESS_OR_EQUAL; break;
                        default: break;
                        }
                    }
                };
                const bool temporal      = settings.tsaa.mode == SceneTsaaMode::TSAA;
                const bool fullPrecision = settings.exposureMode == RenderExposureMode::EV100 || (medium && medium->volume.steps != 0);
                std::optional<SceneTsaaRenderer::Session> temporalSession;
                std::vector<ResolvedRasterDraw>           temporalDraws;
                PreparedViewData                          jitteredView;
                const auto                                stableProjection = params.viewProjection;
                if (temporal) {
                    auto begin = tsaaRenderer.Begin(context, view, *target, settings.tsaa,
                                                    fullPrecision ? PixelFormat::RGBA32_SFLOAT : PixelFormat::RGBA16_SFLOAT, settings.exposureMode);
                    if (const auto *error = std::get_if<FrameError>(&begin))
                        return *error;
                    temporalSession              = std::get<SceneTsaaRenderer::Session>(std::move(begin));
                    params.viewProjection        = temporalSession->rasterViewProjection;
                    temporalDraws                = draws;
                    jitteredView                 = view;
                    jitteredView.view.projection = temporalSession->projection;
                } else {
                    tsaaRenderer.Disable(context.GetInputs().prepared->packetSequence, view.id);
                }
                const bool hdr = (settings.hdr != 0u) &&
                                 (temporal || !draws.empty() || !transparentDraws.empty() || !decals.empty() || postSettings.AnyEnabled() ||
                                  HasSceneExtensions(context, view.view.output, false));
                if (transparentUsesSceneColor && !hdr) {
                    return FrameError{.code    = FrameErrorCode::UNSUPPORTED,
                                      .message = "Refractive transparent materials require HDR scene rendering"};
                }
                const PixelFormat hdrColorFormat = fullPrecision ? PixelFormat::RGBA32_SFLOAT : PixelFormat::RGBA16_SFLOAT;
                if (hdr) {
                    if (target->exportRequested) {
                        return FrameError{.code    = FrameErrorCode::UNSUPPORTED,
                                          .message = "HDR scene output requires exclusive scene ownership before compositing"};
                    }
                    Image::Descriptor color;
                    color.format                    = hdrColorFormat;
                    color.extent                    = {.width = target->output.extent.width, .height = target->output.extent.height, .depth = 1};
                    color.usage                     = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                    const auto image                = context.CreateImage(color);
                    if (const auto *error = std::get_if<FrameError>(&image)) {
                        return *error;
                    }
                    pass.color = std::get<GraphImageHandle>(image);
                }
                const auto lightingResources = environmentRenderer.BuildLightingResources(context, medium);
                if (const auto *error = std::get_if<FrameError>(&lightingResources))
                    return *error;
                const auto          &mediumLighting = std::get<SceneMediumLightingResources>(lightingResources);
                PassResourceBindings lighting(shared::GetSceneLightingPassReflection());
                PassResourceBindings environment(shared::GetSceneEnvironmentPassReflection());
                PassResourceBindings gi(shared::GetSceneGiPassReflection());
                if (const auto result =
                        giRenderer.Build(context, view, settings.gi, mediumLighting.transmittance, gi, !draws.empty() || !transparentDraws.empty());
                    std::holds_alternative<FrameError>(result))
                    return result;
                const auto isLitDraw = [&](const ResolvedRasterDraw &draw) {
                    return shaderDeclaresSlot(*draw.draw.shader, shared::SceneLightingPassBindings::gSceneLighting);
                };
                const ResolvedRasterDraw *litDraw = nullptr;
                for (const auto &draw : draws) {
                    if (isLitDraw(draw)) {
                        litDraw = &draw;
                        break;
                    }
                }
                if (!litDraw) {
                    for (const auto &draw : transparentDraws) {
                        if (isLitDraw(draw)) {
                            litDraw = &draw;
                            break;
                        }
                    }
                }
                if (litDraw != nullptr) {
                    const auto result = BuildLighting(context, view, litDraw->draw.shader->GetDevice()->GetAPI(), lighting, pipelineValues);
                    if (std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    const auto bound = environmentRenderer.Build(context, view, environmentImages, settings, medium, mediumLighting, environment);
                    if (std::holds_alternative<FrameError>(bound)) {
                        return bound;
                    }
                }
                const auto bound = BindDraws(context, params, draws, lighting, environment, gi, skinningCache, instanceCache, materialSchemaCache,
                                             pointClampSampler, pass.draws);
                if (std::holds_alternative<FrameError>(bound)) {
                    return bound;
                }
                orientDepth(pass.draws);
                if (temporal || !selected.empty() || !decals.empty() || postSettings.gtao.enabled || postSettings.ssr.enabled ||
                    HasSceneExtensions(context, view.view.output, true) || transparentNeedsDepth ||
                    std::ranges::any_of(pass.draws, [](const auto &draw) { return draw.depth.test || draw.depth.write; })) {
                    Image::Descriptor depth;
                    depth.format = PixelFormat::D32;
                    depth.extent = {.width = target->output.extent.width, .height = target->output.extent.height, .depth = 1};
                    depth.usage  = ImageUsageFlagBit::DEPTH_STENCIL;
                    if (temporal || !selected.empty() || !decals.empty() || postSettings.gtao.enabled || postSettings.ssr.enabled ||
                        HasSceneExtensions(context, view.view.output, true, true) || transparentUsesSceneDepth)
                        depth.usage |= ImageUsageFlagBit::SAMPLED;
                    const auto image = context.CreateImage(depth);
                    if (const auto *error = std::get_if<FrameError>(&image)) {
                        return *error;
                    }
                    pass.depth = RasterDepthAttachment{.image = std::get<GraphImageHandle>(image), .clear = reverseDepth ? 0.f : 1.f};
                }
                auto       color      = pass.color;
                const auto sceneDepth = pass.depth ? pass.depth->image : GraphImageHandle{};
                auto       rendered   = context.Raster(std::move(pass));
                if (std::holds_alternative<FrameError>(rendered)) {
                    return rendered;
                }
                if (!decals.empty()) {
                    auto decalResult = decalRenderer.Render(context, color, sceneDepth, target->output.extent, params.viewProjection,
                                                            view.view.depthMode, decals);
                    if (std::holds_alternative<FrameError>(decalResult)) {
                        return decalResult;
                    }
                }
                GraphImageHandle temporalResponse;
                bool             unknownResponse = false;
                if (temporalSession) {
                    auto motion = tsaaRenderer.Motion(context, view, *temporalSession, sceneDepth, temporalDraws, &skinningCache, &materialSchemaCache,
                                                      &instanceCache);
                    if (const auto *error = std::get_if<FrameError>(&motion))
                        return *error;
                    Image::Descriptor desc;
                    desc.format = PixelFormat::RGBA8_UNORM;
                    desc.extent = {target->output.extent.width, target->output.extent.height, 1};
                    desc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                    auto mask   = context.CreateImage(desc);
                    if (const auto *error = std::get_if<FrameError>(&mask))
                        return *error;
                    temporalResponse = std::get<GraphImageHandle>(mask);
                    ClearImagePass clear;
                    clear.image        = temporalResponse;
                    clear.color        = {0.f, 0.f, 0.f, 0.f};
                    clear.profileLabel = "scene.tsaa.reactive.clear";
                    auto cleared       = context.ClearImage(std::move(clear));
                    if (const auto *error = std::get_if<FrameError>(&cleared))
                        return *error;
                    for (const auto &entry : context.GetInputs().sceneExtensions) {
                        if (entry.scene != name)
                            continue;
                        for (const auto &payload : context.GetInputs().prepared->extensions)
                            if (MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                                unknownResponse |= entry.extension->GetTemporalResponse() != SceneTemporalResponse::STABLE &&
                                                   entry.extension->GetTemporalResponse() != SceneTemporalResponse::REACTIVE;
                    }
                }
                const auto &extensionView = temporalSession ? jitteredView : view;
                if (const auto extensions = BuildSceneExtensions(context, extensionView, color, sceneDepth, target->output.extent, medium,
                                                                 mediumLighting, settings.referenceMedium != 0, temporalResponse);
                    std::holds_alternative<FrameError>(extensions)) {
                    return extensions;
                }
                auto       overlayDepth      = sceneDepth;
                bool       overlayDepthBuilt = false;
                const auto ensureStableDepth = [&]() -> FrameOperationResult {
                    if (!temporalSession || overlayDepthBuilt)
                        return FrameOperationComplete{};
                    Image::Descriptor desc;
                    desc.format        = PixelFormat::D32;
                    desc.extent        = {target->output.extent.width, target->output.extent.height, 1};
                    desc.usage         = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
                    const auto created = context.CreateImage(desc);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    overlayDepth = std::get<GraphImageHandle>(created);
                    FrameRasterPass stable;
                    stable.depth        = RasterDepthAttachment{.image = overlayDepth, .clear = reverseDepth ? 0.f : 1.f};
                    stable.profileLabel = "scene.tsaa.overlay.depth";
                    // Prefer depth-only ("shadow") techniques to avoid full PBR fragment work and 0-color output mismatches.
                    auto shadowResolved = context.ResolveDraws(Name("shadow"), {.offset = {.x = 0, .y = 0}, .extent = target->output.extent},
                                                               PreparedDrawList::VISIBLE, &pipelineValues);
                    if (const auto *error = std::get_if<FrameError>(&shadowResolved))
                        return *error;
                    auto      &shadowCandidates = std::get<std::vector<ResolvedRasterDraw>>(shadowResolved);
                    const auto drawKey          = [](const ResolvedRasterDraw &draw) {
                        return std::tuple{draw.entity.scene.index, draw.entity.scene.generation, draw.entity.entity.index,
                                          draw.entity.entity.generation, draw.subMesh};
                    };
                    std::map<decltype(drawKey(ResolvedRasterDraw{})), ResolvedRasterDraw *> shadowByDraw;
                    for (auto &candidate : shadowCandidates)
                        shadowByDraw.emplace(drawKey(candidate), &candidate);
                    std::vector<ResolvedRasterDraw> depthOnlyDraws, fallbackDraws;
                    depthOnlyDraws.reserve(temporalDraws.size());
                    for (auto &source : temporalDraws) {
                        if (const auto found = shadowByDraw.find(drawKey(source)); found != shadowByDraw.end()) {
                            auto draw       = *found->second;
                            draw.draw.depth = source.draw.depth;
                            depthOnlyDraws.push_back(std::move(draw));
                        } else {
                            fallbackDraws.push_back(source);
                        }
                    }
                    if (!depthOnlyDraws.empty()) {
                        const auto boundDepth = BindShadowDraws(context, depthOnlyDraws, stableProjection, false, skinningCache, instanceCache,
                                                                materialSchemaCache, pointClampSampler, stable.draws);
                        if (const auto *error = std::get_if<FrameError>(&boundDepth))
                            return *error;
                    }
                    if (!fallbackDraws.empty()) {
                        params.viewProjection = stableProjection;
                        const auto boundDepth = BindDraws(context, params, fallbackDraws, lighting, environment, gi, skinningCache, instanceCache,
                                                          materialSchemaCache, pointClampSampler, stable.draws);
                        if (const auto *error = std::get_if<FrameError>(&boundDepth))
                            return *error;
                    }
                    orientDepth(stable.draws);
                    const auto built = context.Raster(std::move(stable));
                    if (const auto *error = std::get_if<FrameError>(&built))
                        return *error;
                    overlayDepthBuilt = true;
                    return FrameOperationComplete{};
                };
                const auto renderTransparent = [&](GraphImageHandle activeDepth) -> FrameOperationResult {
                    if (transparentDraws.empty())
                        return FrameOperationComplete{};
                    for (const auto &td : transparentDraws) {
                        if (td.draw.depth.write && !td.draw.depth.test)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transparent draw with depth write requires depth test"};
                        if (td.draw.depth.write && shaderDeclaresSlot(*td.draw.shader, shared::TransparentPassBindings::gSceneDepth))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transparent draw cannot write depth while sampling gSceneDepth"};
                    }
                    SceneTransparentRenderer::SortDrawsBackToFront(transparentDraws, view.view.cameraPosition);

                    GraphImageHandle sceneColorSnapshot{};
                    if (transparentUsesSceneColor) {
                        const auto copied = transparentRenderer.CopySceneColor(context, color, target->output.extent, hdrColorFormat);
                        if (const auto *error = std::get_if<FrameError>(&copied))
                            return *error;
                        sceneColorSnapshot = std::get<GraphImageHandle>(copied);
                    }
                    // Transparent passes run unjittered (post-TSAA when enabled) with Y-normalized UV matrices.
                    shared::TransparentPassParams transparentParams{};
                    if (const auto built = SceneTransparentRenderer::BuildPassParams(*target, view, preparedInfo->backend, reverseDepth, transparentParams);
                        std::holds_alternative<FrameError>(built))
                        return built;
                    const shared::OpaquePassParams unjitteredOpaque{
                        .viewProjection = stableProjection,
                        .cameraPosition = params.cameraPosition,
                    };

                    // Split consecutive runs on depth-write vs read-only boundaries so depth writes are never silently stripped.
                    for (size_t begin = 0; begin < transparentDraws.size();) {
                        const bool runWritesDepth = transparentDraws[begin].draw.depth.write;
                        size_t     end            = begin + 1;
                        while (end < transparentDraws.size() && transparentDraws[end].draw.depth.write == runWritesDepth)
                            ++end;
                        const std::span<ResolvedRasterDraw> run(transparentDraws.data() + begin, end - begin);
                        bool                                runUsesDepthAttachment = false;
                        for (const auto &td : run)
                            runUsesDepthAttachment |= td.draw.depth.test || td.draw.depth.write;

                        FrameRasterPass transparentPass;
                        transparentPass.color        = color;
                        transparentPass.load         = LoadOp::LOAD;
                        transparentPass.profileLabel = "scene.transparent";
                        if (activeDepth.graph != 0 && runUsesDepthAttachment) {
                            transparentPass.depth =
                                RasterDepthAttachment{.image = activeDepth, .load = LoadOp::LOAD, .readOnly = !runWritesDepth};
                        }
                        const auto boundTransparent = BindTransparentDraws(context, transparentParams, unjitteredOpaque, run, sceneColorSnapshot,
                                                                           activeDepth, lighting, environment, gi, skinningCache, instanceCache,
                                                                           materialSchemaCache, transparentPass.draws);
                        if (std::holds_alternative<FrameError>(boundTransparent))
                            return boundTransparent;
                        orientDepth(transparentPass.draws);
                        if (const auto result = context.Raster(std::move(transparentPass)); std::holds_alternative<FrameError>(result))
                            return result;
                        begin = end;
                    }
                    return FrameOperationComplete{};
                };
                if (temporalSession) {
                    // Measure before TSAA resolve per ISceneExtensionFeature::MeasureSceneColor contract.
                    if (const auto measured = MeasureSceneExtensions(context, extensionView, color, sceneDepth, target->output.extent, medium,
                                                                     mediumLighting, settings.referenceMedium != 0, hdr, temporalResponse);
                        std::holds_alternative<FrameError>(measured)) {
                        return measured;
                    }
                    const bool runPostTsaaTransparent = !transparentDraws.empty() && settings.tsaa.debug == SceneTsaaDebug::COMPOSITE;
                    const auto resolvedColor          = tsaaRenderer.Resolve(context, *temporalSession, color, sceneDepth, temporalResponse,
                                                                             unknownResponse, runPostTsaaTransparent);
                    if (const auto *error = std::get_if<FrameError>(&resolvedColor))
                        return *error;
                    color = std::get<GraphImageHandle>(resolvedColor);
                    if (runPostTsaaTransparent) {
                        if (transparentNeedsDepth) {
                            if (const auto stableReady = ensureStableDepth(); std::holds_alternative<FrameError>(stableReady))
                                return stableReady;
                        }
                        if (const auto result = renderTransparent(transparentNeedsDepth ? overlayDepth : sceneDepth);
                            std::holds_alternative<FrameError>(result))
                            return result;
                    }
                } else {
                    if (const auto result = renderTransparent(sceneDepth); std::holds_alternative<FrameError>(result))
                        return result;
                    if (const auto measured = MeasureSceneExtensions(context, extensionView, color, sceneDepth, target->output.extent, medium,
                                                                     mediumLighting, settings.referenceMedium != 0, hdr, temporalResponse);
                        std::holds_alternative<FrameError>(measured)) {
                        return measured;
                    }
                }
                if (hdr) {
                    if (postSettings.AnyEnabled()) {
                        const auto postColor =
                            postProcessRenderer.Render(context, color, sceneDepth, target->output.extent, hdrColorFormat, params.viewProjection,
                                                       view.view.projection, view.view.cameraPosition, view.view.depthMode, postSettings);
                        if (const auto *error = std::get_if<FrameError>(&postColor))
                            return *error;
                        color = std::get<GraphImageHandle>(postColor);
                    }
                    if (settings.bloom.enabled && settings.bloom.intensity > 0.f) {
                        const auto bloomed =
                            bloomRenderer.Apply(context, color, target->output.extent, hdrColorFormat, settings.bloom, SceneExposureLog2(settings));
                        if (const auto *error = std::get_if<FrameError>(&bloomed))
                            return *error;
                        color = std::get<GraphImageHandle>(bloomed);
                    }
                    rendered = ToneMap(context, *target, color, settings);
                    if (std::holds_alternative<FrameError>(rendered))
                        return rendered;
                }
                if (temporalSession && !selected.empty()) {
                    if (const auto stableReady = ensureStableDepth(); std::holds_alternative<FrameError>(stableReady))
                        return stableReady;
                }
                const auto highlighted =
                    highlights.Render(context, *target, stableProjection, overlayDepth, view.view.depthMode, highlight.style, selected);
                if (std::holds_alternative<FrameError>(highlighted))
                    return highlighted;
                return context.Export(target->color);
            }

            void OnFrameSubmitted(uint64_t sequence) override
            {
                skinningCache.clear();
                instanceCache.clear();
                skinningCacheGraph = 0;
                giRenderer.OnFrameSubmitted(sequence);
                tsaaRenderer.OnFrameSubmitted(sequence);
            }

            void OnFrameDiscarded(uint64_t sequence) override
            {
                skinningCache.clear();
                instanceCache.clear();
                skinningCacheGraph = 0;
                tsaaRenderer.OnFrameDiscarded(sequence);
            }
            void OnViewDestroyed(ViewId view) override
            {
                tsaaRenderer.OnViewDestroyed(view);
            }
            void OnSceneDestroyed(SceneId scene) override
            {
                tsaaRenderer.OnSceneDestroyed(scene);
            }
            void OnEnabledChanged(bool) override
            {
                skinningCache.clear();
                instanceCache.clear();
                skinningCacheGraph = 0;
                tsaaRenderer.Reset();
            }
            void OnRetired() override
            {
                skinningCache.clear();
                instanceCache.clear();
                skinningCacheGraph = 0;
                materialSchemaCache.Clear();
                highlights.Reset();
                decalRenderer.Reset();
                postProcessRenderer.Reset();
                preparedInfo.reset();
                shadowSampler.Reset(nullptr);
                toneMapShader.Reset(nullptr);
                environmentRenderer.Reset();
                giRenderer.Reset();
                tsaaRenderer.Reset();
                bloomRenderer.Reset();
                transparentRenderer.Reset();
                pointClampSampler.Reset(nullptr);
                toneMapSampler.Reset(nullptr);
            }

        private:
            std::optional<FrameError> ReadViewSettings(const FrameBuildInputs &inputs,
                                                       ViewportId              output,
                                                       SceneViewSettings      &settings,
                                                       SceneEnvironmentInputs &environmentImages) const
            {
                bool settingsFound = false;
                for (const auto &input : inputs.prepared->extensions) {
                    if (input.feature != name) {
                        continue;
                    }
                    if (IsSceneHighlightInput(input) || IsSceneDecalInput(input) || IsScenePostProcessInput(input))
                        continue;
                    if (const auto error = Validate(input)) {
                        return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = error->message};
                    }
                    if (input.outputs.front() != output) {
                        continue;
                    }
                    if (settingsFound) {
                        return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Duplicate scene view settings"};
                    }
                    SceneInput sceneInput;
                    std::memcpy(&sceneInput, input.bytes.data(), sizeof(sceneInput));
                    if (const auto error = ReadSceneSettings(sceneInput, settings))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                    for (size_t i = 0; i < environmentImages.size(); ++i) {
                        if (sceneInput.images[i] != 0u) {
                            environmentImages[i] = input.resources[sceneInput.images[i] - 1];
                        }
                    }
                    settingsFound = true;
                }
                return {};
            }

            static FrameOperationResult BindPerDrawSets(FrameGraphBuildContext                 &context,
                                                        ResolvedRasterDraw                     &resolvedDraw,
                                                        const FrameBindingGroupUse             &set0,
                                                        const FrameBindingGroupUse             &set1,
                                                        SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                        SceneTsaaRenderer::InstanceUploadCache &instanceCache,
                                                        SceneMaterialReflectionCache           &materialSchemaCache,
                                                        const char                             *errorPrefix)
            {
                auto       &draw       = resolvedDraw.draw;
                const auto &reflection = draw.shader->GetReflection();
                const auto  find       = [&](auto slot) {
                    return std::find_if(reflection.resources.begin(), reflection.resources.end(),
                                        [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                };
                const shared::SceneBatchParams batch{.world = resolvedDraw.world};
                const auto                     batchResource = find(shared::SceneBatchBindings::gSceneBatch);
                PassResourceBindings           batchBindings(shared::GetSceneBatchReflection());
                if (batchResource != reflection.resources.end()) {
                    if (const auto result = batchBindings.UniformData(shared::SceneBatchBindings::gSceneBatch, batch, batchResource->type);
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                }
                const auto materialSchema = SceneMaterialSchemaRef(*draw.shader, resolvedDraw.material, materialSchemaCache);
                if (const auto *error = std::get_if<FrameError>(&materialSchema))
                    return *error;
                PassResourceBindings material(*std::get<const ShaderReflection *>(materialSchema));
                if (const auto result = BindSceneMaterial(context, resolvedDraw.material, material); std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                PassResourceBindings surface(shared::GetSceneSurfaceBatchReflection());
                const auto           surfaceResource = find(shared::SceneSurfaceBatchBindings::gSceneSurface);
                if (surfaceResource != reflection.resources.end()) {
                    const shared::SceneSurfaceParams surfaceParams{{static_cast<float>(resolvedDraw.receiveShadow), 0, 0, 0}};
                    if (const auto result = surface.UniformData(shared::SceneSurfaceBatchBindings::gSceneSurface, surfaceParams, surfaceResource->type);
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                }
                PassResourceBindings skinning(shared::GetSkinningBatchReflection());
                if (const auto result = BindSkinning(context, resolvedDraw, skinning, skinningCache); std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                PassResourceBindings instances(shared::GetInstanceBatchReflection());
                if (const auto result = BindInstances(context, resolvedDraw, instances, instanceCache); std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                draw.groups[0] = set0;
                draw.groups[1] = set1;
                constexpr uint32_t          kPerDrawSetMask = (1u << 2) | (1u << 3);
                const PassResourceBindings *perDrawGroups[]{&batchBindings, &material, &surface, &skinning, &instances};
                if (const auto  result = PassResourceBindings::ApplySets(context, draw.shader, kPerDrawSetMask, perDrawGroups, draw.groups);
                    const auto *error  = std::get_if<FrameError>(&result)) {
                    return FrameError{.code = error->code, .message = std::string(errorPrefix) + error->message};
                }
                return FrameOperationComplete{};
            }

            static FrameOperationResult BindDraws(FrameGraphBuildContext                 &context,
                                                  const shared::OpaquePassParams         &params,
                                                  std::span<ResolvedRasterDraw>           draws,
                                                  const PassResourceBindings             &lighting,
                                                  const PassResourceBindings             &environment,
                                                  const PassResourceBindings             &gi,
                                                  SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                  SceneTsaaRenderer::InstanceUploadCache &instanceCache,
                                                  SceneMaterialReflectionCache           &materialSchemaCache,
                                                  SamplerPtr                             &pointClampSampler,
                                                  std::vector<RasterDraw>                &boundDraws)
            {
                struct PassBindings {
                    PassResourceBindings bindings{shared::GetOpaquePassReflection()};
                    bool                 ready = false;
                };
                struct HoistedPassSets {
                    const Shader        *shader = nullptr;
                    FrameBindingGroupUse set0, set1;
                };
                std::array<PassBindings, 2>  passes;
                std::vector<HoistedPassSets> hoistedSets;
                PassResourceBindings         global(shared::GetGlobalBlockReflection());
                const bool                   needsPointSampler = AnyDrawUsesSlot(
                    draws, shared::GlobalBlockBindings::gPointClampSampler.set, shared::GlobalBlockBindings::gPointClampSampler.binding);
                if (const auto result = BindGlobal(context, global, pointClampSampler, needsPointSampler);
                    std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                boundDraws.reserve(draws.size());
                constexpr uint32_t kInvariantSetMask = (1u << 0) | (1u << 1);
                for (auto &resolvedDraw : draws) {
                    const auto &reflection = resolvedDraw.draw.shader->GetReflection();
                    const auto  find       = [&](auto slot) {
                        return std::find_if(reflection.resources.begin(), reflection.resources.end(),
                                            [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                    };
                    auto hoistedIt = std::ranges::find(hoistedSets, resolvedDraw.draw.shader.Get(), &HoistedPassSets::shader);
                    if (hoistedIt == hoistedSets.end()) {
                        const auto passResource = find(shared::OpaquePassBindings::gOpaquePass);
                        const auto passIndex    = static_cast<size_t>(passResource != reflection.resources.end() &&
                                                                   passResource->type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC);
                        auto      &passBindings = passes[passIndex].bindings;
                        auto      &ready        = passes[passIndex].ready;
                        if (passResource != reflection.resources.end() && !ready) {
                            const auto result = passBindings.UniformData(shared::OpaquePassBindings::gOpaquePass, params, passResource->type);
                            if (std::holds_alternative<FrameError>(result)) {
                                return result;
                            }
                            ready = true;
                        }
                        const PassResourceBindings *invariantGroups[]{&global, &passBindings, &lighting, &environment, &gi};
                        FrameBindingGroups          groups{};
                        if (const auto  result = PassResourceBindings::ApplySets(context, resolvedDraw.draw.shader, kInvariantSetMask, invariantGroups, groups);
                            const auto *error  = std::get_if<FrameError>(&result)) {
                            return FrameError{.code = error->code, .message = "Shader does not match the scene pass declarations: " + error->message};
                        }
                        hoistedSets.push_back({resolvedDraw.draw.shader.Get(), std::move(groups[0]), std::move(groups[1])});
                        hoistedIt = hoistedSets.end() - 1;
                    }
                    if (const auto result = BindPerDrawSets(context, resolvedDraw, hoistedIt->set0, hoistedIt->set1, skinningCache, instanceCache,
                                                            materialSchemaCache, "Shader does not match the scene pass declarations: ");
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    boundDraws.push_back(std::move(resolvedDraw.draw));
                }
                return FrameOperationComplete{};
            }

            FrameOperationResult BindTransparentDraws(FrameGraphBuildContext                 &context,
                                                      const shared::TransparentPassParams    &transparentParams,
                                                      const shared::OpaquePassParams         &opaqueParams,
                                                      std::span<ResolvedRasterDraw>           draws,
                                                      GraphImageHandle                        sceneColor,
                                                      GraphImageHandle                        sceneDepth,
                                                      const PassResourceBindings             &lighting,
                                                      const PassResourceBindings             &environment,
                                                      const PassResourceBindings             &gi,
                                                      SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                      SceneTsaaRenderer::InstanceUploadCache &instanceCache,
                                                      SceneMaterialReflectionCache           &materialSchemaCache,
                                                      std::vector<RasterDraw>                &boundDraws)
            {
                SamplerPtr colorSampler;
                if (AnyDrawUsesSlot(draws, shared::TransparentPassBindings::gSceneColorSampler.set,
                                    shared::TransparentPassBindings::gSceneColorSampler.binding)) {
                    const auto colorSamplerResult = transparentRenderer.EnsureColorSampler(context);
                    if (const auto *error = std::get_if<FrameError>(&colorSamplerResult))
                        return *error;
                    colorSampler = std::get<SamplerPtr>(colorSamplerResult);
                }

                struct HoistedPassSets {
                    const Shader        *shader = nullptr;
                    FrameBindingGroupUse set0, set1;
                };
                std::vector<HoistedPassSets> hoistedSets;
                PassResourceBindings         global(shared::GetGlobalBlockReflection());
                const bool                   needsPointSampler = AnyDrawUsesSlot(
                    draws, shared::GlobalBlockBindings::gPointClampSampler.set, shared::GlobalBlockBindings::gPointClampSampler.binding);
                if (const auto result = BindGlobal(context, global, pointClampSampler, needsPointSampler);
                    std::holds_alternative<FrameError>(result))
                    return result;

                boundDraws.reserve(draws.size());
                constexpr uint32_t kInvariantSetMask = (1u << 0) | (1u << 1);

                for (auto &resolvedDraw : draws) {
                    const auto &reflection = resolvedDraw.draw.shader->GetReflection();
                    const auto  find       = [&](auto slot) {
                        return std::find_if(reflection.resources.begin(), reflection.resources.end(),
                                            [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                    };
                    auto hoistedIt = std::ranges::find(hoistedSets, resolvedDraw.draw.shader.Get(), &HoistedPassSets::shader);
                    if (hoistedIt == hoistedSets.end()) {
                        PassResourceBindings passBindings(shared::GetTransparentPassReflection());
                        PassResourceBindings opaqueFallback(shared::GetOpaquePassReflection());
                        const auto           slot0 = find(shared::TransparentPassBindings::gTransparentPass);
                        const bool           usesOpaqueSlot0 =
                            slot0 != reflection.resources.end() && slot0->name == shared::GetOpaquePassReflection().resources.front().name;
                        if (slot0 != reflection.resources.end()) {
                            if (usesOpaqueSlot0) {
                                if (const auto result = opaqueFallback.UniformData(shared::OpaquePassBindings::gOpaquePass, opaqueParams, slot0->type);
                                    std::holds_alternative<FrameError>(result))
                                    return result;
                            } else {
                                if (const auto result =
                                        passBindings.UniformData(shared::TransparentPassBindings::gTransparentPass, transparentParams, slot0->type);
                                    std::holds_alternative<FrameError>(result))
                                    return result;
                            }
                        }
                        if (sceneColor.graph != 0 && find(shared::TransparentPassBindings::gSceneColor) != reflection.resources.end()) {
                            if (const auto result = passBindings.Image(shared::TransparentPassBindings::gSceneColor, sceneColor);
                                std::holds_alternative<FrameError>(result))
                                return result;
                        }
                        if (sceneDepth.graph != 0 && find(shared::TransparentPassBindings::gSceneDepth) != reflection.resources.end()) {
                            if (const auto result = passBindings.Image(shared::TransparentPassBindings::gSceneDepth, sceneDepth);
                                std::holds_alternative<FrameError>(result))
                                return result;
                        }
                        if (find(shared::TransparentPassBindings::gSceneColorSampler) != reflection.resources.end()) {
                            if (const auto result = passBindings.Sampler(shared::TransparentPassBindings::gSceneColorSampler, colorSampler);
                                std::holds_alternative<FrameError>(result))
                                return result;
                        }
                        const PassResourceBindings *passGroup = usesOpaqueSlot0 ? &opaqueFallback : &passBindings;
                        const PassResourceBindings *invariantGroups[]{&global, passGroup, &lighting, &environment, &gi};
                        FrameBindingGroups          groups{};
                        if (const auto  result = PassResourceBindings::ApplySets(context, resolvedDraw.draw.shader, kInvariantSetMask, invariantGroups, groups);
                            const auto *error  = std::get_if<FrameError>(&result)) {
                            return FrameError{.code = error->code, .message = "Transparent shader does not match pass declarations: " + error->message};
                        }
                        hoistedSets.push_back({resolvedDraw.draw.shader.Get(), std::move(groups[0]), std::move(groups[1])});
                        hoistedIt = hoistedSets.end() - 1;
                    }
                    if (const auto result = BindPerDrawSets(context, resolvedDraw, hoistedIt->set0, hoistedIt->set1, skinningCache, instanceCache,
                                                            materialSchemaCache, "Transparent shader does not match draw declarations: ");
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    boundDraws.push_back(std::move(resolvedDraw.draw));
                }
                return FrameOperationComplete{};
            }

            FrameOperationResult
            ToneMap(FrameGraphBuildContext &context, const FrameRenderTarget &target, GraphImageHandle color, const SceneViewSettings &settings)
            {
                if (!toneMapShader)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "ToneMap program was not prepared before graph construction"};
                if (!toneMapSampler) {
                    Sampler::Descriptor desc;
                    desc.minFilter    = desc.magFilter = Filter::NEAREST;
                    desc.mipmapMode   = MipFilter::NEAREST;
                    desc.addressModeU = desc.addressModeV = desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
                    const auto created                                        = context.CreateSampler(desc);
                    if (const auto *error = std::get_if<FrameError>(&created)) {
                        return *error;
                    }
                    toneMapSampler = std::get<SamplerPtr>(created);
                }
                const auto                  format = target.output.format;
                const bool                  srgb   = format == PixelFormat::RGBA8_SRGB || format == PixelFormat::BGRA8_SRGB;
                const shared::ToneMapParams params{static_cast<uint32_t>(settings.toneMap),
                                                   {1.f / static_cast<float>(target.output.extent.width),
                                                    1.f / static_cast<float>(target.output.extent.height), SceneExposureLog2(settings),
                                                    srgb ? 0.f : 1.f}};
                PassResourceBindings        bindings(shared::GetToneMapPassReflection());
                auto                        result = bindings.UniformData(shared::ToneMapPassBindings::gToneMap, params);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                result = bindings.Image(shared::ToneMapPassBindings::gHdrColor, color);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                result = bindings.Sampler(shared::ToneMapPassBindings::gHdrSampler, toneMapSampler);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                RasterDraw draw;
                draw.shader              = toneMapShader;
                draw.command.vertexCount = 3;
                draw.scissor.extent      = target.output.extent;
                const PassResourceBindings *groups[]{&bindings};
                result = PassResourceBindings::Apply(context, draw, groups);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                FrameRasterPass pass;
                pass.color        = target.color;
                pass.profileLabel = "scene.tonemap";
                pass.draws.push_back(std::move(draw));
                return context.Fullscreen(std::move(pass));
            }
            static FrameOperationResult BindShadowDraws(FrameGraphBuildContext                 &context,
                                                        std::span<ResolvedRasterDraw>           casters,
                                                        const Matrix4                          &projection,
                                                        bool                                    enableDepthPancaking,
                                                        SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                        SceneTsaaRenderer::InstanceUploadCache &instanceCache,
                                                        SceneMaterialReflectionCache           &materialSchemaCache,
                                                        SamplerPtr                             &pointClampSampler,
                                                        std::vector<RasterDraw>                &draws)
            {
                struct HoistedPassSets {
                    const Shader        *shader = nullptr;
                    FrameBindingGroupUse set0, set1;
                };
                std::vector<HoistedPassSets> hoistedSets;
                PassResourceBindings         pass(shared::GetShadowPassReflection());
                PassResourceBindings         global(shared::GetGlobalBlockReflection());
                const bool                   needsPointSampler = AnyDrawUsesSlot(
                    casters, shared::GlobalBlockBindings::gPointClampSampler.set, shared::GlobalBlockBindings::gPointClampSampler.binding);
                if (const auto result = BindGlobal(context, global, pointClampSampler, needsPointSampler);
                    std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                const shared::ShadowPassParams shadowParams{
                    .lightViewProjection = projection,
                    .shadowDepthParams   = {enableDepthPancaking ? 1.f : 0.f, 0.f, 0.f, 0.f},
                };
                const auto written = pass.UniformData(shared::ShadowPassBindings::gShadowPass, shadowParams);
                if (std::holds_alternative<FrameError>(written)) {
                    return written;
                }
                constexpr uint32_t kInvariantSetMask = (1u << 0) | (1u << 1);
                constexpr uint32_t kPerDrawSetMask   = (1u << 2) | (1u << 3);
                const PassResourceBindings *invariantGroups[]{&global, &pass};
                draws.reserve(draws.size() + casters.size());
                for (auto &caster : casters) {
                    auto &draw      = caster.draw;
                    auto  hoistedIt = std::ranges::find(hoistedSets, draw.shader.Get(), &HoistedPassSets::shader);
                    if (hoistedIt == hoistedSets.end()) {
                        FrameBindingGroups groups{};
                        if (const auto applied = PassResourceBindings::ApplySets(context, draw.shader, kInvariantSetMask, invariantGroups, groups);
                            std::holds_alternative<FrameError>(applied)) {
                            return applied;
                        }
                        hoistedSets.push_back({draw.shader.Get(), std::move(groups[0]), std::move(groups[1])});
                        hoistedIt = hoistedSets.end() - 1;
                    }
                    PassResourceBindings batch(shared::GetSceneBatchReflection());
                    const auto result = batch.UniformData(shared::SceneBatchBindings::gSceneBatch, shared::SceneBatchParams{.world = caster.world});
                    if (std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    const auto materialSchema = SceneMaterialSchemaRef(*draw.shader, caster.material, materialSchemaCache);
                    if (const auto *error = std::get_if<FrameError>(&materialSchema))
                        return *error;
                    PassResourceBindings material(*std::get<const ShaderReflection *>(materialSchema));
                    if (const auto result = BindSceneMaterial(context, caster.material, material); std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    PassResourceBindings skinning(shared::GetSkinningBatchReflection());
                    if (const auto result = BindSkinning(context, caster, skinning, skinningCache); std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    PassResourceBindings instances(shared::GetInstanceBatchReflection());
                    if (const auto result = BindInstances(context, caster, instances, instanceCache); std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    draw.groups[0] = hoistedIt->set0;
                    draw.groups[1] = hoistedIt->set1;
                    const PassResourceBindings *perDrawGroups[]{&batch, &material, &skinning, &instances};
                    const auto                  applied = PassResourceBindings::ApplySets(context, draw.shader, kPerDrawSetMask, perDrawGroups, draw.groups);
                    if (std::holds_alternative<FrameError>(applied)) {
                        return applied;
                    }
                    draws.push_back(std::move(draw));
                }
                return FrameOperationComplete{};
            }
            const GlobalVariantLayout &PipelineLayout()
            {
                if (!pipelineReady) {
                    pipelineReady = (shaders.mode == ShaderResourceMode::PRODUCTS && shaders.products)
                                        ? pipelineLayout.LoadPublished(*shaders.products, &pipelineError)
                                        : pipelineLayout.Load(*shaders.sources, "aurora/config/pipeline_variants.slang", &pipelineError);
                }
                return pipelineLayout;
            }
            ShaderVariant PipelineValues(const SceneViewSettings      &settings,
                                         const SceneEnvironmentInputs &environment,
                                         const PreparedViewData       &view,
                                         bool                          dynamicSky)
            {
                bool shadows = false;
                if (!view.shadowCasters.empty()) {
                    shadows = std::ranges::any_of(view.lights, [](const PreparedPointLight &source) {
                        return source.light.kind == RenderLightKind::DIRECTIONAL && source.light.castShadow;
                    });
                }
                const bool ibl = settings.environmentEnabled &&
                                 (dynamicSky || (std::ranges::any_of(environment, [](const auto &image) { return image.has_value(); }) &&
                                                 settings.environmentIntensity > 0));
                ShaderVariant values;
                for (const auto &entry : PipelineLayout().schema.entries) {
                    uint32_t value = entry.defaultValue;
                    if (entry.key == Name("SHADOWS")) {
                        value = shadows ? 1u : 0u;
                    } else if (entry.key == Name("IBL")) {
                        value = ibl ? 1u : 0u;
                    }
                    if (value != entry.defaultValue) {
                        values.entries.push_back({entry.key, value});
                    }
                }
                return values;
            }
            FrameOperationResult BuildLighting(FrameGraphBuildContext &context,
                                               const PreparedViewData &view,
                                               API                     backend,
                                               PassResourceBindings   &bindings,
                                               const ShaderVariant    &pipelineValues)
            {
                shared::SceneLightingParams params{};
                params.shadowViewProjection0    = RenderIdentityMatrix();
                params.shadowViewProjection1    = RenderIdentityMatrix();
                params.shadowViewProjection2    = RenderIdentityMatrix();
                params.shadowViewProjection3    = RenderIdentityMatrix();
                params.shadowCascadeSplits      = {25.f, 80.f, 250.f, 600.f};
                params.shadowCascadeTexelSizes  = {0.05f, 0.15f, 0.4f, 1.0f};
                params.shadowCascadeDepthRanges = {50.f, 100.f, 200.f, 400.f};
                params.shadowControl            = {0.f, 0.5f, backend == API::VULKAN ? 1.f : -1.f, 1.5f};
                params.shadowParams             = {1.5f, 0.10f, 0.15f, 4.f};
                params.shadowCameraForward      = {0.f, 0.f, -1.f, 600.f};

                ClusteredLightBuffers    clustered;
                ClusteredLightGridConfig clusterConfig{};
                std::string              clusterError;
                if (!BuildLightClusters(view, clusterConfig, clustered, params, clusterError)) {
                    return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = std::move(clusterError)};
                }
                std::optional<ShadowCascadePlan> shadowPlan;
                if (clustered.shadowLightIndex != 0) {
                    const auto cascades = BuildDirectionalShadowCascades(view, clustered.shadowLight);
                    if (const auto *error = std::get_if<FrameError>(&cascades)) {
                        return *error;
                    }
                    shadowPlan                      = std::get<ShadowCascadePlan>(cascades);
                    const auto &csm                 = *shadowPlan;
                    params.shadowControl            = {static_cast<float>(clustered.shadowLightIndex), csm.depthBiasTexels,
                                                       backend == API::VULKAN ? 1.f : -1.f, csm.normalBiasTexels};
                    params.shadowParams             = {csm.slopeBiasScale, csm.transitionFraction, csm.fadeFraction,
                                                       static_cast<float>(csm.cascadeCount)};
                    params.shadowCameraForward      = {csm.cameraForward.x, csm.cameraForward.y, csm.cameraForward.z, csm.maxShadowDistance};
                    params.shadowCascadeSplits      = csm.splits;
                    params.shadowCascadeTexelSizes  = csm.texelSizes;
                    params.shadowCascadeDepthRanges = csm.depthRanges;
                    params.shadowViewProjection0    = csm.cascades[0].projection;
                    params.shadowViewProjection1    = csm.cascades[1].projection;
                    params.shadowViewProjection2    = csm.cascades[2].projection;
                    params.shadowViewProjection3    = csm.cascades[3].projection;
                }
                constexpr uint32_t kCascadeCount = ShadowCascadePlan::MAX_CASCADES;
                const uint32_t     resolution    = shadowPlan ? shadowPlan->resolution : 1u;
                Image::Descriptor  desc;
                desc.format      = PixelFormat::D32;
                desc.extent      = {.width = resolution, .height = resolution, .depth = 1};
                desc.arrayLayers = kCascadeCount;
                desc.usage       = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
                const auto image = context.CreateImage(desc);
                if (const auto *error = std::get_if<FrameError>(&image)) {
                    return *error;
                }
                const auto shadowHandle = std::get<GraphImageHandle>(image);
                const auto clearCascade = [&](uint32_t layer) -> FrameOperationResult {
                    ClearImagePass clear;
                    clear.image        = shadowHandle;
                    clear.range        = {0, 1, layer, 1};
                    clear.depth        = 1.f;
                    clear.profileLabel = "scene.shadow.clear";
                    return context.ClearImage(std::move(clear));
                };
                if (shadowPlan) {
                    auto resolved =
                        context.ResolveDraws(Name("shadow"), {.offset = {.x = 0, .y = 0}, .extent = {.width = resolution, .height = resolution}},
                                             PreparedDrawList::SHADOW_CASTERS, &pipelineValues);
                    if (const auto *error = std::get_if<FrameError>(&resolved)) {
                        return *error;
                    }
                    const auto &baseCasters = std::get<std::vector<ResolvedRasterDraw>>(resolved);
                    std::vector<ResolvedRasterDraw> cascadeCasters;
                    cascadeCasters.reserve(baseCasters.size());
                    for (uint32_t c = 0; c < kCascadeCount; ++c) {
                        cascadeCasters.clear();
                        if (c < shadowPlan->cascadeCount && shadowPlan->cascades[c].hasCasters) {
                            for (const auto &caster : baseCasters) {
                                if (!caster.worldBounds || CasterIntersectsShadowCascade(*shadowPlan, c, *caster.worldBounds)) {
                                    cascadeCasters.push_back(caster);
                                }
                            }
                        }
                        if (cascadeCasters.empty()) {
                            if (const auto cleared = clearCascade(c); std::holds_alternative<FrameError>(cleared)) {
                                return cleared;
                            }
                            continue;
                        }
                        FrameRasterPass shadow;
                        shadow.depth        = RasterDepthAttachment{.image = shadowHandle, .view = {.mip = 0, .layer = c}};
                        shadow.profileLabel = "scene.shadow.csm";
                        if (const auto result = BindShadowDraws(context, cascadeCasters, shadowPlan->cascades[c].projection, true, skinningCache,
                                                                instanceCache, materialSchemaCache, pointClampSampler, shadow.draws);
                            std::holds_alternative<FrameError>(result)) {
                            return result;
                        }
                        const auto raster = context.Raster(std::move(shadow));
                        if (std::holds_alternative<FrameError>(raster)) {
                            return raster;
                        }
                    }
                } else {
                    for (uint32_t c = 0; c < kCascadeCount; ++c) {
                        if (const auto cleared = clearCascade(c); std::holds_alternative<FrameError>(cleared)) {
                            return cleared;
                        }
                    }
                }
                if (!shadowSampler) {
                    Sampler::Descriptor sampler;
                    sampler.minFilter = sampler.magFilter = Filter::NEAREST;
                    sampler.mipmapMode                    = MipFilter::NEAREST;
                    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = WrapMode::CLAMP_TO_EDGE;
                    const auto created                                                 = context.CreateSampler(sampler);
                    if (const auto *error = std::get_if<FrameError>(&created)) {
                        return *error;
                    }
                    shadowSampler = std::get<SamplerPtr>(created);
                }
                const auto written = bindings.UniformData(shared::SceneLightingPassBindings::gSceneLighting, params);
                if (std::holds_alternative<FrameError>(written)) {
                    return written;
                }
                const auto bound = bindings.Image(shared::SceneLightingPassBindings::gShadowImage, shadowHandle,
                                                  RasterImageView{.type = ImageViewType::VIEW_2D_ARRAY, .baseMip = 0, .mipCount = 1, .baseLayer = 0, .layerCount = kCascadeCount});
                if (std::holds_alternative<FrameError>(bound)) {
                    return bound;
                }
                if (const auto res = bindings.Sampler(shared::SceneLightingPassBindings::gShadowSampler, shadowSampler);
                    std::holds_alternative<FrameError>(res)) {
                    return res;
                }
                const auto uploadStorage = [&](const auto &slot, const std::vector<Vector4> &data) -> FrameOperationResult {
                    auto uploaded = context.Upload(std::as_bytes(std::span{data}), BufferUsageFlagBit::STORAGE);
                    if (const auto *error = std::get_if<FrameError>(&uploaded)) {
                        return *error;
                    }
                    return bindings.Storage(slot, std::get<RasterBufferRange>(uploaded));
                };
                if (const auto res = uploadStorage(shared::SceneLightingPassBindings::gSceneLights, clustered.lights);
                    std::holds_alternative<FrameError>(res)) {
                    return res;
                }
                return uploadStorage(shared::SceneLightingPassBindings::gLightClusters, clustered.clusters);
            }
            Name                      name;
            ShaderResources           shaders;
            SamplerPtr                shadowSampler;
            SamplerPtr                        pointClampSampler;
            ShaderPtr                         toneMapShader;
            std::optional<RendererInfo>       preparedInfo;
            SamplerPtr                        toneMapSampler;
            SceneEnvironmentRenderer          environmentRenderer;
            SceneHighlightRenderer            highlights;
            SceneDecalRenderer                decalRenderer;
            ScenePostProcessRenderer          postProcessRenderer;
            SceneGiRenderer                   giRenderer;
            SceneTsaaRenderer                 tsaaRenderer;
            SceneBloomRenderer                bloomRenderer;
            SceneTransparentRenderer          transparentRenderer;
            DeviceFrameLease                       skinningCacheLease{};
            uint64_t                               skinningCacheGraph = 0;
            SceneTsaaRenderer::SkinningUploadCache skinningCache;
            SceneTsaaRenderer::InstanceUploadCache instanceCache;
            SceneMaterialReflectionCache           materialSchemaCache;
            GlobalVariantLayout                    pipelineLayout;
            bool                              pipelineReady = false;
            std::string                       pipelineError;
        };
    } // namespace

    std::optional<RendererError> ValidateSceneExposure(const SceneViewSettings &settings)
    {
        if (const auto error = ValidateSceneTsaa(settings.tsaa))
            return error;
        if (settings.tsaa.mode != SceneTsaaMode::NONE && !settings.hdr)
            return RendererError{RendererErrorCode::UNSUPPORTED, "TSAA requires HDR scene rendering"};
        if (const auto error = ValidateSceneBloom(settings.bloom))
            return error;
        if (settings.bloom.enabled && !settings.hdr)
            return RendererError{RendererErrorCode::UNSUPPORTED, "Bloom requires HDR scene rendering"};
        if (settings.environmentEnabled > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene environment lighting flag must be zero or one"};
        if (settings.referenceMedium > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene reference medium flag must be zero or one"};
        if (settings.atmosphereMultipleScattering > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene atmosphere multiple scattering flag must be zero or one"};
        if (settings.cloudMultipleScattering > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene cloud multiple scattering flag must be zero or one"};
        for (uint32_t channel = 0; channel < 3; ++channel)
            if (!std::isfinite(settings.groundAlbedo[channel]) || settings.groundAlbedo[channel] < 0.f || settings.groundAlbedo[channel] > 1.f)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene ground albedo must be finite and between zero and one"};
        const float maximum = settings.exposureMode == RenderExposureMode::EV100 ? 32.f : 16.f;
        if (settings.hdr > 1 || settings.exposureMode >= RenderExposureMode::END || !std::isfinite(settings.exposure) || settings.exposure < -16.f ||
            settings.exposure > maximum || (settings.exposureMode == RenderExposureMode::EV100 && !settings.hdr) ||
            !std::isfinite(settings.lensTransmittance) || settings.lensTransmittance < 0.01f || settings.lensTransmittance > 1.f ||
            settings.toneMap >= RenderToneMapMode::END || (settings.toneMap != RenderToneMapMode::REINHARD && !settings.hdr))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid scene exposure mode, range or HDR state"};
        return {};
    }
    float SceneExposureLog2(const SceneViewSettings &settings)
    {
        return settings.exposureMode == RenderExposureMode::EV100
                   ? std::log2(PHYSICAL_LUMINANCE_SCALE * settings.lensTransmittance / 0.78f) - settings.exposure
                   : settings.exposure;
    }
    std::vector<ShaderVariant> ScenePipelineRequests(const ShaderVariantSchema &schema)
    {
        const std::array           requested{std::array{0u, 0u}, std::array{1u, 0u}, std::array{0u, 1u}, std::array{1u, 1u}};
        std::vector<ShaderVariant> result;
        for (const auto &request : requested) {
            ShaderVariant values;
            for (size_t i = 0; i < 2; ++i) {
                const auto *entry = schema.FindEntry(Name(i == 0 ? "SHADOWS" : "IBL"));
                if (entry && request[i] != entry->defaultValue)
                    values.entries.push_back({entry->key, request[i], entry->type});
            }
            if (std::ranges::none_of(result, [&](const auto &existing) { return existing.entries == values.entries; }))
                result.push_back(std::move(values));
        }
        return result;
    }
    std::shared_ptr<IFrameGraphFeature>
    CreateSceneRenderFeature(Name name, ShaderResources shaders, const SceneEnvironmentQuality &quality)
    {
        return std::make_shared<SceneRenderFeature>(name, std::move(shaders), quality);
    }
    std::shared_ptr<IFrameGraphFeature>
    CreateSceneRenderFeature(Name name, std::shared_ptr<ShaderFileSystem> sources, FileSystemPtr products, const SceneEnvironmentQuality &quality)
    {
        ShaderResources resources;
        resources.mode     = products ? ShaderResourceMode::PRODUCTS : ShaderResourceMode::DEVELOPMENT;
        resources.sources  = std::move(sources);
        resources.products = std::move(products);
        return CreateSceneRenderFeature(name, std::move(resources), quality);
    }
    std::optional<RendererError>
    RegisterScenePass(FramePacket &packet, RenderFeatureId id, ShaderResources shaders, const SceneEnvironmentQuality &quality)
    {
        if (!id.IsValid())
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene pass registration requires a feature ID"};
        if (const auto error = ValidateSceneEnvironmentQuality(quality))
            return error;
        const Name name("aurora.scene");
        packet.featureCommands.push_back(RegisterRenderFeature{id, name, CreateSceneRenderFeature(name, std::move(shaders), quality)});
        return {};
    }
    std::optional<RendererError>
    RegisterScenePass(FramePacket &packet, RenderFeatureId id, std::shared_ptr<ShaderFileSystem> sources, FileSystemPtr products)
    {
        return RegisterScenePass(packet, id, std::move(sources), std::move(products), {});
    }
    std::optional<RendererError> RegisterScenePass(FramePacket                      &packet,
                                                   RenderFeatureId                   id,
                                                   std::shared_ptr<ShaderFileSystem> sources,
                                                   FileSystemPtr                     products,
                                                   const SceneEnvironmentQuality    &quality)
    {
        ShaderResources resources;
        resources.mode     = products ? ShaderResourceMode::PRODUCTS : ShaderResourceMode::DEVELOPMENT;
        resources.sources  = std::move(sources);
        resources.products = std::move(products);
        return RegisterScenePass(packet, id, std::move(resources), quality);
    }
    FrameExtensionPayload
    SceneViewInput(Name feature, ViewportId output, const SceneViewSettings &settings, const SceneEnvironmentInputs &environment)
    {
        FrameExtensionPayload payload;
        payload.feature                      = feature;
        payload.outputs                      = {output};
        payload.requireSceneGeometry         = settings.gi.enabled;
        payload.conservativeRasterVisibility = settings.tsaa.mode == SceneTsaaMode::TSAA;
        SceneInput input{.hdr                          = settings.hdr,
                         .exposure                     = settings.exposure,
                         .environmentIntensity         = settings.environmentIntensity,
                         .exposureMode                 = settings.exposureMode,
                         .referenceMedium              = settings.referenceMedium,
                         .lensTransmittance            = settings.lensTransmittance,
                         .toneMap                      = settings.toneMap,
                         .atmosphereMultipleScattering = settings.atmosphereMultipleScattering,
                         .cloudMultipleScattering      = settings.cloudMultipleScattering,
                         .groundAlbedo                 = settings.groundAlbedo,
                         .environmentEnabled           = settings.environmentEnabled,
                         .gi                           = settings.gi,
                         .bloomEnabled                 = settings.bloom.enabled ? 1u : 0u,
                         .bloomThreshold               = settings.bloom.threshold,
                         .bloomSoftKnee                = settings.bloom.softKnee,
                         .bloomIntensity               = settings.bloom.intensity,
                         .bloomScatter                 = settings.bloom.scatter,
                         .bloomClamp                   = settings.bloom.clamp,
                         .bloomAnamorphicRatio         = settings.bloom.anamorphicRatio,
                         .bloomAnamorphicTint          = settings.bloom.anamorphicTint,
                         .tsaaMode                     = static_cast<uint32_t>(settings.tsaa.mode),
                         .historyWeight                = settings.tsaa.historyWeight,
                         .varianceGamma                = settings.tsaa.varianceGamma,
                         .sharpen                      = settings.tsaa.sharpen,
                         .tsaaDebug                    = static_cast<uint32_t>(settings.tsaa.debug),
                         .statistics                   = settings.tsaa.statistics ? 1u : 0u};
        for (size_t i = 0; i < environment.size(); ++i) {
            if (environment[i]) {
                payload.resources.push_back(*environment[i]);
                input.images[i] = static_cast<uint32_t>(payload.resources.size());
            }
        }
        payload.bytes.resize(sizeof(input));
        std::memcpy(payload.bytes.data(), &input, sizeof(input));
        return payload;
    }
} // namespace sky::aurora
