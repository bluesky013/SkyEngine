#include "MeshRendererBackend.h"

#include "ParticleMeshPass.h"
#include "ParticleMeshPrimitives.h"

#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <particle/ParticleGpuLayout.h>
#include <span>

namespace sky::particle {
    namespace {
        aurora::BlendState MeshBlendFor(ParticleBlendMode mode)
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

    aurora::FrameOperationResult MeshRendererBackend::Prepare(aurora::FrameFeaturePrepareContext &context,
                                                              const aurora::ShaderResources      &files,
                                                              bool                                needReactive)
    {
        const auto info       = context.GetRendererInfo();
        const bool sameDevice = shaderBackend == info.backend && shaderEpoch == info.deviceEpoch;
        if (sameDevice && meshShader && (!needReactive || reactiveShader))
            return aurora::FrameOperationComplete{};
        if (files.mode == aurora::ShaderResourceMode::DEVELOPMENT && !files.sources)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle mesh shader sources are unavailable"};

        aurora::ShaderTechnique technique;
        technique.vertex   = {.relativePath = "particle/ParticleMeshRender.slang", .entry = "VSMain"};
        technique.fragment = {.relativePath = "particle/ParticleMeshRender.slang", .entry = "FSMain"};

        auto preparedShader = sameDevice ? meshShader : aurora::ShaderPtr{};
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
            technique.fragment.entry   = "FSReactive";
            const auto reactiveProgram = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&reactiveProgram))
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, error->message};
            const auto reactive = context.CreateShader(std::get<aurora::RenderTechniqueData>(reactiveProgram));
            if (const auto *error = std::get_if<aurora::FrameError>(&reactive))
                return *error;
            nextReactive = std::get<aurora::ShaderPtr>(reactive);
        }

        if (!sameDevice) {
            meshSampler = nullptr;
            for (auto &p : primitives) {
                p.buffer        = nullptr;
                p.uploaded      = false;
                p.cachedGraphId = 0u;
                p.cachedHandle  = {};
            }
        }

        for (size_t i = 0u; i < primitives.size(); ++i) {
            const auto prim = static_cast<ParticleMeshPrimitive>(i);
            if (prim == ParticleMeshPrimitive::ASSET)
                continue;
            auto &slot = primitives[i];
            if (slot.buffer)
                continue;
            slot.cpuVertices = BuildPrimitiveMeshVertices(prim);
            slot.vertexCount = static_cast<uint32_t>(slot.cpuVertices.size() / 2u);
            aurora::Buffer::Descriptor desc;
            desc.size   = static_cast<uint64_t>(slot.cpuVertices.size()) * sizeof(Vector4);
            desc.memory = aurora::MemoryType::GPU_ONLY;
            desc.usage  = aurora::BufferUsageFlagBit::STORAGE | aurora::BufferUsageFlagBit::TRANSFER_DST;
            auto created = context.CreatePersistentBuffer(desc);
            if (const auto *err = std::get_if<aurora::FrameError>(&created))
                return *err;
            slot.buffer        = std::get<aurora::BufferPtr>(std::move(created));
            slot.uploaded      = false;
            slot.cachedGraphId = 0u;
        }

        meshShader     = std::move(preparedShader);
        reactiveShader = std::move(nextReactive);
        shaderBackend  = info.backend;
        shaderEpoch    = info.deviceEpoch;
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult MeshRendererBackend::EncodeDraw(aurora::FrameGraphBuildContext        &context,
                                                                 const aurora::SceneRenderStageContext &stage,
                                                                 const aurora::FrameExtensionPayload   &payload,
                                                                 const ParticleRenderDataBinding       &binding,
                                                                 const ParticleDecodedRenderer         &renderer,
                                                                 aurora::FrameRasterPass               &colorPass,
                                                                 aurora::FrameRasterPass               &reactivePass)
    {
        if (!meshShader || (stage.temporalResponse.graph && !reactiveShader))
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle mesh shader is not prepared"};
        if (renderer.textureResourceIndex >= payload.resources.size())
            return aurora::FrameOperationComplete{};

        const bool hasGpuMeshIndirect =
            (renderer.rendererIndex < binding.gpuMeshIndirectDraws.size() && binding.gpuMeshIndirectDraws[renderer.rendererIndex].has_value());
        if (!hasGpuMeshIndirect && binding.directCount == 0u)
            return aurora::FrameOperationComplete{};

        const auto image = context.ResolveImage(payload.resources[renderer.textureResourceIndex]);
        if (!image)
            return aurora::FrameOperationComplete{};

        const auto target = context.GetOutput(stage.view.view.output);
        if (!target)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Particle mesh output target unavailable"};

        if (!meshSampler) {
            aurora::Sampler::Descriptor sampler;
            sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = aurora::WrapMode::REPEAT;
            const auto created                                                 = context.CreateSampler(sampler);
            if (const auto *error = std::get_if<aurora::FrameError>(&created))
                return *error;
            meshSampler = std::get<aurora::SamplerPtr>(created);
        }

        GpuMeshRenderParams meshCfg;
        if (!renderer.paramBlockBytes.empty())
            (void)ReadGpuParamBlock(renderer.paramBlockBytes, 0u, meshCfg);

        aurora::RasterBufferRange meshVertRange;
        uint32_t                  vertexCount  = 0u;
        PrimitiveBuffer          *uploadedSlot = nullptr;
        constexpr size_t          kTriBytes    = 6u * sizeof(Vector4);
        constexpr size_t          kVertBytes   = 2u * sizeof(Vector4);
        if (!renderer.meshVertexBytes.empty() && (renderer.meshVertexBytes.size() % kTriBytes) == 0u) {
            const auto upVerts = context.Upload(renderer.meshVertexBytes, aurora::BufferUsageFlagBit::STORAGE);
            if (const auto *err = std::get_if<aurora::FrameError>(&upVerts))
                return *err;
            meshVertRange = std::get<aurora::RasterBufferRange>(upVerts);
            vertexCount   = static_cast<uint32_t>(renderer.meshVertexBytes.size() / kVertBytes);
        } else {
            const uint32_t primRaw = static_cast<uint32_t>(
                std::clamp(meshCfg.flags.x, 0.f, static_cast<float>(static_cast<uint32_t>(ParticleMeshPrimitive::END) - 1u)) + 0.5f);
            const auto   prim    = (primRaw < static_cast<uint32_t>(ParticleMeshPrimitive::END) &&
                                    static_cast<ParticleMeshPrimitive>(primRaw) != ParticleMeshPrimitive::ASSET)
                                       ? static_cast<ParticleMeshPrimitive>(primRaw)
                                       : ParticleMeshPrimitive::CUBE;
            const size_t primIdx = static_cast<size_t>(prim);
            auto        &slot    = primitives[primIdx];
            if (!slot.buffer || slot.vertexCount == 0u)
                return aurora::FrameOperationComplete{};
            const uint64_t graphId = binding.stateBuffer.buffer.graph;
            if (slot.cachedGraphId != graphId) {
                const auto initState = slot.uploaded ? aurora::CopyBufferState::SHADER_READ : aurora::CopyBufferState::COMMON;
                const auto imp       = context.ImportBuffer(slot.buffer, initState, aurora::CopyBufferState::SHADER_READ, slot.uploaded);
                if (const auto *err = std::get_if<aurora::FrameError>(&imp))
                    return *err;
                slot.cachedHandle  = std::get<aurora::GraphBufferHandle>(imp);
                slot.cachedGraphId = graphId;
            }
            if (!slot.uploaded) {
                const auto up = context.Upload(std::as_bytes(std::span{slot.cpuVertices}), aurora::BufferUsageFlagBit::STORAGE);
                if (const auto *err = std::get_if<aurora::FrameError>(&up))
                    return *err;
                const auto &srcRange = std::get<aurora::RasterBufferRange>(up);
                if (const auto c = context.Copy(
                        aurora::BufferCopyPass{srcRange.buffer, slot.cachedHandle, srcRange.offset, 0u, srcRange.size, true, "particle.mesh.upload"});
                    std::holds_alternative<aurora::FrameError>(c))
                    return c;
                uploadedSlot = &slot;
            }
            meshVertRange = {slot.cachedHandle, 0u, static_cast<uint64_t>(slot.cpuVertices.size()) * sizeof(Vector4)};
            vertexCount   = slot.vertexCount;
        }

        if (vertexCount == 0u)
            return aurora::FrameOperationComplete{};

        auto sceneToLogical = aurora::RenderIdentityMatrix();
        sceneToLogical.v[5] = -1.f;

        shared::ParticleMeshParams params{};
        params.viewProjection    = target->logicalToClip * sceneToLogical * stage.view.view.projection * stage.view.view.view;
        params.emitterToWorld    = binding.emitterToWorld;
        const auto viewInv       = stage.view.view.view.Inverse();
        params.cameraRight       = {viewInv.v[0], viewInv.v[1], viewInv.v[2], 0.f};
        params.cameraUp          = {viewInv.v[4], viewInv.v[5], viewInv.v[6], 0.f};
        params.cameraPosition    = {viewInv.v[12], viewInv.v[13], viewInv.v[14], stage.view.view.projection.v[15] != 0.f ? 1.f : 0.f};

        const auto fog           = stage.medium.value_or(aurora::SceneHeightFog{});
        params.medium            = {fog.extinction, fog.baseHeight, 1.f / fog.scaleHeight, fog.maxDistance};
        params.mediumColor       = {fog.color.x, fog.color.y, fog.color.z,
                                    renderer.blend == ParticleBlendMode::ALPHA ? 0.f
                                    : renderer.blend == ParticleBlendMode::PREMULTIPLIED ? 1.f
                                                                                         : 2.f};
        params.meshScaleEmissive = meshCfg.scaleEmissive;
        params.meshFlags         = {binding.simSpace == ParticleSimSpace::LOCAL ? 1.f : 0.f, binding.useIndirection ? 1.f : 0.f,
                                    meshCfg.flags.y, meshCfg.flags.z};
        params.lightDir          = {0.4f, 0.85f, 0.35f, 0.f};
        const auto volume        = aurora::PackSceneMedium(fog);
        std::copy(volume.begin(), volume.end(), params.volume);

        aurora::PassResourceBindings bindings(shared::GetParticleMeshPassReflection());
        if (const auto r = bindings.UniformData(shared::ParticleMeshPassBindings::gParticleMesh, params);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleMeshPassBindings::gMeshTexture, *image); std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Sampler(shared::ParticleMeshPassBindings::gMeshSampler, meshSampler);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleMeshPassBindings::gMeshTransmittance, stage.mediumLighting.transmittance);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleMeshPassBindings::gMeshCloudOpticalDepth, stage.mediumLighting.cloudOpticalDepth);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleMeshPassBindings::gMeshMultipleScattering, stage.mediumLighting.atmosphereIncident);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleMeshPassBindings::gMeshCloudScattering, stage.mediumLighting.cloudScattering);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Storage(shared::ParticleMeshPassBindings::gParticleStates, binding.stateBuffer);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Storage(shared::ParticleMeshPassBindings::gAliveIndices, binding.aliveIndexBuffer);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Storage(shared::ParticleMeshPassBindings::gMeshVertices, meshVertRange);
            std::holds_alternative<aurora::FrameError>(r))
            return r;

        aurora::RasterDraw draw;
        draw.shader  = meshShader;
        draw.blend   = MeshBlendFor(renderer.blend);
        draw.scissor = {{0, 0}, stage.extent};
        draw.depth   = {true, false,
                        stage.view.view.depthMode == aurora::RenderDepthMode::REVERSE ? aurora::CompareOp::GREATER_OR_EQUAL
                                                                                      : aurora::CompareOp::LESS_OR_EQUAL};
        if (hasGpuMeshIndirect) {
            draw.indirect = *binding.gpuMeshIndirectDraws[renderer.rendererIndex];
        } else {
            draw.command = {vertexCount, binding.directCount, 0u, 0u};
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
        if (uploadedSlot)
            uploadedSlot->uploaded = true;
        colorPass.draws.push_back(std::move(draw));
        return aurora::FrameOperationComplete{};
    }

    void MeshRendererBackend::OnRetired()
    {
        meshShader     = nullptr;
        reactiveShader = nullptr;
        meshSampler    = nullptr;
        for (auto &p : primitives) {
            p.buffer        = nullptr;
            p.uploaded      = false;
            p.cachedGraphId = 0u;
            p.cachedHandle  = {};
        }
        shaderBackend = aurora::API::DEFAULT;
        shaderEpoch   = 0u;
    }

} // namespace sky::particle
