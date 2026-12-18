//
// Created on 2026/12/15.
//

#include "SceneDecalRenderer.h"

#include "SceneDecalPass.h"

#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <cstring>

namespace sky::aurora {
    namespace {
        constexpr uint32_t DECAL_MAGIC = 0x53444331; // "SDC1"

        struct DecalHeader {
            uint32_t magic = DECAL_MAGIC;
            uint32_t count = 0;
        };

        struct WireDecal {
            float    world[16]{};
            float    baseColor[4]{};
            float    surface[4]{};
            uint32_t sortOrder = 0;
            uint32_t pattern   = 0;
        };
        static_assert(sizeof(WireDecal) == 26 * sizeof(uint32_t));

        bool InvertMatrix4(const Matrix4 &m, Matrix4 &out) noexcept
        {
            const float *a = m.v;
            double       inv[16];

            inv[0] = double(a[5]) * a[10] * a[15] - double(a[5]) * a[11] * a[14] - double(a[9]) * a[6] * a[15] +
                     double(a[9]) * a[7] * a[14] + double(a[13]) * a[6] * a[11] - double(a[13]) * a[7] * a[10];
            inv[4] = -double(a[4]) * a[10] * a[15] + double(a[4]) * a[11] * a[14] + double(a[8]) * a[6] * a[15] -
                     double(a[8]) * a[7] * a[14] - double(a[12]) * a[6] * a[11] + double(a[12]) * a[7] * a[10];
            inv[8] = double(a[4]) * a[9] * a[15] - double(a[4]) * a[11] * a[13] - double(a[8]) * a[5] * a[15] +
                     double(a[8]) * a[7] * a[13] + double(a[12]) * a[5] * a[11] - double(a[12]) * a[7] * a[9];
            inv[12] = -double(a[4]) * a[9] * a[14] + double(a[4]) * a[10] * a[13] + double(a[8]) * a[5] * a[14] -
                      double(a[8]) * a[6] * a[13] - double(a[12]) * a[5] * a[10] + double(a[12]) * a[6] * a[9];

            inv[1] = -double(a[1]) * a[10] * a[15] + double(a[1]) * a[11] * a[14] + double(a[9]) * a[2] * a[15] -
                     double(a[9]) * a[3] * a[14] - double(a[13]) * a[2] * a[11] + double(a[13]) * a[3] * a[10];
            inv[5] = double(a[0]) * a[10] * a[15] - double(a[0]) * a[11] * a[14] - double(a[8]) * a[2] * a[15] +
                     double(a[8]) * a[3] * a[14] + double(a[12]) * a[2] * a[11] - double(a[12]) * a[3] * a[10];
            inv[9] = -double(a[0]) * a[9] * a[15] + double(a[0]) * a[11] * a[13] + double(a[8]) * a[1] * a[15] -
                     double(a[8]) * a[3] * a[13] - double(a[12]) * a[1] * a[11] + double(a[12]) * a[3] * a[9];
            inv[13] = double(a[0]) * a[9] * a[14] - double(a[0]) * a[10] * a[13] - double(a[8]) * a[1] * a[14] +
                      double(a[8]) * a[2] * a[13] + double(a[12]) * a[1] * a[10] - double(a[12]) * a[2] * a[9];

            inv[2] = double(a[1]) * a[6] * a[15] - double(a[1]) * a[7] * a[14] - double(a[5]) * a[2] * a[15] +
                     double(a[5]) * a[3] * a[14] + double(a[13]) * a[2] * a[7] - double(a[13]) * a[3] * a[6];
            inv[6] = -double(a[0]) * a[6] * a[15] + double(a[0]) * a[7] * a[14] + double(a[4]) * a[2] * a[15] -
                     double(a[4]) * a[3] * a[14] - double(a[12]) * a[2] * a[7] + double(a[12]) * a[3] * a[6];
            inv[10] = double(a[0]) * a[5] * a[15] - double(a[0]) * a[7] * a[13] - double(a[4]) * a[1] * a[15] +
                      double(a[4]) * a[3] * a[13] + double(a[12]) * a[1] * a[7] - double(a[12]) * a[3] * a[5];
            inv[14] = -double(a[0]) * a[5] * a[14] + double(a[0]) * a[6] * a[13] + double(a[4]) * a[1] * a[14] -
                      double(a[4]) * a[2] * a[13] - double(a[12]) * a[1] * a[6] + double(a[12]) * a[2] * a[5];

            inv[3] = -double(a[1]) * a[6] * a[11] + double(a[1]) * a[7] * a[10] + double(a[5]) * a[2] * a[11] -
                     double(a[5]) * a[3] * a[10] - double(a[9]) * a[2] * a[7] + double(a[9]) * a[3] * a[6];
            inv[7] = double(a[0]) * a[6] * a[11] - double(a[0]) * a[7] * a[10] - double(a[4]) * a[2] * a[11] +
                     double(a[4]) * a[3] * a[10] + double(a[8]) * a[2] * a[7] - double(a[8]) * a[3] * a[6];
            inv[11] = -double(a[0]) * a[5] * a[11] + double(a[0]) * a[7] * a[9] + double(a[4]) * a[1] * a[11] -
                      double(a[4]) * a[3] * a[9] - double(a[8]) * a[1] * a[7] + double(a[8]) * a[3] * a[5];
            inv[15] = double(a[0]) * a[5] * a[10] - double(a[0]) * a[6] * a[9] - double(a[4]) * a[1] * a[10] +
                      double(a[4]) * a[2] * a[9] + double(a[8]) * a[1] * a[6] - double(a[8]) * a[2] * a[5];

            const double det = double(a[0]) * inv[0] + double(a[1]) * inv[4] + double(a[2]) * inv[8] + double(a[3]) * inv[12];
            if (!std::isfinite(det) || std::abs(det) <= 1e-12) {
                return false;
            }
            const double invDet = 1.0 / det;
            for (int i = 0; i < 16; ++i) {
                const float v = static_cast<float>(inv[i] * invDet);
                if (!std::isfinite(v)) {
                    return false;
                }
                out.v[i] = v;
            }
            return true;
        }

