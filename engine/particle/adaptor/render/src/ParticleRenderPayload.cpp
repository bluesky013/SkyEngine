#include <particle/render/ParticleRenderPayload.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <variant>

namespace sky::particle {
    namespace {
        constexpr uint32_t PAYLOAD_VERSION   = 2u;
        constexpr size_t   MAX_PAYLOAD_BYTES = 32u * 1024u * 1024u;
        constexpr uint32_t MAX_RECORD_COUNT  = 16384u;

        struct PayloadHeader {
            uint32_t version       = PAYLOAD_VERSION;
            uint32_t cpuCount      = 0u;
            uint32_t gpuCount      = 0u;
            uint32_t reserved      = 0u;
            uint64_t worldRevision = 0u;
        };

        struct RendererRecordHeader {
            uint32_t type           = 0u;
            uint32_t blend          = 0u;
            uint32_t sortMode       = 0u;
            uint32_t flags          = 0u; // bit0=lit, bit1=soft
            uint32_t textureIdx     = UINT32_MAX;
            uint32_t paramVec4Count = 0u;
        };

        struct CpuRecordHeader {
            Uuid     instanceId;
            uint32_t simSpace      = 0u;
            uint32_t subUvColumns  = 1u;
            uint32_t subUvRows     = 1u;
            uint32_t stateCount    = 0u;
            uint32_t rendererCount = 0u;
            uint32_t pad           = 0u;
            Matrix4  emitterToWorld = Matrix4::Identity();
        };

        struct GpuRecordHeader {
            Uuid                  instanceId;
            uint64_t              worldRevision     = 0u;
            uint64_t              programHash       = 0u;
            uint32_t              flags             = 0u; // bit0=reset, bit1=simulate, bit2=hasProgram
            uint32_t              warmupSubsteps    = 0u;
            float                 warmupSubDt       = 0.f;
            uint32_t              dynamicVec4Count  = 0u;
            uint32_t              rendererCount     = 0u;
            uint32_t              pad               = 0u;
            GpuEmitterFrameHeader frameHeader;
        };

        struct GpuProgramHeader {
            uint32_t capacity     = 0u;
            uint32_t subUvColumns = 1u;
            uint32_t subUvRows    = 1u;
            uint32_t opCount      = 0u;
            uint32_t paramVec4s   = 0u;
            uint32_t lutWidth     = PARTICLE_LUT_WIDTH;
            uint32_t lutRowCount  = 0u;
            uint32_t pad          = 0u;
        };

        template <typename T>
        void AppendPod(std::vector<uint8_t> &bytes, const T &value)
        {
            const size_t off = bytes.size();
            bytes.resize(off + sizeof(T));
            std::memcpy(bytes.data() + off, &value, sizeof(T));
        }

        void AppendSpan(std::vector<uint8_t> &bytes, const void *src, size_t size)
        {
            if (size == 0u)
                return;
            const size_t off = bytes.size();
            bytes.resize(off + size);
            std::memcpy(bytes.data() + off, src, size);
        }

        template <typename T>
        bool ReadPod(std::span<const std::byte> bytes, size_t &offset, T &out) noexcept
        {
            if (bytes.size() - offset < sizeof(T))
                return false;
            std::memcpy(&out, bytes.data() + offset, sizeof(T));
            offset += sizeof(T);
            return true;
        }

        bool ReadSpan(std::span<const std::byte> bytes, size_t &offset, size_t size, std::span<const std::byte> &out) noexcept
        {
            if (size > bytes.size() - offset)
                return false;
            out = bytes.subspan(offset, size);
            offset += size;
            return true;
        }

