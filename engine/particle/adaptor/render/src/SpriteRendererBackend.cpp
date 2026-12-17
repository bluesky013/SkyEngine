#include "SpriteRendererBackend.h"

#include "ParticleSpritePass.h"

#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <particle/ParticleGpuLayout.h>

namespace sky::particle {
    namespace {
        aurora::BlendState BlendFor(ParticleBlendMode mode)
        {
            aurora::BlendState blend;
            blend.blendEn      = true;
            blend.writeMask    = 0xFu;
            blend.colorBlendOp = aurora::BlendOp::ADD;
            blend.alphaBlendOp = aurora::BlendOp::ADD;
            switch (mode) {
            case ParticleBlendMode::ADDITIVE:
                blend.srcColor = aurora::BlendFactor::SRC_ALPHA;
                blend.dstColor = aurora::BlendFactor::ONE;
                blend.srcAlpha = aurora::BlendFactor::ONE;
                blend.dstAlpha = aurora::BlendFactor::ONE;
                break;
            case ParticleBlendMode::PREMULTIPLIED:
                blend.srcColor = aurora::BlendFactor::ONE;
                blend.dstColor = aurora::BlendFactor::ONE_MINUS_SRC_ALPHA;
                blend.srcAlpha = aurora::BlendFactor::ONE;
                blend.dstAlpha = aurora::BlendFactor::ONE_MINUS_SRC_ALPHA;
                break;
            case ParticleBlendMode::ALPHA:
            default:
                blend.srcColor = aurora::BlendFactor::SRC_ALPHA;
                blend.dstColor = aurora::BlendFactor::ONE_MINUS_SRC_ALPHA;
                blend.srcAlpha = aurora::BlendFactor::ONE;
                blend.dstAlpha = aurora::BlendFactor::ONE_MINUS_SRC_ALPHA;
                break;
            }
            return blend;
        }
    } // namespace