        bool IsValidDecal(const SceneDecalDesc &d) noexcept
        {
            if (d.pattern >= SceneDecalPattern::END || !IsValidRenderTransform(d.world)) {
                return false;
            }
            for (float v : d.baseColor.v) {
                if (!std::isfinite(v) || v < 0.f || v > 1.f) {
                    return false;
                }
            }
            for (int i = 0; i < 4; ++i) {
                const float v = d.surface.v[i];
                if (!std::isfinite(v) || v < 0.f) {
                    return false;
                }
                if (i != 2 && v > 1.f) { // emissive (z) may exceed 1.0 in HDR
                    return false;
                }
            }
            Matrix4 inv;
            return InvertMatrix4(d.world, inv);
        }
    } // namespace

    bool ComputeDecalWorldToLocal(const Matrix4 &world, Matrix4 &outWorldToDecal) noexcept
    {
        if (!IsValidRenderTransform(world)) {
            return false;
        }
        return InvertMatrix4(world, outWorldToDecal);
    }

    bool EvaluateSceneDecalCpu(const SceneDecalDesc &decal, const Vector3 &worldPos, Vector4 &outColor) noexcept
    {
        Matrix4 worldToDecal;
        if (!IsValidDecal(decal) || !ComputeDecalWorldToLocal(decal.world, worldToDecal)) {
            return false;
        }
        const float lx = worldToDecal.v[0] * worldPos.x + worldToDecal.v[4] * worldPos.y + worldToDecal.v[8] * worldPos.z + worldToDecal.v[12];
        const float ly = worldToDecal.v[1] * worldPos.x + worldToDecal.v[5] * worldPos.y + worldToDecal.v[9] * worldPos.z + worldToDecal.v[13];
        const float lz = worldToDecal.v[2] * worldPos.x + worldToDecal.v[6] * worldPos.y + worldToDecal.v[10] * worldPos.z + worldToDecal.v[14];

        const float ax = std::abs(lx);
        const float ay = std::abs(ly);
        const float az = std::abs(lz);
        if (ax > 0.5f || ay > 0.5f || az > 0.5f) {
            return false;
        }

        const float verticalFade = std::clamp((0.5f - ay) * 5.f, 0.f, 1.f);
        float       patternMask  = 1.f;
        if (decal.pattern == SceneDecalPattern::ROAD_STRIPE) {
            const float u      = (lz + 0.5f) * 4.f;
            const float stripe = u - std::floor(u);
            patternMask        = stripe < 0.55f ? 1.f : 0.f;
        } else if (decal.pattern == SceneDecalPattern::RADIAL_STAIN) {
            const float r = std::sqrt(lx * lx + lz * lz) * 2.f;
            patternMask   = std::clamp(1.f - r * r, 0.f, 1.f);
        }

        const float alpha = std::clamp(decal.baseColor.w * decal.surface.w, 0.f, 1.f) * verticalFade * patternMask;
        if (alpha <= 1e-4f) {
            return false;
        }
        const float boost = 1.f + std::max(decal.surface.z, 0.f);
        outColor          = {decal.baseColor.x * boost, decal.baseColor.y * boost, decal.baseColor.z * boost, alpha};
        return true;
    }