        bool ValidateRenderers(std::span<const std::byte> bytes,
                               size_t                    &offset,
                               uint32_t                   count,
                               size_t                     resourceCount,
                               bool                       validateValues) noexcept
        {
            if (count > MAX_PARTICLE_RENDERERS)
                return false;
            for (uint32_t i = 0u; i < count; ++i) {
                RendererRecordHeader rh;
                if (!ReadPod(bytes, offset, rh))
                    return false;
                if (rh.type >= static_cast<uint32_t>(ParticleRendererType::END) ||
                    rh.blend >= static_cast<uint32_t>(ParticleBlendMode::END) ||
                    rh.sortMode >= static_cast<uint32_t>(ParticleSortMode::END) ||
                    rh.paramVec4Count > 64u)
                    return false;
                if (rh.textureIdx != UINT32_MAX && rh.textureIdx >= resourceCount)
                    return false;
                std::span<const std::byte> pBytes;
                if (!ReadSpan(bytes, offset, static_cast<size_t>(rh.paramVec4Count) * sizeof(Vector4), pBytes))
                    return false;
                if (validateValues && rh.paramVec4Count > 0u) {
                    const auto *floats = reinterpret_cast<const float *>(pBytes.data());
                    for (size_t f = 0u; f < static_cast<size_t>(rh.paramVec4Count) * 4u; ++f) {
                        if (!std::isfinite(floats[f]))
                            return false;
                    }
                }
            }
            return true;
        }

        bool ReadRenderers(std::span<const std::byte>         bytes,
                           size_t                            &offset,
                           uint32_t                           count,
                           std::vector<ParticleDecodedRenderer> &out)
        {
            out.clear();
            out.reserve(count);
            for (uint32_t i = 0u; i < count; ++i) {
                RendererRecordHeader rh;
                if (!ReadPod(bytes, offset, rh))
                    return false;
                if (rh.type >= static_cast<uint32_t>(ParticleRendererType::END) ||
                    rh.blend >= static_cast<uint32_t>(ParticleBlendMode::END) ||
                    rh.sortMode >= static_cast<uint32_t>(ParticleSortMode::END))
                    return false;
                std::span<const std::byte> pBytes;
                if (!ReadSpan(bytes, offset, static_cast<size_t>(rh.paramVec4Count) * sizeof(Vector4), pBytes))
                    return false;
                ParticleDecodedRenderer r;
                r.type                 = static_cast<ParticleRendererType>(rh.type);
                r.blend                = static_cast<ParticleBlendMode>(rh.blend);
                r.sortMode             = static_cast<ParticleSortMode>(rh.sortMode);
                r.lit                  = (rh.flags & 1u) != 0u;
                r.soft                 = (rh.flags & 2u) != 0u;
                r.textureResourceIndex = rh.textureIdx;
                r.paramBlock           = std::span<const Vector4>(reinterpret_cast<const Vector4 *>(pBytes.data()), rh.paramVec4Count);
                out.push_back(r);
            }
            return true;
        }

        bool ValidateParticleStateBytes(std::span<const std::byte> stateBytes, uint32_t count) noexcept
        {
            for (uint32_t i = 0u; i < count; ++i) {
                ParticleState s;
                std::memcpy(&s, stateBytes.data() + static_cast<size_t>(i) * sizeof(ParticleState), sizeof(ParticleState));
                if (!std::isfinite(s.position.x) || !std::isfinite(s.position.y) || !std::isfinite(s.position.z) || !std::isfinite(s.age) ||
                    !std::isfinite(s.velocity.x) || !std::isfinite(s.velocity.y) || !std::isfinite(s.velocity.z) || !std::isfinite(s.lifetime) ||
                    !std::isfinite(s.color.r) || !std::isfinite(s.color.g) || !std::isfinite(s.color.b) || !std::isfinite(s.color.a) ||
                    !std::isfinite(s.size) || !std::isfinite(s.rotation) || !std::isfinite(s.angularVelocity) || !std::isfinite(s.subUv))
                    return false;
            }
            return true;
        }
    } // namespace

