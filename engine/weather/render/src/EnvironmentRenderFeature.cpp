//
// Created on 2026/11/10.
//
#include <weather/render/EnvironmentRenderFeature.h>

#include "EnvironmentPass.h"
#include "EnvironmentPayload.h"
#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>

namespace sky::weather {
    static_assert(ENVIRONMENT_CLOUD_MOTION_PERIOD == aurora::SCENE_MEDIUM_CLOUD_MOTION_PERIOD);
    namespace {
        enum class Composite : uint32_t { TRANSMITTANCE, SCATTERING, END };
        aurora::SceneHeightFog SceneMedium(const EnvironmentPayload &wire)
        {
            const auto            &f = wire.values.fog;
            const auto            &p = wire.values.physical;
            const auto            &c = wire.values.clouds;
            aurora::SceneHeightFog fog{f.color, f.extinction, f.baseHeight, f.scaleHeight, f.maxDistance};
            fog.directionalExponent      = f.directionalExponent;
            fog.directionalStartDistance = f.directionalStartDistance;
            fog.volume.volumetricFog     = p.volumetricFog;
            auto &v                      = fog.volume;
            v.steps                      = p.steps;
            v.lightSteps                 = p.lightSteps;
            v.rayleigh                   = p.rayleigh * p.atmosphereDensity;
            v.rayleighHeight             = p.rayleighHeight;
            v.mieScattering              = p.mieScattering * p.atmosphereDensity;
            v.mieAbsorption              = p.mieAbsorption * p.atmosphereDensity;
            v.mieHeight                  = p.mieHeight;
            v.mieAnisotropy              = p.mieAnisotropy;
            v.planetRadius               = p.planetRadius;
            v.atmosphereHeight           = p.atmosphereHeight;
            v.fogAlbedo                  = p.fogAlbedo;
            v.fogAnisotropy              = p.fogAnisotropy;
            v.fogNoise                   = p.fogNoise;
            v.fogNoiseScale              = p.fogNoiseScale;
            v.cloudColor                 = c.color;
            v.cloudBase                  = c.height;
            v.cloudThickness             = p.cloudThickness;
            v.cloudScale                 = c.scale;
            v.cloudCoverage              = c.coverage;
            v.cloudEdge                  = c.edge;
            v.cloudExtinction            = p.cloudExtinction;
            v.cloudAlbedo                = p.cloudAlbedo;
            v.cloudAnisotropy            = p.cloudAnisotropy;
            v.cloudOffset                = wire.cloudOffset;
            v.ambient                    = p.ambient;
            v.sunDirection               = wire.celestial.sunDirection;
            v.moonDirection              = wire.celestial.moonDirection;
            const float lightScale       = wire.celestial.unit == CelestialLightUnit::LUX ? 1.f / aurora::PHYSICAL_LUMINANCE_SCALE : 1.f;
            v.sunRadiance                = wire.celestial.sunRadiance * lightScale;
            v.moonRadiance               = wire.celestial.moonRadiance * lightScale;
            return fog;
        }
    } // namespace

    std::optional<aurora::RendererError> EnvironmentRenderFeature::Validate(const aurora::FrameExtensionPayload &payload) const
    {
        auto decoded = DecodeEnvironment(payload);
        if (auto *error = std::get_if<aurora::RendererError>(&decoded))
            return *error;
        return {};
    }

    std::variant<aurora::RendererError, std::optional<aurora::SceneHeightFog>>
    EnvironmentRenderFeature::DescribeMedium(const aurora::FrameExtensionPayload &payload) const
    {
        auto decoded = DecodeEnvironment(payload);
        if (auto *error = std::get_if<aurora::RendererError>(&decoded))
            return *error;
        return std::optional<aurora::SceneHeightFog>{SceneMedium(std::get<EnvironmentPayload>(decoded))};
    }