    FrameExtensionPayload SceneDecalInput(Name feature, ViewportId output, std::span<const SceneDecalDesc> decals)
    {
        FrameExtensionPayload result;
        result.feature = feature;
        result.outputs = {output};
        const DecalHeader header{DECAL_MAGIC, static_cast<uint32_t>(decals.size())};
        result.bytes.resize(sizeof(DecalHeader) + decals.size() * sizeof(WireDecal));
        std::memcpy(result.bytes.data(), &header, sizeof(header));
        for (size_t i = 0; i < decals.size(); ++i) {
            WireDecal wire;
            std::memcpy(wire.world, decals[i].world.v, sizeof(wire.world));
            std::memcpy(wire.baseColor, decals[i].baseColor.v, sizeof(wire.baseColor));
            std::memcpy(wire.surface, decals[i].surface.v, sizeof(wire.surface));
            wire.sortOrder = decals[i].sortOrder;
            wire.pattern   = static_cast<uint32_t>(decals[i].pattern);
            std::memcpy(result.bytes.data() + sizeof(header) + i * sizeof(WireDecal), &wire, sizeof(wire));
        }
        return result;
    }

    bool IsSceneDecalInput(const FrameExtensionPayload &input)
    {
        uint32_t magic = 0;
        if (input.bytes.size() >= sizeof(magic)) {
            std::memcpy(&magic, input.bytes.data(), sizeof(magic));
        }
        return magic == DECAL_MAGIC;
    }

    std::optional<RendererError> ValidateSceneDecalInput(const FrameExtensionPayload &input)
    {
        const auto invalid = [] { return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid scene decal input"}; };
        if (input.outputs.size() != 1 || !input.outputs.front().IsValid() || !input.resources.empty() || input.bytes.size() < sizeof(DecalHeader)) {
            return invalid();
        }
        DecalHeader header;
        std::memcpy(&header, input.bytes.data(), sizeof(header));
        const uint64_t expectedBytes = sizeof(DecalHeader) + static_cast<uint64_t>(header.count) * sizeof(WireDecal);
        if (header.magic != DECAL_MAGIC || input.bytes.size() != expectedBytes) {
            return invalid();
        }
        for (uint32_t i = 0; i < header.count; ++i) {
            WireDecal wire;
            std::memcpy(&wire, input.bytes.data() + sizeof(header) + static_cast<size_t>(i) * sizeof(WireDecal), sizeof(wire));
            if (wire.pattern >= static_cast<uint32_t>(SceneDecalPattern::END)) {
                return invalid();
            }
            SceneDecalDesc desc;
            std::memcpy(desc.world.v, wire.world, sizeof(wire.world));
            std::memcpy(desc.baseColor.v, wire.baseColor, sizeof(wire.baseColor));
            std::memcpy(desc.surface.v, wire.surface, sizeof(wire.surface));
            desc.sortOrder = wire.sortOrder;
            desc.pattern   = static_cast<SceneDecalPattern>(wire.pattern);
            if (!IsValidDecal(desc)) {
                return invalid();
            }
        }
        return {};
    }

    std::variant<FrameError, std::vector<SceneDecalDesc>>
    ReadSceneDecalInput(const FrameGraphBuildContext &context, Name feature, ViewportId output)
    {
        std::vector<SceneDecalDesc> result;
        bool                        found = false;
        for (const auto &input : context.GetInputs().prepared->extensions) {
            if (input.feature != feature || !IsSceneDecalInput(input)) {
                continue;
            }
            if (const auto error = ValidateSceneDecalInput(input)) {
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
            }
            if (input.outputs.front() != output) {
                continue;
            }
            if (found) {
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Duplicate scene decal inputs"};
            }
            found = true;
            DecalHeader header;
            std::memcpy(&header, input.bytes.data(), sizeof(header));
            result.reserve(header.count);
            for (uint32_t i = 0; i < header.count; ++i) {
                WireDecal wire;
                std::memcpy(&wire, input.bytes.data() + sizeof(header) + static_cast<size_t>(i) * sizeof(WireDecal), sizeof(wire));
                SceneDecalDesc desc;
                std::memcpy(desc.world.v, wire.world, sizeof(wire.world));
                std::memcpy(desc.baseColor.v, wire.baseColor, sizeof(wire.baseColor));
                std::memcpy(desc.surface.v, wire.surface, sizeof(wire.surface));
                desc.sortOrder = wire.sortOrder;
                desc.pattern   = static_cast<SceneDecalPattern>(wire.pattern);
                result.push_back(desc);
            }
        }
        return result;
    }

    FrameOperationResult SceneDecalRenderer::Prepare(FrameFeaturePrepareContext &context, const ShaderResources &shaders)
    {
        if (decalShader) {
            return FrameOperationComplete{};
        }
        const ShaderTechnique technique{.vertex   = {.relativePath = "aurora/pipeline/Decal.slang", .entry = "VSMain"},
                                        .fragment = {.relativePath = "aurora/pipeline/Decal.slang", .entry = "FSMain"}};
        const auto            compiled = CompileShaderTechnique(shaders, context.GetRendererInfo().backend, technique);
        if (const auto *error = std::get_if<RendererError>(&compiled)) {
            return FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
        }
        const auto created = context.CreateShader(std::get<RenderTechniqueData>(compiled));
        if (const auto *error = std::get_if<FrameError>(&created)) {
            return *error;
        }
        decalShader = std::get<ShaderPtr>(created);
        return FrameOperationComplete{};
    }

    FrameOperationResult SceneDecalRenderer::Render(FrameGraphBuildContext         &context,
                                                    GraphImageHandle                colorTarget,
                                                    GraphImageHandle                sceneDepth,
                                                    Extent2D                        extent,
                                                    const Matrix4                  &viewProjection,
                                                    RenderDepthMode                 depthMode,
                                                    std::span<const SceneDecalDesc> decals)
    {
        if (decals.empty()) {
            return FrameOperationComplete{};
        }
        if (!decalShader) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Decal shader was not prepared before graph construction"};
        }
        Matrix4 invVp;
        if (!InvertMatrix4(viewProjection, invVp)) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Decal pass requires an invertible view-projection matrix"};
        }

