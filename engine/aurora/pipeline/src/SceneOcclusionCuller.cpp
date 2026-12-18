//
// Created on 2026/12/15.
//

#include <aurora/pipeline/SceneOcclusionCuller.h>

#include "GpuCullPass.h"
#include "HiZPass.h"

#include <algorithm>
#include <aurora/rdg/FrameBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <cstring>

namespace sky::aurora {
    namespace {
        Vector4 NormalizePlane(float a, float b, float c, float d) noexcept
        {
            const float len = std::sqrt(a * a + b * b + c * c);
            if (!std::isfinite(len) || len <= 1e-8f) {
                return {0.f, 0.f, 0.f, 0.f};
            }
            const float inv = 1.f / len;
            return {a * inv, b * inv, c * inv, d * inv};
        }

        float ReduceDepth(float a, float b, bool reverseZ) noexcept
        {
            return reverseZ ? std::min(a, b) : std::max(a, b);
        }

        bool FrustumTestAabbCpu(const AABB &bounds, const std::array<Vector4, 6> &planes) noexcept
        {
            for (const auto &p : planes) {
                const float px = p.x >= 0.f ? bounds.max.x : bounds.min.x;
                const float py = p.y >= 0.f ? bounds.max.y : bounds.min.y;
                const float pz = p.z >= 0.f ? bounds.max.z : bounds.min.z;
                if (p.x * px + p.y * py + p.z * pz + p.w < 0.f) {
                    return false;
                }
            }
            return true;
        }

        float SampleHiZMipNearest(const HiZPyramidCpu &hiZ, uint32_t mip, float u, float v) noexcept
        {
            const uint32_t clampedMip = std::min<uint32_t>(mip, static_cast<uint32_t>(hiZ.mips.size() - 1));
            const auto    &ext        = hiZ.extents[clampedMip];
            const auto    &data       = hiZ.mips[clampedMip];
            const uint32_t tx         = std::min<uint32_t>(static_cast<uint32_t>(std::clamp(u, 0.f, 1.f) * static_cast<float>(ext.width)),
                                                           ext.width > 0 ? ext.width - 1 : 0);
            const uint32_t ty         = std::min<uint32_t>(static_cast<uint32_t>(std::clamp(v, 0.f, 1.f) * static_cast<float>(ext.height)),
                                                           ext.height > 0 ? ext.height - 1 : 0);
            return data[static_cast<size_t>(ty) * ext.width + tx];
        }

        bool HiZOcclusionTestAabbCpu(const AABB &bounds, const Matrix4 &vp, const HiZPyramidCpu &hiZ) noexcept
        {
            if (hiZ.mips.empty() || hiZ.baseWidth == 0 || hiZ.baseHeight == 0) {
                return true;
            }
            float minU         = 1.f;
            float minV         = 1.f;
            float maxU         = 0.f;
            float maxV         = 0.f;
            float nearestDepth = hiZ.reverseZ ? 0.f : 1.f;

            for (uint32_t c = 0; c < 8; ++c) {
                const float x = (c & 1u) != 0u ? bounds.max.x : bounds.min.x;
                const float y = (c & 2u) != 0u ? bounds.max.y : bounds.min.y;
                const float z = (c & 4u) != 0u ? bounds.max.z : bounds.min.z;

                const float cx = vp.v[0] * x + vp.v[4] * y + vp.v[8] * z + vp.v[12];
                const float cy = vp.v[1] * x + vp.v[5] * y + vp.v[9] * z + vp.v[13];
                const float cz = vp.v[2] * x + vp.v[6] * y + vp.v[10] * z + vp.v[14];
                const float cw = vp.v[3] * x + vp.v[7] * y + vp.v[11] * z + vp.v[15];

                if (!std::isfinite(cw) || cw <= 1e-5f) {
                    return true;
                }
                const float invW = 1.f / cw;
                const float u    = std::clamp(cx * invW * 0.5f + 0.5f, 0.f, 1.f);
                const float v    = std::clamp(-cy * invW * 0.5f + 0.5f, 0.f, 1.f);
                const float ndcZ = std::clamp(cz * invW, 0.f, 1.f);
                minU             = std::min(minU, u);
                minV             = std::min(minV, v);
                maxU             = std::max(maxU, u);
                maxV             = std::max(maxV, v);
                nearestDepth     = hiZ.reverseZ ? std::max(nearestDepth, ndcZ) : std::min(nearestDepth, ndcZ);
            }

            const float    rectW  = (maxU - minU) * static_cast<float>(hiZ.baseWidth);
            const float    rectH  = (maxV - minV) * static_cast<float>(hiZ.baseHeight);
            const float    maxDim = std::max({rectW, rectH, 1.f});
            const uint32_t maxMip = static_cast<uint32_t>(hiZ.mips.size() - 1);
            const uint32_t mip    = std::min<uint32_t>(static_cast<uint32_t>(std::max(0.f, std::ceil(std::log2(maxDim)))), maxMip);

            const float d00 = SampleHiZMipNearest(hiZ, mip, minU, minV);
            const float d10 = SampleHiZMipNearest(hiZ, mip, maxU, minV);
            const float d01 = SampleHiZMipNearest(hiZ, mip, minU, maxV);
            const float d11 = SampleHiZMipNearest(hiZ, mip, maxU, maxV);

            if (hiZ.reverseZ) {
                const float farthestOccluder = std::min({d00, d10, d01, d11});
                return nearestDepth >= farthestOccluder;
            }
            const float farthestOccluder = std::max({d00, d10, d01, d11});
            return nearestDepth <= farthestOccluder;
        }