    std::optional<aurora::RendererError> ValidateParticleRenderPayload(const aurora::FrameExtensionPayload &payload, bool validateValues)
    {
        const auto invalid = [] { return aurora::RendererError{aurora::RendererErrorCode::INVALID_PACKET, "Invalid particle render payload"}; };
        if (payload.outputs.size() != 1u || !payload.outputs.front().IsValid() || payload.bytes.size() < sizeof(PayloadHeader) ||
            payload.bytes.size() > MAX_PAYLOAD_BYTES || payload.resources.size() > 1024u)
            return invalid();

        const auto bytes  = std::as_bytes(std::span{payload.bytes});
        size_t     offset = 0u;
        PayloadHeader header;
        if (!ReadPod(bytes, offset, header) || header.version != PAYLOAD_VERSION || header.cpuCount > MAX_RECORD_COUNT ||
            header.gpuCount > MAX_RECORD_COUNT)
            return invalid();

        for (uint32_t i = 0u; i < header.cpuCount; ++i) {
            CpuRecordHeader ch;
            if (!ReadPod(bytes, offset, ch))
                return invalid();
            if (ch.simSpace >= static_cast<uint32_t>(ParticleSimSpace::END) || ch.subUvColumns == 0u || ch.subUvRows == 0u ||
                ch.stateCount == 0u || ch.stateCount > (bytes.size() - offset) / sizeof(ParticleState))
                return invalid();
            std::span<const std::byte> sBytes;
            if (!ReadSpan(bytes, offset, static_cast<size_t>(ch.stateCount) * sizeof(ParticleState), sBytes))
                return invalid();
            if (validateValues && !ValidateParticleStateBytes(sBytes, ch.stateCount))
                return invalid();
            if (!ValidateRenderers(bytes, offset, ch.rendererCount, payload.resources.size(), validateValues))
                return invalid();
        }

        for (uint32_t i = 0u; i < header.gpuCount; ++i) {
            GpuRecordHeader gh;
            if (!ReadPod(bytes, offset, gh))
                return invalid();
            if (!gh.instanceId || gh.frameHeader.capacity == 0u || gh.frameHeader.capacity > MAX_PARTICLE_CAPACITY ||
                gh.frameHeader.simSpace >= static_cast<uint32_t>(ParticleSimSpace::END) || gh.dynamicVec4Count > 1024u)
                return invalid();
            if (validateValues && (!std::isfinite(gh.warmupSubDt) || !std::isfinite(gh.frameHeader.emitterVelocityDt.w)))
                return invalid();
            std::span<const std::byte> dBytes;
            if (!ReadSpan(bytes, offset, static_cast<size_t>(gh.dynamicVec4Count) * sizeof(Vector4), dBytes))
                return invalid();
            if ((gh.flags & 4u) != 0u) {
                GpuProgramHeader ph;
                if (!ReadPod(bytes, offset, ph) || ph.capacity == 0u || ph.opCount > MAX_PARTICLE_OPS_PER_EMITTER || ph.paramVec4s > 65536u ||
                    ph.lutWidth != PARTICLE_LUT_WIDTH || ph.lutRowCount > 512u)
                    return invalid();
                std::span<const std::byte> dummy;
                if (!ReadSpan(bytes, offset, static_cast<size_t>(ph.opCount) * sizeof(GpuStageOp), dummy) ||
                    !ReadSpan(bytes, offset, static_cast<size_t>(ph.paramVec4s) * sizeof(Vector4), dummy) ||
                    !ReadSpan(bytes, offset, static_cast<size_t>(ph.lutRowCount) * ph.lutWidth * sizeof(Vector4), dummy))
                    return invalid();
            }
            if (!ValidateRenderers(bytes, offset, gh.rendererCount, payload.resources.size(), validateValues))
                return invalid();
        }

        return offset == bytes.size() ? std::optional<aurora::RendererError>{} : invalid();
    }