        std::vector<size_t> order(decals.size());
        for (size_t i = 0; i < decals.size(); ++i) {
            order[i] = i;
        }
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return decals[a].sortOrder < decals[b].sortOrder;
        });

        FrameRasterPass pass;
        pass.color        = colorTarget;
        pass.load         = LoadOp::LOAD;
        pass.profileLabel = "scene.decals";
        pass.draws.reserve(order.size());

        BlendState alphaBlend;
        alphaBlend.blendEn      = true;
        alphaBlend.writeMask    = 0xF;
        alphaBlend.srcColor     = BlendFactor::SRC_ALPHA;
        alphaBlend.dstColor     = BlendFactor::ONE_MINUS_SRC_ALPHA;
        alphaBlend.colorBlendOp = BlendOp::ADD;
        alphaBlend.srcAlpha     = BlendFactor::ONE;
        alphaBlend.dstAlpha     = BlendFactor::ONE_MINUS_SRC_ALPHA;
        alphaBlend.alphaBlendOp = BlendOp::ADD;

        const bool reverseZ = depthMode == RenderDepthMode::REVERSE;
        for (const size_t idx : order) {
            const auto &decal = decals[idx];
            Matrix4 worldToDecal;
            if (!ComputeDecalWorldToLocal(decal.world, worldToDecal)) {
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Decal transform is not invertible"};
            }
            shared::SceneDecalParams params{};
            params.inverseViewProjection = invVp;
            params.worldToDecal          = worldToDecal;
            params.baseColor             = decal.baseColor;
            params.surface               = decal.surface;
            params.control               = {reverseZ ? 1.f : 0.f, static_cast<float>(extent.width), static_cast<float>(extent.height),
                                            static_cast<float>(static_cast<uint32_t>(decal.pattern))};

            PassResourceBindings bindings(shared::GetSceneDecalPassReflection());
            if (auto r = bindings.UniformData(shared::SceneDecalPassBindings::gSceneDecal, params); std::holds_alternative<FrameError>(r)) {
                return r;
            }
            if (auto r = bindings.Image(shared::SceneDecalPassBindings::gDecalSceneDepth, sceneDepth); std::holds_alternative<FrameError>(r)) {
                return r;
            }

            RasterDraw draw;
            draw.shader              = decalShader;
            draw.blend               = alphaBlend;
            draw.scissor             = {.offset = {.x = 0, .y = 0}, .extent = extent};
            draw.command.vertexCount = 3;
            const std::array<const PassResourceBindings *, 1> groups{&bindings};
            if (auto applied = PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<FrameError>(applied)) {
                return applied;
            }
            pass.draws.push_back(std::move(draw));
        }

        return context.Raster(std::move(pass));
    }

    void SceneDecalRenderer::Reset()
    {
        decalShader.Reset(nullptr);
    }

} // namespace sky::aurora