        FrameOperationResult
        CompileCompute(FrameFeaturePrepareContext &context, const ShaderResources &shaders, API backend, const char *path, ShaderPtr &out)
        {
            if (out) {
                return FrameOperationComplete{};
            }
            const ShaderTechnique technique{.compute = {.relativePath = path, .entry = "CSMain"}};
            const auto            compiled = CompileShaderTechnique(shaders, backend, technique);
            if (const auto *error = std::get_if<RendererError>(&compiled)) {
                return FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
            }
            const auto created = context.CreateShader(std::get<RenderTechniqueData>(compiled));
            if (const auto *error = std::get_if<FrameError>(&created)) {
                return *error;
            }
            out = std::get<ShaderPtr>(created);
            return FrameOperationComplete{};
        }
    } // namespace

    std::array<Vector4, 6> ExtractFrustumPlanes(const Matrix4 &m) noexcept
    {
        const float r0x = m.v[0], r0y = m.v[4], r0z = m.v[8], r0w = m.v[12];
        const float r1x = m.v[1], r1y = m.v[5], r1z = m.v[9], r1w = m.v[13];
        const float r2x = m.v[2], r2y = m.v[6], r2z = m.v[10], r2w = m.v[14];
        const float r3x = m.v[3], r3y = m.v[7], r3z = m.v[11], r3w = m.v[15];

        return {
            NormalizePlane(r3x + r0x, r3y + r0y, r3z + r0z, r3w + r0w), // Left
            NormalizePlane(r3x - r0x, r3y - r0y, r3z - r0z, r3w - r0w), // Right
            NormalizePlane(r3x + r1x, r3y + r1y, r3z + r1z, r3w + r1w), // Bottom
            NormalizePlane(r3x - r1x, r3y - r1y, r3z - r1z, r3w - r1w), // Top
            NormalizePlane(r2x, r2y, r2z, r2w),                         // Near (z >= 0)
            NormalizePlane(r3x - r2x, r3y - r2y, r3z - r2z, r3w - r2w), // Far (z <= w)
        };
    }

    uint32_t ComputeHiZMipCount(Extent2D extent) noexcept
    {
        uint32_t dim   = std::max(extent.width, extent.height);
        uint32_t count = 1;
        while (dim > 1u) {
            dim >>= 1u;
            ++count;
        }
        return count;
    }

    Extent2D ComputeHiZMipExtent(Extent2D baseExtent, uint32_t mip) noexcept
    {
        return {std::max(1u, baseExtent.width >> mip), std::max(1u, baseExtent.height >> mip)};
    }

