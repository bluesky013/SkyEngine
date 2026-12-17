#include "RibbonRendererBackend.h"

#include "ParticleRibbonPass.h"

#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <particle/ParticleGpuLayout.h>
#include <span>

namespace sky::particle {
    namespace {
        aurora::BlendState RibbonBlendFor(ParticleBlendMode mode)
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

        Vector3 TransformPoint(const Matrix4 &m, const Vector3 &p) noexcept
        {
            return {m.v[0] * p.x + m.v[4] * p.y + m.v[8] * p.z + m.v[12],
                    m.v[1] * p.x + m.v[5] * p.y + m.v[9] * p.z + m.v[13],
                    m.v[2] * p.x + m.v[6] * p.y + m.v[10] * p.z + m.v[14]};
        }

        Vector3 TransformDir(const Matrix4 &m, const Vector3 &d) noexcept
        {
            return {m.v[0] * d.x + m.v[4] * d.y + m.v[8] * d.z,
                    m.v[1] * d.x + m.v[5] * d.y + m.v[9] * d.z,
                    m.v[2] * d.x + m.v[6] * d.y + m.v[10] * d.z};
        }

        Vector3 SafeNorm(const Vector3 &v, const Vector3 &fallback) noexcept
        {
            const float l2 = v.x * v.x + v.y * v.y + v.z * v.z;
            if (l2 > 1e-10f) {
                const float inv = 1.f / std::sqrt(l2);
                return {v.x * inv, v.y * inv, v.z * inv};
            }
            return fallback;
        }
    } // namespace