    ParticleRenderPayloadReader::ParticleRenderPayloadReader(std::span<const std::byte> inBytes) : bytes(inBytes)
    {
        PayloadHeader h;
        if (ReadPod(bytes, offset, h) && h.version == PAYLOAD_VERSION) {
            worldRevision = h.worldRevision;
            cpuRemaining  = h.cpuCount;
            gpuRemaining  = h.gpuCount;
        }
    }

    bool ParticleRenderPayloadReader::NextCpu(DecodedCpuEmitterRecord &out)
    {
        if (cpuRemaining == 0u)
            return false;
        CpuRecordHeader ch;
        if (!ReadPod(bytes, offset, ch) || ch.simSpace >= static_cast<uint32_t>(ParticleSimSpace::END))
            return false;
        std::span<const std::byte> sBytes;
        if (!ReadSpan(bytes, offset, static_cast<size_t>(ch.stateCount) * sizeof(ParticleState), sBytes))
            return false;
        out.instanceId     = ch.instanceId;
        out.simSpace       = static_cast<ParticleSimSpace>(ch.simSpace);
        out.subUvColumns   = ch.subUvColumns;
        out.subUvRows      = ch.subUvRows;
        out.emitterToWorld = ch.emitterToWorld;
        out.stateCount     = ch.stateCount;
        out.stateBytes     = sBytes;
        if (!ReadRenderers(bytes, offset, ch.rendererCount, out.renderers))
            return false;
        --cpuRemaining;
        return true;
    }

    bool ParticleRenderPayloadReader::NextGpu(DecodedGpuEmitterRecord &out)
    {
        if (cpuRemaining != 0u || gpuRemaining == 0u)
            return false;
        GpuRecordHeader gh;
        if (!ReadPod(bytes, offset, gh) || gh.frameHeader.simSpace >= static_cast<uint32_t>(ParticleSimSpace::END))
            return false;
        std::span<const std::byte> dBytes;
        if (!ReadSpan(bytes, offset, static_cast<size_t>(gh.dynamicVec4Count) * sizeof(Vector4), dBytes))
            return false;
        out                   = {};
        out.instanceId        = gh.instanceId;
        out.worldRevision     = gh.worldRevision;
        out.programHash       = gh.programHash;
        out.resetRequested    = (gh.flags & 1u) != 0u;
        out.simulateThisFrame = (gh.flags & 2u) != 0u;
        out.warmupSubsteps    = gh.warmupSubsteps;
        out.warmupSubDt       = gh.warmupSubDt;
        out.frameHeader       = gh.frameHeader;
        out.dynamicArenaBytes = dBytes;
        if ((gh.flags & 4u) != 0u) {
            GpuProgramHeader ph;
            if (!ReadPod(bytes, offset, ph))
                return false;
            out.program.present      = true;
            out.program.capacity     = ph.capacity;
            out.program.subUvColumns = ph.subUvColumns;
            out.program.subUvRows    = ph.subUvRows;
            out.program.lutWidth     = ph.lutWidth;
            out.program.lutRowCount  = ph.lutRowCount;
            if (!ReadSpan(bytes, offset, static_cast<size_t>(ph.opCount) * sizeof(GpuStageOp), out.program.opStreamBytes) ||
                !ReadSpan(bytes, offset, static_cast<size_t>(ph.paramVec4s) * sizeof(Vector4), out.program.paramArenaBytes) ||
                !ReadSpan(bytes, offset, static_cast<size_t>(ph.lutRowCount) * ph.lutWidth * sizeof(Vector4), out.program.lutTexelBytes))
                return false;
        }
        if (!ReadRenderers(bytes, offset, gh.rendererCount, out.renderers))
            return false;
        --gpuRemaining;
        return true;
    }