    aurora::FrameOperationResult SpriteRendererBackend::Prepare(aurora::FrameFeaturePrepareContext &context,
                                                                const aurora::ShaderResources      &files,
                                                                bool                                needReactive)
    {
        const auto info       = context.GetRendererInfo();
        const bool sameDevice = shaderBackend == info.backend && shaderEpoch == info.deviceEpoch;
        if (sameDevice && spriteShader && (!needReactive || reactiveShader))
            return aurora::FrameOperationComplete{};
        if (files.mode == aurora::ShaderResourceMode::DEVELOPMENT && !files.sources)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle shader sources are unavailable"};

        aurora::ShaderTechnique technique;
        technique.vertex   = {.relativePath = "particle/ParticleSpriteRender.slang", .entry = "VSMain"};
        technique.fragment = {.relativePath = "particle/ParticleSpriteRender.slang", .entry = "FSMain"};

        auto preparedShader = sameDevice ? spriteShader : aurora::ShaderPtr{};
        if (!preparedShader) {
            const auto compiled = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&compiled))
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, error->message};
            const auto shader = context.CreateShader(std::get<aurora::RenderTechniqueData>(compiled));
            if (const auto *error = std::get_if<aurora::FrameError>(&shader))
                return *error;
            preparedShader = std::get<aurora::ShaderPtr>(shader);
        }

        auto nextReactive = sameDevice ? reactiveShader : aurora::ShaderPtr{};
        if (needReactive && !nextReactive) {
            technique.fragment.entry    = "FSReactive";
            const auto reactiveProgram  = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&reactiveProgram))
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, error->message};
            const auto reactive = context.CreateShader(std::get<aurora::RenderTechniqueData>(reactiveProgram));
            if (const auto *error = std::get_if<aurora::FrameError>(&reactive))
                return *error;
            nextReactive = std::get<aurora::ShaderPtr>(reactive);
        }

        if (!sameDevice) {
            spriteSampler = nullptr;
            depthSampler  = nullptr;
        }
        spriteShader   = std::move(preparedShader);
        reactiveShader = std::move(nextReactive);
        shaderBackend  = info.backend;
        shaderEpoch    = info.deviceEpoch;
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult SpriteRendererBackend::EncodeDraw(aurora::FrameGraphBuildContext        &context,
                                                                   const aurora::SceneRenderStageContext &stage,
                                                                   const aurora::FrameExtensionPayload   &payload,
                                                                   const ParticleRenderDataBinding       &binding,
                                                                   const ParticleDecodedRenderer         &renderer,
                                                                   aurora::FrameRasterPass               &colorPass,
                                                                   aurora::FrameRasterPass               &reactivePass)
    {
        if (!spriteShader || (stage.temporalResponse.graph && !reactiveShader))
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle sprite shader is not prepared"};
        if (renderer.textureResourceIndex >= payload.resources.size())
            return aurora::FrameOperationComplete{};
        if (!binding.indirectDraw && binding.directCount == 0u)
            return aurora::FrameOperationComplete{};

        const auto image = context.ResolveImage(payload.resources[renderer.textureResourceIndex]);
        if (!image)
            return aurora::FrameOperationComplete{};

        const auto target = context.GetOutput(stage.view.view.output);
        if (!target)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Particle output target unavailable"};

        if (!spriteSampler) {
            aurora::Sampler::Descriptor sampler;
            sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = aurora::WrapMode::CLAMP_TO_EDGE;
            const auto created                                                 = context.CreateSampler(sampler);
            if (const auto *error = std::get_if<aurora::FrameError>(&created))
                return *error;
            spriteSampler = std::get<aurora::SamplerPtr>(created);
        }
        if (!depthSampler) {
            aurora::Sampler::Descriptor sampler;
            sampler.minFilter    = sampler.magFilter = aurora::Filter::NEAREST;
            sampler.mipmapMode   = aurora::MipFilter::NEAREST;
            sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = aurora::WrapMode::CLAMP_TO_EDGE;
            const auto created                                                 = context.CreateSampler(sampler);
            if (const auto *error = std::get_if<aurora::FrameError>(&created))
                return *error;
            depthSampler = std::get<aurora::SamplerPtr>(created);
        }

        GpuSpriteRenderParams spriteCfg;
        if (!renderer.paramBlockBytes.empty())
            (void)ReadGpuParamBlock(renderer.paramBlockBytes, 0u, spriteCfg);

        auto sceneToLogical = aurora::RenderIdentityMatrix();
        sceneToLogical.v[5] = -1.f;

        const Matrix4 clipProj = target->logicalToClip * sceneToLogical * stage.view.view.projection;
        const Matrix4 invProj  = clipProj.Inverse();
        const bool    invProjOk =
            std::isfinite(invProj.v[10]) && std::isfinite(invProj.v[14]) && std::isfinite(invProj.v[11]) && std::isfinite(invProj.v[15]);

        Vector3 facing{spriteCfg.facingAxis.x, spriteCfg.facingAxis.y, spriteCfg.facingAxis.z};
        if (binding.simSpace == ParticleSimSpace::LOCAL) {
            const uint32_t alignRaw = static_cast<uint32_t>(std::max(0.f, spriteCfg.pivotStretch.w) + 0.5f);
            if (alignRaw == static_cast<uint32_t>(ParticleSpriteAlignment::CUSTOM_AXIS)) {
                // Plane normal transforms by inverse-transpose of emitterToWorld upper 3x3 under non-uniform scale.
                const Matrix4 invEm = binding.emitterToWorld.Inverse();
                const Vector3 nT{invEm.v[0] * facing.x + invEm.v[1] * facing.y + invEm.v[2] * facing.z,
                                 invEm.v[4] * facing.x + invEm.v[5] * facing.y + invEm.v[6] * facing.z,
                                 invEm.v[8] * facing.x + invEm.v[9] * facing.y + invEm.v[10] * facing.z};
                if (std::isfinite(nT.x) && std::isfinite(nT.y) && std::isfinite(nT.z))
                    facing = nT;
            } else {
                const auto &m = binding.emitterToWorld;
                facing        = {m.v[0] * facing.x + m.v[4] * facing.y + m.v[8] * facing.z,
                                 m.v[1] * facing.x + m.v[5] * facing.y + m.v[9] * facing.z,
                                 m.v[2] * facing.x + m.v[6] * facing.y + m.v[10] * facing.z};
            }
        }
        const float fLen = std::sqrt(facing.x * facing.x + facing.y * facing.y + facing.z * facing.z);
        facing           = (fLen > 1e-5f) ? Vector3{facing.x / fLen, facing.y / fLen, facing.z / fLen} : Vector3{0.f, 0.f, 1.f};

        const float invFadeDist = (spriteCfg.stretchLimits.w > 0.f && invProjOk && stage.depth.graph != 0u) ? spriteCfg.stretchLimits.w : 0.f;

        shared::ParticleSpriteParams params{};
        params.viewProjection = clipProj * stage.view.view.view;
        params.emitterToWorld = binding.emitterToWorld;
        const auto viewInv    = stage.view.view.view.Inverse();
        params.cameraRight    = {viewInv.v[0], viewInv.v[1], viewInv.v[2], 0.f};
        params.cameraUp       = {viewInv.v[4], viewInv.v[5], viewInv.v[6], 0.f};
        params.cameraPosition = {viewInv.v[12], viewInv.v[13], viewInv.v[14], stage.view.view.projection.v[15] != 0.f ? 1.f : 0.f};

        const auto fog     = stage.medium.value_or(aurora::SceneHeightFog{});
        params.medium      = {fog.extinction, fog.baseHeight, 1.f / fog.scaleHeight, fog.maxDistance};
        params.mediumColor = {fog.color.x, fog.color.y, fog.color.z,
                              renderer.blend == ParticleBlendMode::ALPHA ? 0.f
                              : renderer.blend == ParticleBlendMode::PREMULTIPLIED ? 1.f
                                                                                   : 2.f};
        params.spriteParams0 = {spriteCfg.pivotStretch.w, binding.simSpace == ParticleSimSpace::LOCAL ? 1.f : 0.f, spriteCfg.pivotStretch.z,
                                spriteCfg.stretchLimits.x};
        params.spriteParams1 = {spriteCfg.stretchLimits.y, spriteCfg.pivotStretch.x, spriteCfg.pivotStretch.y,
                                binding.useIndirection ? 1.f : 0.f};
        params.subUvParams   = {static_cast<float>(std::max(1u, binding.subUvColumns)), static_cast<float>(std::max(1u, binding.subUvRows)),
                                0.f, 0.f};
        params.facingAxis    = {facing.x, facing.y, facing.z, std::max(0.f, spriteCfg.stretchLimits.z)};
        params.softParams    = {invFadeDist, stage.view.view.depthMode == aurora::RenderDepthMode::REVERSE ? 1.f : 0.f,
                                1.f / static_cast<float>(std::max(1u, stage.extent.width)),
                                1.f / static_cast<float>(std::max(1u, stage.extent.height))};
        params.projParams    = invProjOk ? Vector4{invProj.v[10], invProj.v[14], invProj.v[11], invProj.v[15]} : Vector4{0.f, 0.f, 0.f, 1.f};
        const auto volume    = aurora::PackSceneMedium(fog);
        std::copy(volume.begin(), volume.end(), params.volume);

        aurora::PassResourceBindings bindings(shared::GetParticleSpritePassReflection());
        if (const auto r = bindings.UniformData(shared::ParticleSpritePassBindings::gParticleSprite, params);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleSpritePassBindings::gSpriteTexture, *image); std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Sampler(shared::ParticleSpritePassBindings::gSpriteSampler, spriteSampler);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleSpritePassBindings::gParticleTransmittance, stage.mediumLighting.transmittance);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleSpritePassBindings::gParticleCloudOpticalDepth, stage.mediumLighting.cloudOpticalDepth);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleSpritePassBindings::gParticleMultipleScattering, stage.mediumLighting.atmosphereIncident);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleSpritePassBindings::gParticleCloudScattering, stage.mediumLighting.cloudScattering);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Storage(shared::ParticleSpritePassBindings::gParticleStates, binding.stateBuffer);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Storage(shared::ParticleSpritePassBindings::gAliveIndices, binding.aliveIndexBuffer);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleSpritePassBindings::gSceneDepth, stage.depth);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Sampler(shared::ParticleSpritePassBindings::gDepthSampler, depthSampler);
            std::holds_alternative<aurora::FrameError>(r))
            return r;

        aurora::RasterDraw draw;
        draw.shader  = spriteShader;
        draw.blend   = BlendFor(renderer.blend);
        draw.scissor = {{0, 0}, stage.extent};
        draw.depth   = {true, false,
                        stage.view.view.depthMode == aurora::RenderDepthMode::REVERSE ? aurora::CompareOp::GREATER_OR_EQUAL
                                                                                      : aurora::CompareOp::LESS_OR_EQUAL};
        if (binding.indirectDraw) {
            draw.indirect = *binding.indirectDraw;
        } else {
            draw.command = {6u, binding.directCount, 0u, 0u};
        }

        const aurora::PassResourceBindings *groups[] = {&bindings};
        if (const auto applied = aurora::PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<aurora::FrameError>(applied))
            return applied;

        if (stage.temporalResponse.graph) {
            auto reactive               = draw;
            reactive.shader             = reactiveShader;
            reactive.blend.blendEn      = true;
            reactive.blend.colorBlendOp = reactive.blend.alphaBlendOp = aurora::BlendOp::ADD;
            reactive.blend.srcColor = reactive.blend.dstColor = reactive.blend.srcAlpha = reactive.blend.dstAlpha = aurora::BlendFactor::ONE;
            if (const auto applied = aurora::PassResourceBindings::Apply(context, reactive, groups);
                std::holds_alternative<aurora::FrameError>(applied))
                return applied;
            reactivePass.draws.push_back(std::move(reactive));
        }
        colorPass.draws.push_back(std::move(draw));
        return aurora::FrameOperationComplete{};
    }

    void SpriteRendererBackend::OnRetired()
    {
        spriteShader   = nullptr;
        reactiveShader = nullptr;
        spriteSampler  = nullptr;
        depthSampler   = nullptr;
        shaderBackend  = aurora::API::DEFAULT;
        shaderEpoch    = 0u;
    }

} // namespace sky::particle