    aurora::FrameOperationResult EnvironmentRenderFeature::Prepare(aurora::FrameFeaturePrepareContext &context)
    {
        const auto info = context.GetRendererInfo();
        const bool temporal =
            std::ranges::any_of(context.GetInputs().prepared->extensions, [](const auto &payload) { return payload.conservativeRasterVisibility; });
        const size_t required   = temporal ? shaders.size() : static_cast<size_t>(Program::REACTIVE);
        const bool   sameDevice = backend == info.backend && epoch == info.deviceEpoch;
        if (sameDevice && std::all_of(shaders.begin(), shaders.begin() + required, [](const auto &shader) { return bool(shader); }))
            return aurora::FrameOperationComplete{};
        if (files.mode == aurora::ShaderResourceMode::DEVELOPMENT && !files.sources)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Environment shader sources are unavailable"};
        constexpr std::array entries{"FSMain", "FSIntegrate", "FSResolve", "FSReactive"};
        static_assert(entries.size() == static_cast<uint32_t>(Program::END));
        auto prepared = sameDevice ? shaders : decltype(shaders){};
        for (size_t i = 0; i < required; ++i) {
            if (prepared[i])
                continue;
            aurora::ShaderTechnique technique;
            technique.vertex   = {.relativePath = "weather/Environment.slang", .entry = "VSMain"};
            technique.fragment = {.relativePath = "weather/Environment.slang", .entry = entries[i]};
            auto compiled      = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&compiled))
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, error->message};
            auto created = context.CreateShader(std::get<aurora::RenderTechniqueData>(compiled));
            if (const auto *error = std::get_if<aurora::FrameError>(&created))
                return *error;
            prepared[i] = std::get<aurora::ShaderPtr>(created);
        }
        shaders = std::move(prepared);
        backend = info.backend;
        epoch   = info.deviceEpoch;
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult EnvironmentRenderFeature::Build(aurora::FrameGraphBuildContext        &context,
                                                                 const aurora::SceneRenderStageContext &stage,
                                                                 const aurora::FrameExtensionPayload   &payload)
    {
        auto decoded = DecodeEnvironment(payload);
        if (const auto *error = std::get_if<aurora::RendererError>(&decoded))
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, error->message};
        const auto target   = context.GetOutput(stage.view.view.output);
        const auto required = stage.temporalResponse.graph ? shaders.size() : static_cast<size_t>(Program::REACTIVE);
        if (std::any_of(shaders.begin(), shaders.begin() + required, [](const auto &shader) { return !shader; }) || !target || !stage.depth.graph ||
            !stage.extent.width || !stage.extent.height)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Environment shader or scene attachments are unavailable"};
        const auto &wire           = std::get<EnvironmentPayload>(decoded);
        const auto &v              = wire.values;
        auto        sceneToLogical = aurora::RenderIdentityMatrix();
        sceneToLogical.v[5]        = -1.f;
        shared::EnvironmentParams params;
        params.inverseViewProjection = (target->logicalToClip * sceneToLogical * stage.view.view.projection * stage.view.view.view).Inverse();
        const auto camera            = stage.view.view.view.Inverse();
        for (uint32_t i = 0; i < 16; ++i)
            if (!std::isfinite(params.inverseViewProjection.v[i]) || !std::isfinite(camera.v[i]))
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Environment requires invertible camera matrices"};
        params.depthPolicy = {stage.view.view.depthMode == aurora::RenderDepthMode::REVERSE ? 1.f : 0.f, 0, 0, 0};
        params.camera      = {camera.v[12], camera.v[13], camera.v[14], stage.view.view.projection.v[15] != 0.f ? 1.f : 0.f};
        params.display     = {1.f / stage.extent.width, 1.f / stage.extent.height, backend == aurora::API::VULKAN ? 1.f : -1.f,
                              static_cast<float>(wire.skyEnabled)};
        params.horizon     = {v.sky.horizon.x, v.sky.horizon.y, v.sky.horizon.z, 0.f};
        params.zenith      = {v.sky.zenith.x, v.sky.zenith.y, v.sky.zenith.z, 0.f};
        params.ground      = {v.sky.ground.x, v.sky.ground.y, v.sky.ground.z, 0.f};
        params.cloudColor  = {v.clouds.color.x, v.clouds.color.y, v.clouds.color.z, v.clouds.coverage};
        params.cloud       = {v.clouds.height, 1.f / v.clouds.scale, v.clouds.edge, 0.f};
        params.cloudOffset = {wire.cloudOffset.x, wire.cloudOffset.y, 0.f, 0.f};
        params.horizon.w   = wire.celestial.sunRadius;
        params.zenith.w    = wire.celestial.moonRadius;
        const auto volume  = aurora::PackSceneMedium(stage.medium ? *stage.medium : SceneMedium(wire));
        params.medium      = volume[aurora::SCENE_MEDIUM_HEIGHT_FOG_SLOT];
        params.mediumColor = volume[aurora::SCENE_MEDIUM_FOG_COLOR_SLOT];
        std::copy(volume.begin(), volume.end(), params.volume);
        const bool  physical = v.physical.steps != 0;
        const auto &quality  = stage.mediumQuality;
        if (!quality.resolutionDivisor)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Environment integration divisor must be nonzero"};
        for (const float tolerance : {quality.continuityRelativeTolerance, quality.depthRelativeTolerance, quality.opticalDepthTolerance})
            if (!std::isfinite(tolerance) || tolerance <= 0.f || tolerance > 1.f)
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Invalid environment reconstruction tolerance"};
        const bool reduced      = physical && quality.resolutionDivisor > 1;
        const auto divideExtent = [&](uint32_t value) { return value / quality.resolutionDivisor + (value % quality.resolutionDivisor != 0); };
        const aurora::Extent2D lowExtent{divideExtent(stage.extent.width), divideExtent(stage.extent.height)};
        params.reconstruction = {static_cast<float>(lowExtent.width) / stage.extent.width, static_cast<float>(lowExtent.height) / stage.extent.height,
                                 static_cast<float>(lowExtent.width), static_cast<float>(lowExtent.height)};
        params.reconstructionPolicy = {quality.continuityRelativeTolerance, quality.depthRelativeTolerance, quality.opticalDepthTolerance, 0.f};
        std::array<aurora::GraphImageHandle, static_cast<uint32_t>(Composite::END)> volumes{};
        if (reduced) {
            for (auto &image : volumes) {
                aurora::Image::Descriptor desc;
                desc.format        = aurora::PixelFormat::RGBA32_SFLOAT;
                desc.extent        = {lowExtent.width, lowExtent.height, 1};
                desc.usage         = aurora::ImageUsageFlagBit::RENDER_TARGET | aurora::ImageUsageFlagBit::SAMPLED;
                const auto created = context.CreateImage(desc);
                if (const auto *error = std::get_if<aurora::FrameError>(&created))
                    return *error;
                image = std::get<aurora::GraphImageHandle>(created);
            }
        }
        const auto render = [&](Program program, Composite composite, aurora::GraphImageHandle color, aurora::Extent2D extent, const char *label,
                                bool blend) -> aurora::FrameOperationResult {
            aurora::FrameRasterPass pass;
            pass.color        = color;
            pass.load         = blend ? aurora::LoadOp::LOAD : aurora::LoadOp::CLEAR;
            pass.store        = aurora::StoreOp::STORE;
            pass.profileLabel = label;
            params.ground.w   = static_cast<float>(composite);
            aurora::RasterDraw draw;
            draw.shader         = shaders[static_cast<uint32_t>(program)];
            draw.command        = {3, 1, 0, 0};
            draw.scissor        = {{0, 0}, extent};
            draw.blend.blendEn  = blend;
            draw.blend.srcColor = draw.blend.srcAlpha = aurora::BlendFactor::ONE;
            draw.blend.dstColor = draw.blend.dstAlpha = aurora::BlendFactor::ONE_MINUS_SRC_ALPHA;
            if (physical) {
                draw.blend.srcColor = composite == Composite::TRANSMITTANCE ? aurora::BlendFactor::ZERO : aurora::BlendFactor::ONE;
                draw.blend.dstColor = composite == Composite::TRANSMITTANCE ? aurora::BlendFactor::SRC_COLOR : aurora::BlendFactor::ONE;
                draw.blend.srcAlpha = aurora::BlendFactor::ZERO;
                draw.blend.dstAlpha = aurora::BlendFactor::ONE;
            }
            if (program == Program::REACTIVE) {
                draw.blend.blendEn  = true;
                draw.blend.srcColor = draw.blend.dstColor = draw.blend.srcAlpha = draw.blend.dstAlpha = aurora::BlendFactor::ONE;
                draw.blend.colorBlendOp = draw.blend.alphaBlendOp = aurora::BlendOp::ADD;
            }
            aurora::PassResourceBindings bindings(shared::GetEnvironmentPassReflection());
            if (auto result = bindings.UniformData(shared::EnvironmentPassBindings::gEnvironment, params);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gSceneDepth, stage.depth);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gAtmosphereTransmittance, stage.mediumLighting.transmittance);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gEnvironmentCloudOpticalDepth, stage.mediumLighting.cloudOpticalDepth);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gAtmosphereMultipleScattering, stage.mediumLighting.atmosphereIncident);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gCloudScattering, stage.mediumLighting.cloudScattering);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (program == Program::RESOLVE) {
                if (auto result = bindings.Image(shared::EnvironmentPassBindings::gVolumeTransmittance,
                                                 volumes[static_cast<uint32_t>(Composite::TRANSMITTANCE)]);
                    std::holds_alternative<aurora::FrameError>(result))
                    return result;
                if (auto result =
                        bindings.Image(shared::EnvironmentPassBindings::gVolumeScattering, volumes[static_cast<uint32_t>(Composite::SCATTERING)]);
                    std::holds_alternative<aurora::FrameError>(result))
                    return result;
            }
            const aurora::PassResourceBindings *groups[] = {&bindings};
            if (auto result = aurora::PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<aurora::FrameError>(result))
                return result;
            pass.draws.push_back(std::move(draw));
            return physical ? context.Raster(std::move(pass)) : context.Fullscreen(std::move(pass));
        };
        if (reduced) {
            aurora::FrameRasterPass pass;
            pass.colors       = {aurora::RasterColorAttachment{.image = volumes[static_cast<uint32_t>(Composite::TRANSMITTANCE)],
                                                               .load  = aurora::LoadOp::CLEAR,
                                                               .store = aurora::StoreOp::STORE},
                                 aurora::RasterColorAttachment{.image = volumes[static_cast<uint32_t>(Composite::SCATTERING)],
                                                               .load  = aurora::LoadOp::CLEAR,
                                                               .store = aurora::StoreOp::STORE}};
            pass.profileLabel = "weather.volume.integrate";
            params.ground.w   = 0.f;
            aurora::RasterDraw draw;
            draw.shader  = shaders[static_cast<uint32_t>(Program::INTEGRATE)];
            draw.command = {3, 1, 0, 0};
            draw.scissor = {{0, 0}, lowExtent};
            aurora::PassResourceBindings bindings(shared::GetEnvironmentPassReflection());
            if (auto result = bindings.UniformData(shared::EnvironmentPassBindings::gEnvironment, params);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gSceneDepth, stage.depth);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gAtmosphereTransmittance, stage.mediumLighting.transmittance);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gEnvironmentCloudOpticalDepth, stage.mediumLighting.cloudOpticalDepth);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gAtmosphereMultipleScattering, stage.mediumLighting.atmosphereIncident);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::EnvironmentPassBindings::gCloudScattering, stage.mediumLighting.cloudScattering);
                std::holds_alternative<aurora::FrameError>(result))
                return result;
            const aurora::PassResourceBindings *groups[] = {&bindings};
            if (auto result = aurora::PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<aurora::FrameError>(result))
                return result;
            pass.draws.push_back(std::move(draw));
            if (auto result = context.Raster(std::move(pass)); std::holds_alternative<aurora::FrameError>(result))
                return result;
        }
        for (uint32_t i = 0; i < (physical ? static_cast<uint32_t>(Composite::END) : 1u); ++i) {
            const auto composite = static_cast<Composite>(i);
            const auto result    = render(
                reduced ? Program::RESOLVE : Program::COMPOSITE, composite, stage.color, stage.extent,
                physical ? (composite == Composite::TRANSMITTANCE ? "weather.transmittance" : "weather.scattering") : "weather.analytic", true);
            if (std::holds_alternative<aurora::FrameError>(result))
                return result;
        }
        if (stage.temporalResponse.graph)
            return render(Program::REACTIVE, Composite::TRANSMITTANCE, stage.temporalResponse, stage.extent, "weather.tsaa.reactive", true);
        return aurora::FrameOperationComplete{};
    }

    void EnvironmentRenderFeature::OnRetired()
    {
        shaders = {};
        backend = aurora::API::DEFAULT;
        epoch   = 0;
    }
} // namespace sky::weather