    aurora::FrameOperationResult RibbonRendererBackend::Prepare(aurora::FrameFeaturePrepareContext &context,
                                                                const aurora::ShaderResources      &files,
                                                                bool                                needReactive)
    {
        ++frameCounter;
        std::erase_if(emitterTrails, [&](const auto &kv) { return frameCounter - kv.second.lastSeenFrame > 180u; });

        const auto info       = context.GetRendererInfo();
        const bool sameDevice = shaderBackend == info.backend && shaderEpoch == info.deviceEpoch;
        if (sameDevice && ribbonShader && (!needReactive || reactiveShader))
            return aurora::FrameOperationComplete{};
        if (files.mode == aurora::ShaderResourceMode::DEVELOPMENT && !files.sources)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle ribbon shader sources are unavailable"};

        aurora::ShaderTechnique technique;
        technique.vertex   = {.relativePath = "particle/ParticleRibbonRender.slang", .entry = "VSMain"};
        technique.fragment = {.relativePath = "particle/ParticleRibbonRender.slang", .entry = "FSMain"};

        auto preparedShader = sameDevice ? ribbonShader : aurora::ShaderPtr{};
        if (!preparedShader) {
            auto compiled = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&compiled))
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, error->message};
            auto shader = context.CreateShader(std::get<aurora::RenderTechniqueData>(compiled));
            if (const auto *error = std::get_if<aurora::FrameError>(&shader))
                return *error;
            preparedShader = std::get<aurora::ShaderPtr>(shader);
        }

        auto nextReactive = sameDevice ? reactiveShader : aurora::ShaderPtr{};
        if (needReactive && !nextReactive) {
            technique.fragment.entry = "FSReactive";
            auto reactiveProgram     = aurora::CompileShaderTechnique(files, info.backend, technique);
            if (const auto *error = std::get_if<aurora::RendererError>(&reactiveProgram))
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, error->message};
            auto reactive = context.CreateShader(std::get<aurora::RenderTechniqueData>(reactiveProgram));
            if (const auto *error = std::get_if<aurora::FrameError>(&reactive))
                return *error;
            nextReactive = std::get<aurora::ShaderPtr>(reactive);
        }

        if (!sameDevice)
            ribbonSampler = nullptr;
        ribbonShader   = std::move(preparedShader);
        reactiveShader = std::move(nextReactive);
        shaderBackend  = info.backend;
        shaderEpoch    = info.deviceEpoch;
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult RibbonRendererBackend::EncodeDraw(aurora::FrameGraphBuildContext        &context,
                                                                   const aurora::SceneRenderStageContext &stage,
                                                                   const aurora::FrameExtensionPayload   &payload,
                                                                   const ParticleRenderDataBinding       &binding,
                                                                   const ParticleDecodedRenderer         &renderer,
                                                                   aurora::FrameRasterPass               &colorPass,
                                                                   aurora::FrameRasterPass               &reactivePass)
    {
        if (!ribbonShader || (stage.temporalResponse.graph && !reactiveShader))
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle ribbon shader is not prepared"};
        if (renderer.textureResourceIndex >= payload.resources.size())
            return aurora::FrameOperationComplete{};
        if (binding.cpuStates.empty())
            return aurora::FrameOperationComplete{};

        const auto image = context.ResolveImage(payload.resources[renderer.textureResourceIndex]);
        if (!image)
            return aurora::FrameOperationComplete{};

        const auto target = context.GetOutput(stage.view.view.output);
        if (!target)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Particle ribbon output target unavailable"};

        if (!ribbonSampler) {
            aurora::Sampler::Descriptor sampler;
            sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = aurora::WrapMode::CLAMP_TO_EDGE;
            auto created                                                       = context.CreateSampler(sampler);
            if (const auto *error = std::get_if<aurora::FrameError>(&created))
                return *error;
            ribbonSampler = std::get<aurora::SamplerPtr>(created);
        }

        GpuRibbonRenderParams ribbonCfg;
        if (!renderer.paramBlock.empty())
            (void)ReadGpuParamBlock(renderer.paramBlock, 0u, ribbonCfg);

        const float    baseHalfW  = std::max(0.002f, ribbonCfg.widthTessFace.x * 0.5f);
        const uint32_t tess       = std::clamp(static_cast<uint32_t>(ribbonCfg.widthTessFace.y + 0.5f), 1u, 32u);
        const bool     faceCamera = ribbonCfg.widthTessFace.z > 0.5f;
        const size_t   maxPoints  = static_cast<size_t>(std::clamp(tess * 4u + 4u, 8u, 36u));
        const bool     isLocal    = (binding.simSpace == ParticleSimSpace::LOCAL);

        auto &trailState         = emitterTrails[binding.instanceId];
        trailState.lastSeenFrame = frameCounter;

        // Update trajectory ring buffers at most once per world revision so multi-viewport renders stay identical.
        if (trailState.lastRevision != binding.worldRevision) {
            for (auto &[seed, track] : trailState.tracks)
                track.seenThisRev = false;

            for (const auto &s : binding.cpuStates) {
                const Vector3 worldPos = isLocal ? TransformPoint(binding.emitterToWorld, s.position) : s.position;
                const Vector3 worldVel = isLocal ? TransformDir(binding.emitterToWorld, s.velocity) : s.velocity;
                auto         &track    = trailState.tracks[s.seed];
                const bool    reset    = track.points.empty() || (s.age + 1e-4f < track.lastAge);
                if (reset) {
                    track.points.clear();
                    const float speed2 = worldVel.x * worldVel.x + worldVel.y * worldVel.y + worldVel.z * worldVel.z;
                    if (speed2 > 1e-4f) {
                        const Vector3 backPos{worldPos.x - worldVel.x * 0.025f, worldPos.y - worldVel.y * 0.025f,
                                              worldPos.z - worldVel.z * 0.025f};
                        track.points.push_back({backPos, s.color, s.size});
                    }
                    track.points.push_back({worldPos, s.color, s.size});
                } else {
                    const auto   &last = track.points.back();
                    const Vector3 diff{worldPos.x - last.position.x, worldPos.y - last.position.y, worldPos.z - last.position.z};
                    const float   d2 = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
                    if (d2 >= 2.5e-5f || track.points.size() < 2u) {
                        track.points.push_back({worldPos, s.color, s.size});
                        while (track.points.size() > maxPoints)
                            track.points.pop_front();
                    } else {
                        track.points.back() = {worldPos, s.color, s.size};
                    }
                }
                track.lastAge     = s.age;
                track.seenThisRev = true;
            }
            std::erase_if(trailState.tracks, [](const auto &kv) { return !kv.second.seenThisRev; });
            trailState.lastRevision = binding.worldRevision;
        }

        // Pack smooth mitered camera-facing ribbon segments (6 float4s per segment).
        segmentScratch.clear();
        std::vector<Vector3> tangents;
        for (const auto &[seed, track] : trailState.tracks) {
            const size_t n = track.points.size();
            if (n < 2u)
                continue;
            tangents.resize(n);
            for (size_t i = 0; i < n; ++i) {
                const Vector3 &prev = track.points[i > 0u ? i - 1u : 0u].position;
                const Vector3 &next = track.points[i + 1u < n ? i + 1u : n - 1u].position;
                tangents[i]         = SafeNorm({next.x - prev.x, next.y - prev.y, next.z - prev.z}, {0.f, 1.f, 0.f});
            }
            const float invDenom = 1.f / static_cast<float>(n - 1u);
            for (size_t i = 0; i + 1u < n; ++i) {
                const auto &pA = track.points[i];
                const auto &pB = track.points[i + 1u];
                // u = 0 at newest head (i == n-1), u = 1 at oldest tail (i == 0).
                const float uA = 1.f - static_cast<float>(i) * invDenom;
                const float uB = 1.f - static_cast<float>(i + 1u) * invDenom;

                const float lifeRatioA = std::max(0.f, 1.f - uA);
                const float lifeRatioB = std::max(0.f, 1.f - uB);
                const float hwA        = baseHalfW * (0.08f + 0.92f * std::pow(lifeRatioA, 0.85f));
                const float hwB        = baseHalfW * (0.08f + 0.92f * std::pow(lifeRatioB, 0.85f));
                const float fadeA      = std::pow(lifeRatioA, 1.45f);
                const float fadeB      = std::pow(lifeRatioB, 1.45f);

                segmentScratch.push_back({pA.position.x, pA.position.y, pA.position.z, hwA});
                segmentScratch.push_back({pB.position.x, pB.position.y, pB.position.z, hwB});
                segmentScratch.push_back({tangents[i].x, tangents[i].y, tangents[i].z, uA});
                segmentScratch.push_back({tangents[i + 1u].x, tangents[i + 1u].y, tangents[i + 1u].z, uB});
                segmentScratch.push_back({pA.color.r * fadeA, pA.color.g * fadeA, pA.color.b * fadeA, pA.color.a * fadeA});
                segmentScratch.push_back({pB.color.r * fadeB, pB.color.g * fadeB, pB.color.b * fadeB, pB.color.a * fadeB});
            }
        }

        const uint32_t segmentCount = static_cast<uint32_t>(segmentScratch.size() / 6u);
        if (segmentCount == 0u)
            return aurora::FrameOperationComplete{};

        const auto uploadedSegs = context.Upload(std::as_bytes(std::span{segmentScratch}), aurora::BufferUsageFlagBit::STORAGE);
        if (const auto *e = std::get_if<aurora::FrameError>(&uploadedSegs))
            return *e;

        auto sceneToLogical = aurora::RenderIdentityMatrix();
        sceneToLogical.v[5] = -1.f;

        shared::ParticleRibbonParams params{};
        params.viewProjection = target->logicalToClip * sceneToLogical * stage.view.view.projection * stage.view.view.view;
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
        params.ribbonParams = {faceCamera ? 1.f : 0.f, 0.f, 0.f, 0.f};
        const auto volume   = aurora::PackSceneMedium(fog);
        std::copy(volume.begin(), volume.end(), params.volume);

        aurora::PassResourceBindings bindings(shared::GetParticleRibbonPassReflection());
        if (const auto r = bindings.UniformData(shared::ParticleRibbonPassBindings::gParticleRibbon, params);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleRibbonPassBindings::gRibbonTexture, *image); std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Sampler(shared::ParticleRibbonPassBindings::gRibbonSampler, ribbonSampler);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleRibbonPassBindings::gRibbonTransmittance, stage.mediumLighting.transmittance);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleRibbonPassBindings::gRibbonCloudOpticalDepth, stage.mediumLighting.cloudOpticalDepth);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleRibbonPassBindings::gRibbonMultipleScattering, stage.mediumLighting.atmosphereIncident);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Image(shared::ParticleRibbonPassBindings::gRibbonCloudScattering, stage.mediumLighting.cloudScattering);
            std::holds_alternative<aurora::FrameError>(r))
            return r;
        if (const auto r = bindings.Storage(shared::ParticleRibbonPassBindings::gRibbonSegments, std::get<aurora::RasterBufferRange>(uploadedSegs));
            std::holds_alternative<aurora::FrameError>(r))
            return r;

        aurora::RasterDraw draw;
        draw.shader  = ribbonShader;
        draw.blend   = RibbonBlendFor(renderer.blend);
        draw.scissor = {{0, 0}, stage.extent};
        draw.depth   = {true, false,
                        stage.view.view.depthMode == aurora::RenderDepthMode::REVERSE ? aurora::CompareOp::GREATER_OR_EQUAL
                                                                                      : aurora::CompareOp::LESS_OR_EQUAL};
        draw.command = {6u, segmentCount, 0u, 0u};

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

    void RibbonRendererBackend::OnRetired()
    {
        ribbonShader   = nullptr;
        reactiveShader = nullptr;
        ribbonSampler  = nullptr;
        emitterTrails.clear();
        segmentScratch.clear();
        shaderBackend = aurora::API::DEFAULT;
        shaderEpoch   = 0u;
    }

} // namespace sky::particle
