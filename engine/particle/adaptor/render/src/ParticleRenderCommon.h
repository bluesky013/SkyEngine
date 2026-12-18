//
// Shared private helpers for particle renderer backends.
//

#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <aurora/rhi/Core.h>
#include <aurora/shader/ShaderTechnique.h>
#include <particle/ParticleTypes.h>

#include <cstdint>
#include <utility>
#include <variant>

namespace sky::particle {

    inline aurora::BlendState ParticleBlendState(ParticleBlendMode mode)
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

    // Compiles main/reactive particle shaders on device change and commits only after onBeforeCommit succeeds.
    template <typename OnBeforeCommit>
    inline aurora::FrameOperationResult PrepareParticleShaders(aurora::FrameFeaturePrepareContext &context,
                                                               const aurora::ShaderResources      &files,
                                                               const char                         *shaderPath,
                                                               const char                         *missingSourcesMsg,
                                                               bool                                needReactive,
                                                               aurora::ShaderPtr                  &mainShader,
                                                               aurora::ShaderPtr                  &reactiveShader,
                                                               aurora::API                        &shaderBackend,
                                                               uint64_t                           &shaderEpoch,
                                                               OnBeforeCommit                    &&onBeforeCommit)
    {
        const auto info       = context.GetRendererInfo();
        const bool sameDevice = shaderBackend == info.backend && shaderEpoch == info.deviceEpoch;
        if (sameDevice && mainShader && (!needReactive || reactiveShader)) {
            return aurora::FrameOperationComplete{};
        }
        if (files.mode == aurora::ShaderResourceMode::DEVELOPMENT && !files.sources) {
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, missingSourcesMsg};
        }

        aurora::ShaderTechnique technique;
        technique.vertex   = {.relativePath = shaderPath, .entry = "VSMain"};
        technique.fragment = {.relativePath = shaderPath, .entry = "FSMain"};

        auto preparedShader = sameDevice ? mainShader : aurora::ShaderPtr{};
        if (!preparedShader) {
            const auto compiled = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&compiled)) {
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, error->message};
            }
            const auto shader = context.CreateShader(std::get<aurora::RenderTechniqueData>(compiled));
            if (const auto *error = std::get_if<aurora::FrameError>(&shader)) {
                return *error;
            }
            preparedShader = std::get<aurora::ShaderPtr>(shader);
        }

        auto nextReactive = sameDevice ? reactiveShader : aurora::ShaderPtr{};
        if (needReactive && !nextReactive) {
            technique.fragment.entry   = "FSReactive";
            const auto reactiveProgram = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&reactiveProgram)) {
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, error->message};
            }
            const auto reactive = context.CreateShader(std::get<aurora::RenderTechniqueData>(reactiveProgram));
            if (const auto *error = std::get_if<aurora::FrameError>(&reactive)) {
                return *error;
            }
            nextReactive = std::get<aurora::ShaderPtr>(reactive);
        }

        const auto extra = onBeforeCommit(sameDevice);
        if (const auto *error = std::get_if<aurora::FrameError>(&extra)) {
            return *error;
        }

        mainShader     = std::move(preparedShader);
        reactiveShader = std::move(nextReactive);
        shaderBackend  = info.backend;
        shaderEpoch    = info.deviceEpoch;
        return aurora::FrameOperationComplete{};
    }

} // namespace sky::particle
