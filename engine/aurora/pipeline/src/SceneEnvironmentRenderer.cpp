//
// Created on 2026/11/14.
//
#include "SceneEnvironmentRenderer.h"

#include "SceneEnvironmentPass.h"
#include "SceneSkyProbePass.h"
#include <algorithm>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <string>
#include <utility>

namespace sky::aurora {
    namespace {
        bool HasIncidentLight(const SceneVolume &volume)
        {
            return std::max({volume.sunRadiance.x, volume.sunRadiance.y, volume.sunRadiance.z, volume.moonRadiance.x, volume.moonRadiance.y,
                             volume.moonRadiance.z}) > 0.f;
        }
        bool UsesAtmosphereMultipleScattering(const std::optional<SceneHeightFog> &medium)
        {
            if (!medium)
                return false;
            const auto &volume = medium->volume;
            return volume.steps && volume.atmosphereMultipleScattering &&
                   (volume.rayleigh.Dot(volume.rayleigh) > 0.f || volume.mieScattering > 0.f) && HasIncidentLight(volume);
        }
        bool UsesCloudScattering(const std::optional<SceneHeightFog> &medium)
        {
            if (!medium)
                return false;
            const auto &volume     = medium->volume;
            const auto  scattering = volume.cloudColor * volume.cloudAlbedo;
            return volume.steps && volume.cloudCoverage > 0.f && volume.cloudExtinction > 0.f &&
                   std::max({scattering.x, scattering.y, scattering.z}) > 0.f &&
                   (volume.cloudMultipleScattering || std::max({volume.groundAlbedo.x, volume.groundAlbedo.y, volume.groundAlbedo.z}) > 0.f) &&
                   HasIncidentLight(volume);
        }
    } // namespace
    std::optional<RendererError> ValidateSceneEnvironmentQuality(const SceneEnvironmentQuality &quality)
    {
        for (const auto extent : {quality.transmittanceExtent, quality.atmosphereIncidentExtent, quality.cloudOpticalDepthExtent,
                                  quality.cloudScatteringExtent, quality.skyExtent, quality.diffuseExtent, quality.brdfExtent}) {
            if (extent.width < 2 || extent.height < 2 || extent.width > SceneEnvironmentQuality::MAX_IMAGE_DIMENSION ||
                extent.height > SceneEnvironmentQuality::MAX_IMAGE_DIMENSION)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Environment quality image dimensions are outside the supported budget"};
        }
        if (quality.cloudScatteringExtent.height < 3 || quality.skyExtent.width != 2 * quality.skyExtent.height ||
            quality.diffuseExtent.width != 2 * quality.diffuseExtent.height || quality.specularMipLevels < 2 || quality.specularMipLevels > 31 ||
            (quality.skyExtent.width >> (quality.specularMipLevels - 1)) < 4 || (quality.skyExtent.height >> (quality.specularMipLevels - 1)) < 2)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Environment quality must preserve LUT endpoints and both sky hemispheres"};
        for (const auto samples : {quality.transmittanceSamples, quality.atmosphereIncidentSamples, quality.diffuseSamples, quality.specularSamples,
                                   quality.brdfSamples}) {
            if (!samples || samples > SceneEnvironmentQuality::MAX_INTEGRATION_SAMPLES)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT,
                                     "Environment quality integration sample count is outside the supported budget"};
        }
        for (const auto count : {quality.lookupCacheEntries, quality.brdfCacheEntries}) {
            if (!count || count > SceneEnvironmentQuality::MAX_CACHE_ENTRIES)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Environment quality cache capacity is outside the supported budget"};
        }
        if (!quality.medium.resolutionDivisor || quality.medium.resolutionDivisor > SceneEnvironmentQuality::MAX_RESOLUTION_DIVISOR)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Environment integration divisor is outside the supported budget"};
        for (const auto tolerance :
             {quality.medium.continuityRelativeTolerance, quality.medium.depthRelativeTolerance, quality.medium.opticalDepthTolerance}) {
            if (!std::isfinite(tolerance) || tolerance <= 0.f || tolerance > 1.f)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Environment reconstruction tolerance must be finite and in (0, 1]"};
        }
        return {};
    }

    uint32_t SceneEnvironmentRenderer::SampleCount(Program program) const
    {
        switch (program) {
        case Program::ATMOSPHERE_TRANSMITTANCE: return quality.transmittanceSamples;
        case Program::ATMOSPHERE_INCIDENT: return quality.atmosphereIncidentSamples;
        case Program::DIFFUSE: return quality.diffuseSamples;
        case Program::SPECULAR: return quality.specularSamples;
        case Program::BRDF: return quality.brdfSamples;
        default: return 0;
        }
    }

    SceneEnvironmentRenderer::LookupKey SceneEnvironmentRenderer::MakeLookupKey(Lookup lookup, const SceneVolume &v) const
    {
        // Keys follow producer inputs; view/light intensity/fog are applied when sampling the unit-radiance LUTs.
        if (lookup == Lookup::CLOUD_SCATTERING) {
            const auto albedo = v.cloudColor * v.cloudAlbedo;
            return {v.cloudAnisotropy, albedo.x, albedo.y, albedo.z, v.cloudMultipleScattering ? 1.f : 0.f};
        }
        if (lookup == Lookup::CLOUD_OPTICAL_DEPTH) {
            return {v.planetRadius,
                    float(v.lightSteps),
                    v.cloudBase,
                    v.cloudThickness,
                    v.cloudScale,
                    v.cloudCoverage,
                    v.cloudExtinction,
                    v.cloudEdge,
                    v.cloudOffset.x,
                    v.cloudOffset.y,
                    v.lightingCacheOrigin.x,
                    v.lightingCacheOrigin.y,
                    v.lightingCacheOrigin.z,
                    v.sunDirection.x,
                    v.sunDirection.y,
                    v.sunDirection.z,
                    v.moonDirection.x,
                    v.moonDirection.y,
                    v.moonDirection.z,
                    std::max({v.sunRadiance.x, v.sunRadiance.y, v.sunRadiance.z}) > 0.f ? 1.f : 0.f,
                    std::max({v.moonRadiance.x, v.moonRadiance.y, v.moonRadiance.z}) > 0.f ? 1.f : 0.f,
                    float(quality.cloudOpticalDepthExtent.width),
                    float(quality.cloudOpticalDepthExtent.height)};
        }
        return {v.rayleigh.x,
                v.rayleigh.y,
                v.rayleigh.z,
                v.rayleighHeight,
                v.mieScattering,
                v.mieAbsorption,
                v.mieHeight,
                v.planetRadius,
                v.atmosphereHeight,
                lookup == Lookup::ATMOSPHERE_INCIDENT ? float(v.lightSteps) : 0.f,
                float(quality.transmittanceSamples),
                float(quality.transmittanceExtent.width),
                float(quality.transmittanceExtent.height),
                lookup == Lookup::ATMOSPHERE_INCIDENT ? float(quality.atmosphereIncidentSamples) : 0.f};
    }

    std::variant<FrameError, SceneEnvironmentRenderer::CachedImageUse> SceneEnvironmentRenderer::AcquireCachedImage(
        FrameGraphBuildContext &context, Program program, const LookupKey &key, const Image::Descriptor &descriptor)
    {
        auto      &entries = cachedImages[static_cast<uint32_t>(program)];
        const auto found   = std::find_if(entries.begin(), entries.end(),
                                          [&](const auto &entry) { return entry.key == key && IsSameImageStorage(entry.descriptor, descriptor); });
        if (found == entries.end()) {
            auto created = context.CreatePersistentImage(descriptor);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            const size_t capacity = program == Program::BRDF ? quality.brdfCacheEntries : quality.lookupCacheEntries;
            if (entries.size() >= capacity)
                entries.erase(entries.begin());
            entries.push_back({key, descriptor, std::move(std::get<FramePersistentImage>(created))});
        } else {
            std::rotate(found, found + 1, entries.end());
        }
        auto      &entry    = entries.back();
        const auto imported = context.ImportPersistentImage(entry.resource);
        if (const auto *error = std::get_if<FrameError>(&imported))
            return *error;
        const auto use = std::get<FrameImportedImage>(imported);
        return CachedImageUse{&entry, use.image, use.initialized || entry.scheduledGraph == use.image.graph};
    }

    FrameOperationResult SceneEnvironmentRenderer::PublishCachedImage(FrameGraphBuildContext &context, const CachedImageUse &use)
    {
        const auto result = context.Export(use.image);
        if (std::holds_alternative<FrameOperationComplete>(result))
            use.cache->scheduledGraph = use.image.graph;
        return result;
    }

    FrameOperationResult SceneEnvironmentRenderer::Prepare(FrameFeaturePrepareContext &context,
                                                           const ShaderResources      &shaders,
                                                           bool                        physicalSky,
                                                           bool                        authoredSpecular,
                                                           bool                        physicalMedium,
                                                           bool                        physicalCloud)
    {
        auto probes = skyProbeShaders;
        if (physicalSky || authoredSpecular || physicalMedium || physicalCloud) {
            constexpr std::array entries{
                "FSRadiance",           "FSDiffuse",        "FSSpecular", "FSBrdf", "FSAtmosphereTransmittance", "FSCloudOpticalDepth",
                "FSMultipleScattering", "FSCloudScattering"};
            static_assert(entries.size() == static_cast<uint32_t>(Program::END));
            for (size_t i = 0; i < probes.size(); ++i) {
                const auto program  = static_cast<Program>(i);
                const bool required = (program == Program::CLOUD_OPTICAL_DEPTH || program == Program::CLOUD_SCATTERING) ? physicalCloud
                                      : (program == Program::ATMOSPHERE_TRANSMITTANCE || program == Program::ATMOSPHERE_INCIDENT)
                                          ? physicalMedium
                                          : physicalSky || (program == Program::BRDF && authoredSpecular);
                if (!required)
                    continue;
                if (probes[i])
                    continue;
                if (shaders.mode == ShaderResourceMode::DEVELOPMENT && !shaders.sources)
                    return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Scene feature has no shader source provider"};
                const ShaderTechnique technique{.vertex   = {.relativePath = "aurora/pipeline/SceneSkyEnvironment.slang", .entry = "VSMain"},
                                                .fragment = {.relativePath = "aurora/pipeline/SceneSkyEnvironment.slang", .entry = entries[i]}};
                const auto            compiled = CompileShaderTechnique(shaders, context.GetRendererInfo().backend, technique);
                if (const auto *error = std::get_if<RendererError>(&compiled))
                    return FrameError{.code = FrameErrorCode::COMPILE_FAILED, .message = error->message};
                const auto created = context.CreateShader(std::get<RenderTechniqueData>(compiled));
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                probes[i] = std::get<ShaderPtr>(created);
            }
        }
        skyProbeShaders = std::move(probes);
        return FrameOperationComplete{};
    }

    std::variant<FrameError, SceneMediumLightingResources>
    SceneEnvironmentRenderer::BuildLightingResources(FrameGraphBuildContext &context, const std::optional<SceneHeightFog> &medium)
    {
        SceneMediumLightingResources lighting{};
        for (const auto [lookup, output] :
             {std::pair{Lookup::TRANSMITTANCE, &lighting.transmittance}, std::pair{Lookup::ATMOSPHERE_INCIDENT, &lighting.atmosphereIncident},
              std::pair{Lookup::CLOUD_OPTICAL_DEPTH, &lighting.cloudOpticalDepth}, std::pair{Lookup::CLOUD_SCATTERING, &lighting.cloudScattering}}) {
            const auto image = BuildLookup(context, medium, lookup, lighting.transmittance);
            if (const auto *error = std::get_if<FrameError>(&image))
                return *error;
            *output = std::get<GraphImageHandle>(image);
        }
        return lighting;
    }

    std::variant<FrameError, GraphImageHandle> SceneEnvironmentRenderer::BuildLookup(FrameGraphBuildContext              &context,
                                                                                     const std::optional<SceneHeightFog> &medium,
                                                                                     Lookup                               lookup,
                                                                                     GraphImageHandle                     transmittance)
    {
        if (lookup >= Lookup::END)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid scene lighting lookup"};
        const bool cloud           = lookup == Lookup::CLOUD_OPTICAL_DEPTH;
        const bool incident        = lookup == Lookup::ATMOSPHERE_INCIDENT;
        const bool cloudScattering = lookup == Lookup::CLOUD_SCATTERING;
        const bool active =
            cloudScattering ? UsesCloudScattering(medium)
            : incident
                ? UsesAtmosphereMultipleScattering(medium)
                : medium && (medium->volume.cachedLighting || (!cloud && UsesAtmosphereMultipleScattering(medium))) &&
                      (!cloud || (medium->volume.cloudCoverage > 0.f && medium->volume.cloudExtinction > 0.f && HasIncidentLight(medium->volume)));
        const Program     program = cloudScattering ? Program::CLOUD_SCATTERING
                                    : incident      ? Program::ATMOSPHERE_INCIDENT
                                    : cloud         ? Program::CLOUD_OPTICAL_DEPTH
                                                    : Program::ATMOSPHERE_TRANSMITTANCE;
        const Extent2D    extent  = !active           ? Extent2D{1, 1}
                                    : cloudScattering ? quality.cloudScatteringExtent
                                    : incident        ? quality.atmosphereIncidentExtent
                                    : cloud           ? quality.cloudOpticalDepthExtent
                                                      : quality.transmittanceExtent;
        const char       *label   = cloudScattering ? "scene.cloud.scattering"
                                    : incident      ? "scene.atmosphere.multiple-scattering"
                                    : cloud         ? "scene.cloud.optical-depth"
                                                    : "scene.atmosphere.transmittance";
        Image::Descriptor descriptor;
        descriptor.format = active && (incident || cloudScattering) ? PixelFormat::RGBA32_SFLOAT : PixelFormat::RGBA16_SFLOAT;
        descriptor.extent = {extent.width, extent.height, 1};
        descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
        std::optional<CachedImageUse> cached;
        const auto                    key = active ? MakeLookupKey(lookup, medium->volume) : LookupKey{};
        if (active && cloud) {
            if (cloudLookupGraph != transmittance.graph) {
                cloudLookupGraph = transmittance.graph;
                cloudLookups.clear();
            }
            const auto found = std::find_if(cloudLookups.begin(), cloudLookups.end(), [&](const auto &entry) { return entry.key == key; });
            if (found != cloudLookups.end())
                return found->image;
        }
        GraphImageHandle image;
        if (active && !cloud) {
            const auto acquired = AcquireCachedImage(context, program, key, descriptor);
            if (const auto *error = std::get_if<FrameError>(&acquired))
                return *error;
            cached = std::get<CachedImageUse>(acquired);
            if (cached->ready)
                return cached->image;
            image = cached->image;
        } else {
            const auto created = context.CreateImage(descriptor);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            image = std::get<GraphImageHandle>(created);
        }
        if (active) {
            FrameRasterPass pass;
            pass.color = image;
            pass.clear = {0.f, cloud ? -1.f : 0.f, 0.f, cloud ? -1.f : 0.f};
            const auto &shader = skyProbeShaders[static_cast<uint32_t>(program)];
            if (!shader)
                return FrameError{FrameErrorCode::INVALID_STATE, std::string(label) + " program was not prepared"};
            shared::SceneSkyProbeParams params{};
            params.display    = {1.f / extent.width, 1.f / extent.height, 0, float(SampleCount(program))};
            const auto packed = PackSceneMedium(*medium);
            std::copy(packed.begin(), packed.end(), params.medium);
            // The incident producer shares cached transmission even when view integration is the reference path.
            if (incident)
                params.medium[SCENE_MEDIUM_LIGHTING_CACHE_SLOT].x = 1.f;
            using Slots = shared::SceneSkyProbePassBindings;
            PassResourceBindings bindings(shared::GetSceneSkyProbePassReflection());
            auto                 result = bindings.UniformData(Slots::gSkyProbe, params);
            if (const auto *error = std::get_if<FrameError>(&result))
                return *error;
            if (incident) {
                result = bindings.Image(Slots::gSkyTransmittance, transmittance);
                if (const auto *error = std::get_if<FrameError>(&result))
                    return *error;
            }
            RasterDraw draw;
            draw.shader              = shader;
            draw.command.vertexCount = 3;
            draw.scissor.extent      = extent;
            const PassResourceBindings *groups[]{&bindings};
            result = PassResourceBindings::Apply(context, draw, groups);
            if (const auto *error = std::get_if<FrameError>(&result))
                return *error;
            pass.profileLabel = label;
            pass.draws.push_back(std::move(draw));
            const auto rendered = context.Fullscreen(std::move(pass));
            if (const auto *error = std::get_if<FrameError>(&rendered))
                return *error;
        } else {
            ClearImagePass clear;
            clear.image        = image;
            clear.color        = {0.f, cloud ? -1.f : 0.f, 0.f, cloud ? -1.f : 0.f};
            const auto cleared = context.ClearImage(std::move(clear));
            if (const auto *error = std::get_if<FrameError>(&cleared))
                return *error;
        }
        if (cached) {
            const auto published = PublishCachedImage(context, *cached);
            if (const auto *error = std::get_if<FrameError>(&published))
                return *error;
        }
        if (active && cloud)
            cloudLookups.push_back({key, image});
        return image;
    }

    FrameOperationResult SceneEnvironmentRenderer::Build(FrameGraphBuildContext              &context,
                                                         const PreparedViewData              &view,
                                                         const SceneEnvironmentInputs        &inputs,
                                                         const SceneViewSettings             &settings,
                                                         const std::optional<SceneHeightFog> &medium,
                                                         const SceneMediumLightingResources  &lighting,
                                                         PassResourceBindings                &bindings)
    {
        for (auto *sampler : {&environmentSampler, &brdfSampler}) {
            if (*sampler) {
                continue;
            }
            Sampler::Descriptor desc;
            desc.addressModeV = desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
            desc.addressModeU                     = sampler == &environmentSampler ? WrapMode::REPEAT : WrapMode::CLAMP_TO_EDGE;
            const auto created                    = context.CreateSampler(desc);
            if (const auto *error = std::get_if<FrameError>(&created)) {
                return *error;
            }
            *sampler = std::get<SamplerPtr>(created);
        }
        using Slots      = shared::SceneEnvironmentPassBindings;
        const auto slots = std::array{Slots::gDiffuseIrradiance, Slots::gSpecularEnvironment, Slots::gBrdfIntegration};
        std::array<std::optional<GraphImageHandle>, 3> images;
        for (size_t i = 0; i < inputs.size(); ++i)
            images[i] = settings.environmentEnabled && inputs[i] ? context.ResolveImage(*inputs[i]) : std::optional<GraphImageHandle>{};
        const bool dynamicSky = settings.environmentEnabled && medium && medium->volume.steps && !inputs[0] && !inputs[1];
        if (settings.environmentEnabled && (dynamicSky || (!images[2] && (images[1] || (medium && medium->volume.steps))))) {
            const SceneHeightFog emptyMedium;
            const auto           generated = BuildSkyEnvironment(context, view, medium ? *medium : emptyMedium, dynamicSky, lighting, images);
            if (std::holds_alternative<FrameError>(generated))
                return generated;
        }
        for (size_t i = 0; i < inputs.size(); ++i) {
            auto image = images[i];
            if (!image) {
                Image::Descriptor desc;
                desc.format        = PixelFormat::RGBA16_SFLOAT;
                desc.extent        = {.width = 1, .height = 1, .depth = 1};
                desc.usage         = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                const auto created = context.CreateImage(desc);
                if (const auto *error = std::get_if<FrameError>(&created)) {
                    return *error;
                }
                image = std::get<GraphImageHandle>(created);
                ClearImagePass clear;
                clear.image       = *image;
                const float value = i == 0 && (!medium || !medium->volume.steps) ? .03f : 0.f;
                clear.color       = {i == 2 ? 1.f : value, value, value, 1.f};
                const auto result = context.ClearImage(std::move(clear));
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
            }
            const auto bound = bindings.Image(slots[i], *image);
            if (std::holds_alternative<FrameError>(bound)) {
                return bound;
            }
        }
        shared::SceneEnvironmentParams params{{settings.environmentEnabled ? settings.environmentIntensity : 0.f, dynamicSky ? 1.f : 0.f, 0, 0}};
        if (medium) {
            const auto packed = PackSceneMedium(*medium);
            std::copy(packed.begin(), packed.end(), params.medium);
        }
        auto result = bindings.UniformData(Slots::gSceneEnvironment, params);
        if (std::holds_alternative<FrameError>(result)) {
            return result;
        }
        result = bindings.Image(Slots::gMediumTransmittance, lighting.transmittance);
        if (std::holds_alternative<FrameError>(result))
            return result;
        result = bindings.Image(Slots::gCloudOpticalDepth, lighting.cloudOpticalDepth);
        if (std::holds_alternative<FrameError>(result))
            return result;
        result = bindings.Sampler(Slots::gEnvironmentSampler, environmentSampler);
        if (std::holds_alternative<FrameError>(result)) {
            return result;
        }
        return bindings.Sampler(Slots::gBrdfSampler, brdfSampler);
    }
    FrameOperationResult SceneEnvironmentRenderer::BuildSkyEnvironment(FrameGraphBuildContext                         &context,
                                                                       const PreparedViewData                         &view,
                                                                       const SceneHeightFog                           &medium,
                                                                       bool                                            dynamicSky,
                                                                       const SceneMediumLightingResources             &lighting,
                                                                       std::array<std::optional<GraphImageHandle>, 3> &images)
    {
        const auto create = [&](uint32_t width, uint32_t height, uint32_t levels = 1) {
            Image::Descriptor desc;
            desc.format    = PixelFormat::RGBA32_SFLOAT;
            desc.extent    = {width, height, 1};
            desc.mipLevels = levels;
            desc.usage     = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
            return context.CreateImage(desc);
        };
        shared::SceneSkyProbeParams params{};
        if (dynamicSky) {
            const auto inverseView = view.view.view.Inverse();
            params.camera          = {inverseView.v[12], inverseView.v[13], inverseView.v[14], 0};
            const auto packed      = PackSceneMedium(medium);
            std::copy(packed.begin(), packed.end(), params.medium);
        }
        const auto render = [&](Program program, GraphImageHandle output, Extent2D extent, uint32_t mip, std::optional<GraphImageHandle> input,
                                float roughness, const char *label) -> FrameOperationResult {
            const auto &shader = skyProbeShaders[static_cast<uint32_t>(program)];
            if (!shader)
                return FrameError{FrameErrorCode::INVALID_STATE, "Sky probe program was not prepared"};
            params.display = {1.f / extent.width, 1.f / extent.height, roughness, float(SampleCount(program))};
            using Slots    = shared::SceneSkyProbePassBindings;
            PassResourceBindings bindings(shared::GetSceneSkyProbePassReflection());
            auto                 result = bindings.UniformData(Slots::gSkyProbe, params);
            if (std::holds_alternative<FrameError>(result))
                return result;
            result = bindings.Image(Slots::gSkyTransmittance, lighting.transmittance);
            if (std::holds_alternative<FrameError>(result))
                return result;
            result = bindings.Image(Slots::gSkyCloudOpticalDepth, lighting.cloudOpticalDepth);
            if (std::holds_alternative<FrameError>(result))
                return result;
            result = bindings.Image(Slots::gSkyMultipleScattering, lighting.atmosphereIncident);
            if (std::holds_alternative<FrameError>(result))
                return result;
            result = bindings.Image(Slots::gSkyCloudScattering, lighting.cloudScattering);
            if (std::holds_alternative<FrameError>(result))
                return result;
            if (input) {
                result = bindings.Image(Slots::gSkyRadiance, *input);
                if (std::holds_alternative<FrameError>(result))
                    return result;
                result = bindings.Sampler(Slots::gSkySampler, environmentSampler);
                if (std::holds_alternative<FrameError>(result))
                    return result;
            }
            RasterDraw draw;
            draw.shader              = shader;
            draw.command.vertexCount = 3;
            draw.scissor.extent      = extent;
            const PassResourceBindings *groups[]{&bindings};
            result = PassResourceBindings::Apply(context, draw, groups);
            if (std::holds_alternative<FrameError>(result))
                return result;
            FrameRasterPass pass;
            pass.color         = output;
            pass.colorView.mip = mip;
            pass.profileLabel  = label;
            pass.draws.push_back(std::move(draw));
            return context.Fullscreen(std::move(pass));
        };
        if (dynamicSky) {
            const auto raw = create(quality.skyExtent.width, quality.skyExtent.height);
            if (const auto *error = std::get_if<FrameError>(&raw))
                return *error;
            const auto source = std::get<GraphImageHandle>(raw);
            auto       result = render(Program::RADIANCE, source, quality.skyExtent, 0, {}, 0, "scene.sky.radiance");
            if (std::holds_alternative<FrameError>(result))
                return result;
            const auto diffuse = create(quality.diffuseExtent.width, quality.diffuseExtent.height);
            if (const auto *error = std::get_if<FrameError>(&diffuse))
                return *error;
            images[0] = std::get<GraphImageHandle>(diffuse);
            result    = render(Program::DIFFUSE, *images[0], quality.diffuseExtent, 0, source, 0, "scene.sky.diffuse");
            if (std::holds_alternative<FrameError>(result))
                return result;
            // Keep upper/lower hemisphere information at the roughest level.
            const uint32_t levels   = quality.specularMipLevels;
            const auto     specular = create(quality.skyExtent.width, quality.skyExtent.height, levels);
            if (const auto *error = std::get_if<FrameError>(&specular))
                return *error;
            images[1] = std::get<GraphImageHandle>(specular);
            for (uint32_t mip = 0; mip < levels; ++mip) {
                result = render(Program::SPECULAR, *images[1], {quality.skyExtent.width >> mip, quality.skyExtent.height >> mip}, mip, source,
                                float(mip) / (levels - 1), "scene.sky.specular");
                if (std::holds_alternative<FrameError>(result))
                    return result;
            }
        }
        if (!images[2]) {
            Image::Descriptor descriptor;
            descriptor.format = PixelFormat::RGBA32_SFLOAT;
            descriptor.extent = {quality.brdfExtent.width, quality.brdfExtent.height, 1};
            descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
            const auto brdf   = AcquireCachedImage(context, Program::BRDF, {float(quality.brdfSamples)}, descriptor);
            if (const auto *error = std::get_if<FrameError>(&brdf))
                return *error;
            const auto use = std::get<CachedImageUse>(brdf);
            images[2]      = use.image;
            if (!use.ready) {
                const auto result = render(Program::BRDF, use.image, quality.brdfExtent, 0, {}, 0, "scene.sky.brdf");
                if (std::holds_alternative<FrameError>(result))
                    return result;
                return PublishCachedImage(context, use);
            }
        }
        return FrameOperationComplete{};
    }

    void SceneEnvironmentRenderer::Reset()
    {
        for (auto &entries : cachedImages)
            entries.clear();
        cloudLookups.clear();
        cloudLookupGraph = 0;
        for (auto &shader : skyProbeShaders)
            shader.Reset(nullptr);
        environmentSampler.Reset(nullptr);
        brdfSampler.Reset(nullptr);
    }
} // namespace sky::aurora