    HiZPyramidCpu BuildHiZPyramidCpu(std::span<const float> depthBuffer, Extent2D extent, bool reverseZ)
    {
        HiZPyramidCpu pyramid;
        pyramid.baseWidth  = extent.width;
        pyramid.baseHeight = extent.height;
        pyramid.reverseZ   = reverseZ;
        if (extent.width == 0 || extent.height == 0 || depthBuffer.size() < static_cast<size_t>(extent.width) * extent.height) {
            return pyramid;
        }

        const uint32_t mipCount = ComputeHiZMipCount(extent);
        pyramid.extents.reserve(mipCount);
        pyramid.mips.reserve(mipCount);

        pyramid.extents.push_back(extent);
        pyramid.mips.emplace_back(depthBuffer.begin(), depthBuffer.begin() + static_cast<ptrdiff_t>(static_cast<size_t>(extent.width) * extent.height));

        for (uint32_t mip = 1; mip < mipCount; ++mip) {
            const auto    &srcExt = pyramid.extents[mip - 1];
            const auto    &src    = pyramid.mips[mip - 1];
            const Extent2D dstExt = ComputeHiZMipExtent(extent, mip);
            std::vector<float> dst(static_cast<size_t>(dstExt.width) * dstExt.height, reverseZ ? 0.f : 1.f);

            const auto sampleSrc = [&](uint32_t x, uint32_t y) {
                const uint32_t cx = std::min(x, srcExt.width - 1u);
                const uint32_t cy = std::min(y, srcExt.height - 1u);
                return src[static_cast<size_t>(cy) * srcExt.width + cx];
            };
            const bool extraX = (srcExt.width & 1u) != 0u && srcExt.width > 1u;
            const bool extraY = (srcExt.height & 1u) != 0u && srcExt.height > 1u;

            for (uint32_t y = 0; y < dstExt.height; ++y) {
                for (uint32_t x = 0; x < dstExt.width; ++x) {
                    const uint32_t bx = x * 2u;
                    const uint32_t by = y * 2u;
                    float          r  = ReduceDepth(ReduceDepth(sampleSrc(bx, by), sampleSrc(bx + 1u, by), reverseZ),
                                                    ReduceDepth(sampleSrc(bx, by + 1u), sampleSrc(bx + 1u, by + 1u), reverseZ), reverseZ);
                    if (extraX) {
                        r = ReduceDepth(r, ReduceDepth(sampleSrc(bx + 2u, by), sampleSrc(bx + 2u, by + 1u), reverseZ), reverseZ);
                    }
                    if (extraY) {
                        r = ReduceDepth(r, ReduceDepth(sampleSrc(bx, by + 2u), sampleSrc(bx + 1u, by + 2u), reverseZ), reverseZ);
                    }
                    if (extraX && extraY) {
                        r = ReduceDepth(r, sampleSrc(bx + 2u, by + 2u), reverseZ);
                    }
                    dst[static_cast<size_t>(y) * dstExt.width + x] = r;
                }
            }
            pyramid.extents.push_back(dstExt);
            pyramid.mips.push_back(std::move(dst));
        }
        return pyramid;
    }