    std::variant<aurora::RendererError, aurora::FrameExtensionPayload> EncodeParticleRenderFrame(const ParticleRenderFrame             &frame,
                                                                                                 aurora::ViewportId                     output,
                                                                                                 std::span<const ParticleRenderTexture> textures,
                                                                                                 const Uuid                            &view)
    {
        aurora::FrameExtensionPayload payload;
        payload.feature = Name("particle.sprite");
        payload.outputs.push_back(output);

        const auto resolveTextureIndex = [&](const Uuid &texId, uint32_t &outIdx) -> bool {
            const auto it = std::find_if(textures.begin(), textures.end(), [&](const auto &t) { return t.id == texId; });
            if (it == textures.end())
                return false;
            const auto resIt = std::find(payload.resources.begin(), payload.resources.end(), it->resource);
            outIdx           = static_cast<uint32_t>(resIt - payload.resources.begin());
            if (resIt == payload.resources.end())
                payload.resources.push_back(it->resource);
            return true;
        };

        const auto filterRenderers = [&](const std::vector<CompiledRenderer> &src, std::vector<std::pair<const CompiledRenderer *, uint32_t>> &out) {
            out.clear();
            for (const auto &r : src) {
                if (r.type != ParticleRendererType::SPRITE && r.type != ParticleRendererType::RIBBON)
                    continue;
                uint32_t texIdx = UINT32_MAX;
                if (!resolveTextureIndex(r.texture, texIdx))
                    continue;
                out.emplace_back(&r, texIdx);
            }
        };

        PayloadHeader header;
        header.worldRevision = frame.revision;
        AppendPod(payload.bytes, header);

        std::vector<std::pair<const CompiledRenderer *, uint32_t>> activeRenderers;

        for (const auto &cpu : frame.cpuFrames) {
            if (cpu.view && cpu.view != view)
                continue;
            if (cpu.states.empty())
                continue;
            filterRenderers(cpu.renderers, activeRenderers);
            if (activeRenderers.empty())
                continue;

            const size_t stateByteLen = cpu.states.size() * sizeof(ParticleState);
            if (payload.bytes.size() + sizeof(CpuRecordHeader) + stateByteLen > MAX_PAYLOAD_BYTES)
                return aurora::RendererError{aurora::RendererErrorCode::OUT_OF_MEMORY, "Particle render payload exceeds frame budget"};

            CpuRecordHeader ch;
            ch.instanceId     = cpu.instanceId;
            ch.simSpace       = static_cast<uint32_t>(cpu.simSpace);
            ch.subUvColumns   = std::max(1u, cpu.subUvColumns);
            ch.subUvRows      = std::max(1u, cpu.subUvRows);
            ch.stateCount     = static_cast<uint32_t>(cpu.states.size());
            ch.rendererCount  = static_cast<uint32_t>(activeRenderers.size());
            ch.emitterToWorld = cpu.emitterToWorld;
            AppendPod(payload.bytes, ch);
            AppendSpan(payload.bytes, cpu.states.data(), stateByteLen);

            for (const auto &[r, texIdx] : activeRenderers) {
                RendererRecordHeader rh;
                rh.type           = static_cast<uint32_t>(r->type);
                rh.blend          = static_cast<uint32_t>(r->blend);
                rh.sortMode       = static_cast<uint32_t>(r->sortMode);
                rh.flags          = (r->lit ? 1u : 0u) | (r->soft ? 2u : 0u);
                rh.textureIdx     = texIdx;
                rh.paramVec4Count = static_cast<uint32_t>(r->paramBlock.size());
                AppendPod(payload.bytes, rh);
                AppendSpan(payload.bytes, r->paramBlock.data(), r->paramBlock.size() * sizeof(Vector4));
            }
            ++header.cpuCount;
        }

        for (const auto &gpu : frame.gpuFrames) {
            if (gpu.view && gpu.view != view)
                continue;
            if (!gpu.instanceId || gpu.frameHeader.capacity == 0u)
                continue;
            filterRenderers(gpu.renderers, activeRenderers);
            if (activeRenderers.empty())
                continue;

            const bool   hasProgram = (gpu.program != nullptr);
            const size_t dynBytes   = gpu.dynamicArena.size() * sizeof(Vector4);
            const size_t progBytes  = hasProgram ? (sizeof(GpuProgramHeader) + gpu.program->opStream.size() * sizeof(GpuStageOp) +
                                                   gpu.program->paramArena.size() * sizeof(Vector4) +
                                                   gpu.program->lutAtlas.texels.size() * sizeof(Vector4))
                                                 : 0u;
            if (payload.bytes.size() + sizeof(GpuRecordHeader) + dynBytes + progBytes > MAX_PAYLOAD_BYTES)
                return aurora::RendererError{aurora::RendererErrorCode::OUT_OF_MEMORY, "Particle GPU payload exceeds frame budget"};

            GpuRecordHeader gh;
            gh.instanceId       = gpu.instanceId;
            gh.worldRevision    = gpu.worldRevision;
            gh.programHash      = gpu.programHash;
            gh.flags            = (gpu.resetRequested ? 1u : 0u) | (gpu.simulateThisFrame ? 2u : 0u) | (hasProgram ? 4u : 0u);
            gh.warmupSubsteps   = gpu.warmupSubsteps;
            gh.warmupSubDt      = gpu.warmupSubDt;
            gh.dynamicVec4Count = static_cast<uint32_t>(gpu.dynamicArena.size());
            gh.rendererCount    = static_cast<uint32_t>(activeRenderers.size());
            gh.frameHeader      = gpu.frameHeader;
            AppendPod(payload.bytes, gh);
            AppendSpan(payload.bytes, gpu.dynamicArena.data(), dynBytes);

            if (hasProgram) {
                GpuProgramHeader ph;
                ph.capacity     = gpu.program->capacity;
                ph.subUvColumns = std::max(1u, gpu.program->subUvColumns);
                ph.subUvRows    = std::max(1u, gpu.program->subUvRows);
                ph.opCount      = static_cast<uint32_t>(gpu.program->opStream.size());
                ph.paramVec4s   = static_cast<uint32_t>(gpu.program->paramArena.size());
                ph.lutWidth     = gpu.program->lutAtlas.width;
                ph.lutRowCount  = gpu.program->lutAtlas.rowCount;
                AppendPod(payload.bytes, ph);
                AppendSpan(payload.bytes, gpu.program->opStream.data(), gpu.program->opStream.size() * sizeof(GpuStageOp));
                AppendSpan(payload.bytes, gpu.program->paramArena.data(), gpu.program->paramArena.size() * sizeof(Vector4));
                AppendSpan(payload.bytes, gpu.program->lutAtlas.texels.data(), gpu.program->lutAtlas.texels.size() * sizeof(Vector4));
            }

            for (const auto &[r, texIdx] : activeRenderers) {
                RendererRecordHeader rh;
                rh.type           = static_cast<uint32_t>(r->type);
                rh.blend          = static_cast<uint32_t>(r->blend);
                rh.sortMode       = static_cast<uint32_t>(r->sortMode);
                rh.flags          = (r->lit ? 1u : 0u) | (r->soft ? 2u : 0u);
                rh.textureIdx     = texIdx;
                rh.paramVec4Count = static_cast<uint32_t>(r->paramBlock.size());
                AppendPod(payload.bytes, rh);
                AppendSpan(payload.bytes, r->paramBlock.data(), r->paramBlock.size() * sizeof(Vector4));
            }
            ++header.gpuCount;
        }

        std::memcpy(payload.bytes.data(), &header, sizeof(header));

#if defined(SKY_DEVELOP) && SKY_DEVELOP
        constexpr bool validateValues = true;
#else
        constexpr bool validateValues = false;
#endif
        if (const auto error = ValidateParticleRenderPayload(payload, validateValues))
            return *error;
        return payload;
    }

} // namespace sky::particle