    void EvaluateGpuCullCpu(std::span<const GpuCullCandidate> candidates,
                            const Matrix4                    &viewProjection,
                            const HiZPyramidCpu              *hiZ,
                            std::vector<CmdDrawIndexed>      &outDraws,
                            GpuCullStats                     &outStats)
    {
        outDraws.resize(candidates.size());
        outStats       = {};
        outStats.total = static_cast<uint32_t>(candidates.size());
        const auto planes = ExtractFrustumPlanes(viewProjection);

        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto &cand = candidates[i];
            CmdDrawIndexed cmd = cand.draw;
            bool visible = true;
            if (!FrustumTestAabbCpu(cand.worldBounds, planes)) {
                visible = false;
                ++outStats.frustumCulled;
            } else if (hiZ != nullptr && !HiZOcclusionTestAabbCpu(cand.worldBounds, viewProjection, *hiZ)) {
                visible = false;
                ++outStats.occlusionCulled;
            } else {
                ++outStats.visible;
            }
            if (!visible) {
                cmd.instanceCount = 0;
            }
            outDraws[i] = cmd;
        }
    }

    FrameOperationResult SceneOcclusionCuller::Prepare(FrameFeaturePrepareContext &context, const ShaderResources &shaders)
    {
        const API backend = context.GetRendererInfo().backend;
        auto      hiZ     = hiZShader;
        auto      cull    = cullShader;
        if (auto r = CompileCompute(context, shaders, backend, "aurora/pipeline/HiZDownsample.slang", hiZ); std::holds_alternative<FrameError>(r)) {
            return r;
        }
        if (auto r = CompileCompute(context, shaders, backend, "aurora/pipeline/GpuCull.slang", cull); std::holds_alternative<FrameError>(r)) {
            return r;
        }
        hiZShader  = std::move(hiZ);
        cullShader = std::move(cull);
        return FrameOperationComplete{};
    }

    std::variant<FrameError, HiZPyramidResult>
    SceneOcclusionCuller::BuildHiZPyramid(FrameGraphBuildContext &context, GraphImageHandle sceneDepth, Extent2D extent, RenderDepthMode depthMode)
    {
        if (!hiZShader) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Hi-Z compute shader was not prepared"};
        }
        if (extent.width == 0 || extent.height == 0) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Hi-Z pyramid requires nonzero extent"};
        }
        const uint32_t    mipCount = ComputeHiZMipCount(extent);
        Image::Descriptor desc;
        desc.format    = PixelFormat::R32_SFLOAT;
        desc.extent    = {extent.width, extent.height, 1};
        desc.mipLevels = mipCount;
        desc.usage     = ImageUsageFlagBit::STORAGE | ImageUsageFlagBit::SAMPLED;
        const auto img = context.CreateImage(desc);
        if (const auto *error = std::get_if<FrameError>(&img)) {
            return *error;
        }
        const GraphImageHandle hiZImage = std::get<GraphImageHandle>(img);
        const bool             reverseZ = depthMode == RenderDepthMode::REVERSE;

        for (uint32_t mip = 0; mip < mipCount; ++mip) {
            const Extent2D srcExt = mip == 0 ? extent : ComputeHiZMipExtent(extent, mip - 1u);
            const Extent2D dstExt = ComputeHiZMipExtent(extent, mip);

            shared::HiZParams params{};
            params.sourceExtent = {static_cast<float>(srcExt.width), static_cast<float>(srcExt.height), static_cast<float>(dstExt.width),
                                   static_cast<float>(dstExt.height)};
            params.control      = {reverseZ ? 1.f : 0.f, static_cast<float>(mip), 0.f, 0.f};

            const auto ubo = context.Upload(std::as_bytes(std::span{&params, 1}), BufferUsageFlagBit::UNIFORM);
            if (const auto *error = std::get_if<FrameError>(&ubo)) {
                return *error;
            }

            FrameComputePass pass;
            pass.shader       = hiZShader;
            pass.dispatch     = CmdDispatch{(dstExt.width + 7u) / 8u, (dstExt.height + 7u) / 8u, 1u};
            pass.profileLabel = "scene.hiz.mip" + std::to_string(mip);

            ComputeBindingDraft draft;
            draft.buffers.push_back({shared::HiZPassBindings::gHiZ.set, shared::HiZPassBindings::gHiZ.binding,
                                     std::get<RasterBufferRange>(ubo), 0, FrameAccessMode::READ, FrameBufferBindingKind::UNIFORM});
            const GraphImageHandle srcHandle = mip == 0 ? sceneDepth : hiZImage;
            const RasterImageView  srcView{.type = ImageViewType::VIEW_2D, .baseMip = mip == 0 ? 0u : mip - 1u, .mipCount = 1u};
            const RasterImageView  dstView{.type = ImageViewType::VIEW_2D, .baseMip = mip, .mipCount = 1u};
            draft.images.push_back({shared::HiZPassBindings::gHiZSource.set, shared::HiZPassBindings::gHiZSource.binding, srcHandle, srcView,
                                    FrameAccessMode::READ, FrameImageBindingKind::SAMPLED});
            draft.images.push_back({shared::HiZPassBindings::gHiZDest.set, shared::HiZPassBindings::gHiZDest.binding, hiZImage, dstView,
                                    FrameAccessMode::WRITE, FrameImageBindingKind::STORAGE});
            if (auto bound = SetComputeBindings(pass, std::move(draft)); std::holds_alternative<FrameError>(bound)) {
                return std::get<FrameError>(bound);
            }
            if (auto built = context.Compute(std::move(pass)); std::holds_alternative<FrameError>(built)) {
                return std::get<FrameError>(built);
            }
        }
        return HiZPyramidResult{.image = hiZImage, .extent = extent, .mipCount = mipCount};
    }

    std::variant<FrameError, GpuCullPassResult> SceneOcclusionCuller::BuildGpuCullPass(FrameGraphBuildContext           &context,
                                                                                       const Matrix4                    &viewProjection,
                                                                                       GraphImageHandle                  hiZImage,
                                                                                       Extent2D                          hiZExtent,
                                                                                       uint32_t                          hiZMipCount,
                                                                                       RenderDepthMode                   depthMode,
                                                                                       std::span<const GpuCullCandidate> candidates)
    {
        if (!cullShader) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "GPU cull compute shader was not prepared"};
        }
        if (candidates.empty()) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "GPU cull pass requires at least one candidate"};
        }
        if (!hiZSampler) {
            Sampler::Descriptor desc;
            desc.minFilter   = Filter::NEAREST;
            desc.magFilter   = Filter::NEAREST;
            desc.mipmapMode  = MipFilter::NEAREST;
            desc.addressModeU = WrapMode::CLAMP_TO_EDGE;
            desc.addressModeV = WrapMode::CLAMP_TO_EDGE;
            desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
            auto created = context.CreateSampler(desc);
            if (const auto *error = std::get_if<FrameError>(&created)) {
                return *error;
            }
            hiZSampler = std::get<SamplerPtr>(std::move(created));
        }

        const bool reverseZ = depthMode == RenderDepthMode::REVERSE;
        shared::GpuCullParams params{};
        params.viewProjection = viewProjection;
        const auto planes     = ExtractFrustumPlanes(viewProjection);
        for (size_t i = 0; i < 6; ++i) {
            params.frustumPlanes[i] = planes[i];
        }
        const bool hasHiZ = hiZExtent.width > 0 && hiZExtent.height > 0 && hiZMipCount > 0;
        params.hiZInfo    = {static_cast<float>(hiZExtent.width), static_cast<float>(hiZExtent.height), static_cast<float>(hiZMipCount),
                             reverseZ ? 1.f : 0.f};
        params.counts     = {static_cast<float>(candidates.size()), hasHiZ ? 1.f : 0.f, 0.f, 0.f};

        std::vector<Vector4>  packedBounds;
        std::vector<uint32_t> packedInputs;
        packedBounds.reserve(candidates.size() * 2);
        packedInputs.reserve(candidates.size() * 5);
        for (const auto &c : candidates) {
            packedBounds.push_back({c.worldBounds.min.x, c.worldBounds.min.y, c.worldBounds.min.z, 0.f});
            packedBounds.push_back({c.worldBounds.max.x, c.worldBounds.max.y, c.worldBounds.max.z, 0.f});
            packedInputs.push_back(c.draw.indexCount);
            packedInputs.push_back(c.draw.instanceCount);
            packedInputs.push_back(c.draw.firstIndex);
            packedInputs.push_back(static_cast<uint32_t>(c.draw.vertexOffset));
            packedInputs.push_back(c.draw.firstInstance);
        }

        const auto uboUpload    = context.Upload(std::as_bytes(std::span{&params, 1}), BufferUsageFlagBit::UNIFORM);
        const auto boundsUpload = context.Upload(std::as_bytes(std::span{packedBounds}), BufferUsageFlagBit::STORAGE);
        const auto inputsUpload = context.Upload(std::as_bytes(std::span{packedInputs}), BufferUsageFlagBit::STORAGE);
        if (const auto *error = std::get_if<FrameError>(&uboUpload))
            return *error;
        if (const auto *error = std::get_if<FrameError>(&boundsUpload))
            return *error;
        if (const auto *error = std::get_if<FrameError>(&inputsUpload))
            return *error;

        const uint64_t outBytes = static_cast<uint64_t>(candidates.size()) * 5u * sizeof(uint32_t);
        const auto     outBuf   = context.CreateBuffer(
            Buffer::Descriptor{outBytes, BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::INDIRECT, MemoryType::GPU_ONLY});
        if (const auto *error = std::get_if<FrameError>(&outBuf)) {
            return *error;
        }
        const std::array<uint32_t, 4> zeroStats{0u, 0u, 0u, static_cast<uint32_t>(candidates.size())};
        const auto                    statsUpload = context.Upload(std::as_bytes(std::span{zeroStats}), BufferUsageFlagBit::STORAGE);
        if (const auto *error = std::get_if<FrameError>(&statsUpload)) {
            return *error;
        }
        const auto statsBuf =
            context.CreateBuffer(Buffer::Descriptor{sizeof(zeroStats), BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_DST, MemoryType::GPU_ONLY});
        if (const auto *error = std::get_if<FrameError>(&statsBuf)) {
            return *error;
        }
        const auto statsRange = std::get<RasterBufferRange>(statsUpload);
        if (auto copied = context.Copy(BufferCopyPass{statsRange.buffer, std::get<GraphBufferHandle>(statsBuf), statsRange.offset, 0,
                                                      sizeof(zeroStats), false, "scene.gpucull.stats.init"});
            std::holds_alternative<FrameError>(copied)) {
            return std::get<FrameError>(copied);
        }

        FrameComputePass pass;
        pass.shader       = cullShader;
        pass.dispatch     = CmdDispatch{(static_cast<uint32_t>(candidates.size()) + 63u) / 64u, 1u, 1u};
        pass.profileLabel = "scene.gpucull";

        ComputeBindingDraft draft;
        draft.buffers.push_back({shared::GpuCullPassBindings::gGpuCull.set, shared::GpuCullPassBindings::gGpuCull.binding,
                                 std::get<RasterBufferRange>(uboUpload), 0, FrameAccessMode::READ, FrameBufferBindingKind::UNIFORM});
        draft.buffers.push_back({shared::GpuCullPassBindings::gCullBounds.set, shared::GpuCullPassBindings::gCullBounds.binding,
                                 std::get<RasterBufferRange>(boundsUpload), 0, FrameAccessMode::READ, FrameBufferBindingKind::STORAGE,
                                 ShaderResourceAccess::READ_ONLY, ShaderBufferKind::STRUCTURED, sizeof(Vector4)});
        draft.buffers.push_back({shared::GpuCullPassBindings::gCullInputs.set, shared::GpuCullPassBindings::gCullInputs.binding,
                                 std::get<RasterBufferRange>(inputsUpload), 0, FrameAccessMode::READ, FrameBufferBindingKind::STORAGE,
                                 ShaderResourceAccess::READ_ONLY, ShaderBufferKind::STRUCTURED, sizeof(uint32_t)});
        draft.images.push_back({shared::GpuCullPassBindings::gCullHiZ.set, shared::GpuCullPassBindings::gCullHiZ.binding, hiZImage,
                                RasterImageView{.type = ImageViewType::VIEW_2D, .baseMip = 0, .mipCount = hiZMipCount},
                                FrameAccessMode::READ, FrameImageBindingKind::SAMPLED});
        draft.samplers.push_back({shared::GpuCullPassBindings::gCullSampler.set, shared::GpuCullPassBindings::gCullSampler.binding, hiZSampler});
        draft.buffers.push_back({shared::GpuCullPassBindings::gCullOutputs.set, shared::GpuCullPassBindings::gCullOutputs.binding,
                                 RasterBufferRange{std::get<GraphBufferHandle>(outBuf), 0, outBytes}, 0, FrameAccessMode::WRITE,
                                 FrameBufferBindingKind::STORAGE, ShaderResourceAccess::READ_WRITE, ShaderBufferKind::STRUCTURED, sizeof(uint32_t)});
        draft.buffers.push_back({shared::GpuCullPassBindings::gCullStats.set, shared::GpuCullPassBindings::gCullStats.binding,
                                 RasterBufferRange{std::get<GraphBufferHandle>(statsBuf), 0, sizeof(zeroStats)}, 0, FrameAccessMode::READ_WRITE,
                                 FrameBufferBindingKind::STORAGE, ShaderResourceAccess::READ_WRITE, ShaderBufferKind::STRUCTURED, sizeof(uint32_t)});

        if (auto bound = SetComputeBindings(pass, std::move(draft)); std::holds_alternative<FrameError>(bound)) {
            return std::get<FrameError>(bound);
        }
        if (auto built = context.Compute(std::move(pass)); std::holds_alternative<FrameError>(built)) {
            return std::get<FrameError>(built);
        }

        return GpuCullPassResult{.indirectCommands = std::get<GraphBufferHandle>(outBuf),
                                 .statsBuffer      = std::get<GraphBufferHandle>(statsBuf),
                                 .drawCount        = static_cast<uint32_t>(candidates.size())};
    }

    void SceneOcclusionCuller::Reset()
    {
        hiZShader.Reset(nullptr);
        cullShader.Reset(nullptr);
        hiZSampler.Reset(nullptr);
    }

} // namespace sky::aurora
