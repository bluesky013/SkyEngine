//
// Created on 2026/10/17.
//

#include <aurora/adaptor/renderer/UiRenderFeature.h>

#include <aurora/rdg/FrameBindings.h>
#include <core/profile/Profiler.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace sky::aurora {
    namespace {
        constexpr uint32_t           UI_VERSION   = 2;
        constexpr uint32_t           MAX_VERTICES = 65536, MAX_INDICES = 196608, MAX_DRAWS = 4096;
        static_assert(std::is_trivially_copyable_v<RenderUiVertex> && sizeof(RenderUiVertex) == 52 && offsetof(RenderUiVertex, x) == 0 &&
                      offsetof(RenderUiVertex, y) == 4 && offsetof(RenderUiVertex, u) == 8 && offsetof(RenderUiVertex, v) == 12 &&
                      offsetof(RenderUiVertex, color) == 16 && offsetof(RenderUiVertex, shape) == 32 && offsetof(RenderUiVertex, radius) == 48);
        static_assert(sizeof(RenderUiDraw::texture.viewport.index) == 4 && sizeof(RenderUiDraw::texture.viewport.generation) == 4 &&
                      sizeof(RenderUiDraw::texture.revision) == 8 && sizeof(RenderUiDraw::firstIndex) == 4 &&
                      sizeof(RenderUiDraw::indexCount) == 4 && sizeof(RenderUiDraw::clip) == 16);
        // Bit-level exponent check rejects NaN/Inf on UVs; bounded fields use IEEE-754 range checks.
        inline bool IsFiniteFloat(float value) noexcept
        {
            return (std::bit_cast<uint32_t>(value) & 0x7F800000u) != 0x7F800000u;
        }
        inline bool ValidVertex(const RenderUiVertex &vertex) noexcept
        {
            return (vertex.x >= -16.f && vertex.x <= 16.f) && (vertex.y >= -16.f && vertex.y <= 16.f) &&
                   IsFiniteFloat(vertex.u) && IsFiniteFloat(vertex.v) &&
                   (vertex.radius >= 0.f && vertex.radius <= 131072.f) &&
                   (vertex.shape[0] >= -131072.f && vertex.shape[0] <= 131072.f) &&
                   (vertex.shape[1] >= -131072.f && vertex.shape[1] <= 131072.f) &&
                   (vertex.shape[2] >= -131072.f && vertex.shape[2] <= 131072.f) &&
                   (vertex.shape[3] >= -131072.f && vertex.shape[3] <= 131072.f) &&
                   (vertex.color[0] >= 0.f && vertex.color[0] <= 1.f) &&
                   (vertex.color[1] >= 0.f && vertex.color[1] <= 1.f) &&
                   (vertex.color[2] >= 0.f && vertex.color[2] <= 1.f) &&
                   (vertex.color[3] >= 0.f && vertex.color[3] <= 1.f);
        }
        inline bool ValidDraw(const RenderUiDraw &draw, ViewportId output, size_t indexCount) noexcept
        {
            if ((draw.image.product ? (!draw.image.revision || !draw.image.deviceEpoch || draw.texture.viewport.IsValid())
                                    : (!draw.texture.viewport.IsValid() || draw.texture.viewport == output)) ||
                !draw.indexCount || draw.indexCount % 3 || draw.firstIndex > indexCount || draw.indexCount > indexCount - draw.firstIndex ||
                draw.clip[0] > draw.clip[2] || draw.clip[1] > draw.clip[3])
                return false;
            return (draw.clip[0] >= 0.f && draw.clip[0] <= 1.f) && (draw.clip[1] >= 0.f && draw.clip[1] <= 1.f) &&
                   (draw.clip[2] >= 0.f && draw.clip[2] <= 1.f) && (draw.clip[3] >= 0.f && draw.clip[3] <= 1.f);
        }
        std::optional<RendererError> ValidateSnapshot(const RenderUiSnapshot &snapshot)
        {
            if (!snapshot.output.IsValid() || snapshot.vertices.size() > MAX_VERTICES || snapshot.indices.size() > MAX_INDICES ||
                snapshot.draws.size() > MAX_DRAWS)
                return RendererError{RendererErrorCode::INVALID_PACKET, "Invalid UI snapshot budget or output"};
            const size_t          vertexCount = snapshot.vertices.size();
            const size_t          indexCount  = snapshot.indices.size();
            const RenderUiVertex *verts       = snapshot.vertices.data();
            for (size_t i = 0; i < vertexCount; ++i) {
                if (!ValidVertex(verts[i]))
                    return RendererError{RendererErrorCode::INVALID_PACKET, "Invalid UI vertex"};
            }
            const uint32_t *indices = snapshot.indices.data();
            for (size_t i = 0; i < indexCount; ++i) {
                if (indices[i] >= vertexCount)
                    return RendererError{RendererErrorCode::INVALID_PACKET, "UI index exceeds owned vertices"};
            }
            const RenderUiDraw *draws = snapshot.draws.data();
            for (size_t i = 0; i < snapshot.draws.size(); ++i) {
                if (!ValidDraw(draws[i], snapshot.output, indexCount))
                    return RendererError{RendererErrorCode::INVALID_PACKET, "Invalid UI draw or feedback reference"};
            }
            return {};
        }
        constexpr size_t HEADER_BYTES = 16;
        constexpr size_t DRAW_BYTES   = 44;

        struct PayloadHeader {
            uint32_t vertexCount = 0;
            uint32_t indexCount  = 0;
            uint32_t drawCount   = 0;
        };

        std::optional<RendererError> ParsePayloadHeader(const FrameExtensionPayload &payload, PayloadHeader &out)
        {
            if (payload.outputs.size() != 1 || payload.bytes.size() < HEADER_BYTES)
                return RendererError{RendererErrorCode::INVALID_PACKET, "UI payload header is missing"};
            std::array<uint32_t, 4> header;
            std::memcpy(header.data(), payload.bytes.data(), sizeof(header));
            const uint64_t size = HEADER_BYTES + uint64_t(header[1]) * sizeof(RenderUiVertex) + uint64_t(header[2]) * sizeof(uint32_t) +
                                  uint64_t(header[3]) * DRAW_BYTES;
            if (header[0] != UI_VERSION || header[1] > MAX_VERTICES || header[2] > MAX_INDICES || header[3] > MAX_DRAWS ||
                size != payload.bytes.size())
                return RendererError{RendererErrorCode::INVALID_PACKET, "UI payload size or version is invalid"};
            out = {header[1], header[2], header[3]};
            return {};
        }

        std::optional<RendererError>
        ReadEncodedDraw(const uint8_t *raw, size_t &offset, std::span<const RenderResourceKey> resources, RenderUiDraw &draw)
        {
            uint32_t resource = UINT32_MAX;
            std::memcpy(&draw.texture.viewport.index, raw + offset, 4);
            std::memcpy(&draw.texture.viewport.generation, raw + offset + 4, 4);
            std::memcpy(&draw.texture.revision, raw + offset + 8, 8);
            std::memcpy(&draw.firstIndex, raw + offset + 16, 4);
            std::memcpy(&draw.indexCount, raw + offset + 20, 4);
            std::memcpy(&draw.clip, raw + offset + 24, 16);
            std::memcpy(&resource, raw + offset + 40, 4);
            offset += DRAW_BYTES;
            if (resource != UINT32_MAX) {
                if (resource >= resources.size())
                    return RendererError{RendererErrorCode::INVALID_PACKET, "UI image reference is missing"};
                draw.image = resources[resource];
            }
            return {};
        }

        std::optional<RendererError> ValidatePayload(const FrameExtensionPayload &payload)
        {
            PayloadHeader header;
            if (auto error = ParsePayloadHeader(payload, header))
                return error;
            const ViewportId output = payload.outputs.front();
            if (!output.IsValid())
                return RendererError{RendererErrorCode::INVALID_PACKET, "Invalid UI snapshot budget or output"};
            const uint8_t *raw    = payload.bytes.data();
            size_t         offset = HEADER_BYTES;
            for (uint32_t i = 0; i < header.vertexCount; ++i) {
                RenderUiVertex vertex;
                std::memcpy(&vertex, raw + offset, sizeof(RenderUiVertex));
                offset += sizeof(RenderUiVertex);
                if (!ValidVertex(vertex))
                    return RendererError{RendererErrorCode::INVALID_PACKET, "Invalid UI vertex"};
            }
            for (uint32_t i = 0; i < header.indexCount; ++i) {
                uint32_t index = 0;
                std::memcpy(&index, raw + offset, sizeof(uint32_t));
                offset += sizeof(uint32_t);
                if (index >= header.vertexCount)
                    return RendererError{RendererErrorCode::INVALID_PACKET, "UI index exceeds owned vertices"};
            }
            for (uint32_t i = 0; i < header.drawCount; ++i) {
                RenderUiDraw draw;
                if (auto error = ReadEncodedDraw(raw, offset, payload.resources, draw))
                    return error;
                if (!ValidDraw(draw, output, header.indexCount))
                    return RendererError{RendererErrorCode::INVALID_PACKET, "Invalid UI draw or feedback reference"};
            }
            return {};
        }
        template <typename T>
        void Append(std::vector<uint8_t> &bytes, const T &value)
        {
            const auto offset = bytes.size();
            bytes.resize(offset + sizeof(T));
            std::memcpy(bytes.data() + offset, &value, sizeof(T));
        }
        std::variant<RendererError, RenderUiSnapshot> Decode(const FrameExtensionPayload &payload)
        {
            PayloadHeader header;
            if (auto error = ParsePayloadHeader(payload, header))
                return *error;
            const uint8_t   *raw    = payload.bytes.data();
            size_t           offset = HEADER_BYTES;
            RenderUiSnapshot snapshot;
            snapshot.output = payload.outputs.front();
            snapshot.vertices.resize(header.vertexCount);
            snapshot.indices.resize(header.indexCount);
            snapshot.draws.resize(header.drawCount);
            if (!snapshot.vertices.empty()) {
                const size_t bytes = snapshot.vertices.size() * sizeof(RenderUiVertex);
                std::memcpy(snapshot.vertices.data(), raw + offset, bytes);
                offset += bytes;
            }
            if (!snapshot.indices.empty()) {
                const size_t bytes = snapshot.indices.size() * sizeof(uint32_t);
                std::memcpy(snapshot.indices.data(), raw + offset, bytes);
                offset += bytes;
            }
            for (auto &draw : snapshot.draws) {
                if (auto error = ReadEncodedDraw(raw, offset, payload.resources, draw))
                    return *error;
            }
            if (auto error = ValidateSnapshot(snapshot))
                return *error;
            return snapshot;
        }
        class UiRenderFeature final : public IFrameGraphFeature {
        public:
            UiRenderFeature(Name name, RenderTechniqueData code) : name(name), code(std::move(code))
            {
            }
            Name GetName() const override
            {
                return name;
            }
            std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
            {
                return ValidatePayload(payload);
            }
            void OnRetired() override
            {
                shader.Reset(nullptr);
                sampler.Reset(nullptr);
            }
            FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &payload) override
            {
                SKY_PROFILE_NAME("UiFeature::BuildFrame")
                auto decoded = [&] {
                    SKY_PROFILE_NAME("UiFeature::Decode")
                    return Decode(payload);
                }();
                if (const auto *error = std::get_if<RendererError>(&decoded))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                auto       snapshot = std::move(std::get<RenderUiSnapshot>(decoded));
                const auto output   = context.GetOutput(snapshot.output);
                if (!output)
                    return FrameOperationComplete{};
                FrameRasterPass pass;
                pass.profileLabel  = "editor.ui";
                pass.color         = output->color;
                pass.load          = output->exportRequested ? LoadOp::LOAD : LoadOp::CLEAR;
                const auto resolve = [&](const RenderUiDraw &draw) {
                    return draw.image.product ? context.ResolveImage(draw.image) : context.ResolveViewOutput(draw.texture);
                };
                std::vector<std::pair<const RenderUiDraw *, GraphImageHandle>> validDraws;
                validDraws.reserve(snapshot.draws.size());
                for (const auto &draw : snapshot.draws) {
                    if (const auto image = resolve(draw))
                        validDraws.emplace_back(&draw, *image);
                }
                const auto render = [&]() -> FrameOperationResult {
                    const auto result = context.Raster(std::move(pass));
                    if (std::holds_alternative<FrameError>(result))
                        return result;
                    return context.Export(output->color);
                };
                if (validDraws.empty())
                    return render();
                if (!shader) {
                    auto created = context.CreateShader(code);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    shader = std::move(std::get<ShaderPtr>(created));
                }
                if (!sampler) {
                    Sampler::Descriptor desc;
                    desc.magFilter = desc.minFilter = Filter::LINEAR;
                    desc.mipmapMode                 = MipFilter::NEAREST;
                    desc.addressModeU = desc.addressModeV = WrapMode::CLAMP_TO_EDGE;
                    auto created                          = context.CreateSampler(desc);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    sampler = std::move(std::get<SamplerPtr>(created));
                }
                const auto &matrix    = output->logicalToClip;
                const auto  transform = [&](float x, float y) {
                    return std::array{matrix.v[0] * (x * 2 - 1) + matrix.v[4] * (y * 2 - 1), matrix.v[1] * (x * 2 - 1) + matrix.v[5] * (y * 2 - 1)};
                };
                for (auto &vertex : snapshot.vertices) {
                    const auto position = transform(vertex.x, vertex.y);
                    vertex.x            = position[0];
                    vertex.y            = position[1];
                }
                auto vertices = context.Upload(std::as_bytes(std::span(snapshot.vertices)), BufferUsageFlagBit::VERTEX);
                if (const auto *error = std::get_if<FrameError>(&vertices))
                    return *error;
                auto indices = context.Upload(std::as_bytes(std::span(snapshot.indices)), BufferUsageFlagBit::INDEX);
                if (const auto *error = std::get_if<FrameError>(&indices))
                    return *error;
                {
                    SKY_PROFILE_NAME("UiFeature::BuildDraws")
                    const auto backend = context.GetInputs().lease.context.backend;
                    const bool flipY   = backend == API::DX12 || backend == API::METAL;
                    const auto pixelY  = [&](float y) { return flipY ? (1 - y) * .5f : (y + 1) * .5f; };
                    const auto vertexRange = std::get<RasterBufferRange>(vertices);
                    const auto indexRange  = std::get<RasterBufferRange>(indices);
                    const std::vector<RasterVertexAttribute> uiAttributes = {
                        {0, 0, 0, Format::F_RG32, "POSITION", 0},
                        {1, 0, 8, Format::F_RG32, "TEXCOORD", 0},
                        {2, 0, 16, Format::F_RGBA32, "COLOR", 0},
                        {3, 0, 32, Format::F_RGBA32, "TEXCOORD", 1},
                        {4, 0, 48, Format::F_R32, "TEXCOORD", 2},
                    };
                    const std::vector<RasterVertexStream> uiVertices = {{vertexRange, sizeof(RenderUiVertex)}};
                    std::vector<std::pair<GraphImageHandle, FrameBindingGroupUse>> uiGroups;
                    uiGroups.reserve(16);
                    pass.draws.reserve(validDraws.size());
                    GraphImageHandle      lastImage{};
                    std::optional<size_t> lastGroupIdx;
                    const float           maxWf = static_cast<float>(output->output.extent.width);
                    const float           maxHf = static_cast<float>(output->output.extent.height);
                    for (const auto &[commandPtr, image] : validDraws) {
                        const auto &command = *commandPtr;
                        const auto  a = transform(command.clip[0], command.clip[1]), b = transform(command.clip[2], command.clip[3]);
                        const auto  minX = static_cast<int32_t>(std::clamp(std::floor((std::min(a[0], b[0]) + 1.f) * .5f * maxWf), 0.f, maxWf));
                        const auto  minY = static_cast<int32_t>(std::clamp(std::floor(std::min(pixelY(a[1]), pixelY(b[1])) * maxHf), 0.f, maxHf));
                        const auto  maxX = static_cast<int32_t>(std::clamp(std::ceil((std::max(a[0], b[0]) + 1.f) * .5f * maxWf), 0.f, maxWf));
                        const auto  maxY = static_cast<int32_t>(std::clamp(std::ceil(std::max(pixelY(a[1]), pixelY(b[1])) * maxHf), 0.f, maxHf));
                        if (maxX <= minX || maxY <= minY)
                            continue;
                        const auto scissorW = static_cast<uint32_t>(maxX - minX);
                        const auto scissorH = static_cast<uint32_t>(maxY - minY);
                        // Coalesce consecutive UI draws sharing texture, scissor, and contiguous index range.
                        if (!pass.draws.empty()) {
                            auto &prev = pass.draws.back();
                            if (lastImage == image && prev.scissor.offset.x == minX && prev.scissor.offset.y == minY &&
                                prev.scissor.extent.width == scissorW && prev.scissor.extent.height == scissorH && prev.indexed &&
                                prev.indexed->command.firstIndex + prev.indexed->command.indexCount == command.firstIndex &&
                                command.indexCount <= UINT32_MAX - prev.indexed->command.indexCount) {
                                prev.indexed->command.indexCount += command.indexCount;
                                continue;
                            }
                        }
                        if (!lastGroupIdx || lastImage != image) {
                            auto groupIt = std::ranges::find(uiGroups, image, &std::pair<GraphImageHandle, FrameBindingGroupUse>::first);
                            if (groupIt == uiGroups.end()) {
                                RasterBindingDraft bindings;
                                bindings.images   = {{3, 0, image}};
                                bindings.samplers = {{3, 1, sampler}};
                                auto interned     = context.InternBindingGroup(shader, 3, std::move(bindings));
                                if (const auto *error = std::get_if<FrameError>(&interned))
                                    return *error;
                                uiGroups.emplace_back(image, std::move(std::get<FrameBindingGroupUse>(interned)));
                                groupIt = uiGroups.end() - 1;
                            }
                            lastGroupIdx = static_cast<size_t>(std::distance(uiGroups.begin(), groupIt));
                            lastImage    = image;
                        }
                        auto &draw      = pass.draws.emplace_back();
                        draw.shader     = shader;
                        draw.blend      = code.blend;
                        draw.scissor    = {{minX, minY}, {scissorW, scissorH}};
                        draw.vertices   = uiVertices;
                        draw.attributes = uiAttributes;
                        draw.indexed    = RasterIndexedDraw{indexRange, IndexType::U32, {command.indexCount, 1, command.firstIndex}};
                        draw.groups[3]  = uiGroups[*lastGroupIdx].second;
                    }
                }
                return render();
            }

        private:
            Name                name;
            RenderTechniqueData code;
            ShaderPtr           shader;
            SamplerPtr          sampler;
        };
    } // namespace
    std::variant<RendererError, FrameExtensionPayload> EncodeRenderUiSnapshot(Name feature, const RenderUiSnapshot &snapshot)
    {
        if (auto error = ValidateSnapshot(snapshot))
            return *error;
        FrameExtensionPayload result;
        result.feature = feature;
        result.outputs = {snapshot.output};
        const auto vertices = std::as_bytes(std::span(snapshot.vertices));
        const auto indices  = std::as_bytes(std::span(snapshot.indices));
        result.bytes.reserve(HEADER_BYTES + vertices.size() + indices.size() + snapshot.draws.size() * DRAW_BYTES);
        Append(result.bytes, std::array{UI_VERSION, static_cast<uint32_t>(snapshot.vertices.size()), static_cast<uint32_t>(snapshot.indices.size()),
                                        static_cast<uint32_t>(snapshot.draws.size())});
        result.bytes.resize(HEADER_BYTES + vertices.size() + indices.size());
        if (!vertices.empty())
            std::memcpy(result.bytes.data() + HEADER_BYTES, vertices.data(), vertices.size());
        if (!indices.empty())
            std::memcpy(result.bytes.data() + HEADER_BYTES + vertices.size(), indices.data(), indices.size());
        for (const auto &draw : snapshot.draws) {
            Append(result.bytes, draw.texture.viewport.index);
            Append(result.bytes, draw.texture.viewport.generation);
            Append(result.bytes, draw.texture.revision);
            Append(result.bytes, draw.firstIndex);
            Append(result.bytes, draw.indexCount);
            Append(result.bytes, draw.clip);
            uint32_t resource = UINT32_MAX;
            if (draw.image.product) {
                const auto found = std::find(result.resources.begin(), result.resources.end(), draw.image);
                resource         = static_cast<uint32_t>(std::distance(result.resources.begin(), found));
                if (found == result.resources.end())
                    result.resources.push_back(draw.image);
            }
            Append(result.bytes, resource);
        }
        return result;
    }
    std::string_view RenderUiShaderSource()
    {
        return R"(
            #ifndef AURORA_DECLARATION_ATTRIBUTES
            #define AURORA_DECLARATION_ATTRIBUTES
            [__AttributeUsage(_AttributeTargets.Var)]
            struct AuroraResourceAttribute { int logicalSet; int logicalBinding; string owner; };
            #endif
            [AuroraResource(3, 0, "aurora/adaptor/Ui")]
            Texture2D<float4> image : register(t0, space3);
            [AuroraResource(3, 1, "aurora/adaptor/Ui")]
            SamplerState imageSampler : register(s1, space3);
            struct Varying { float4 position : SV_Position; float2 uv : TEXCOORD0; float4 color : COLOR0; float4 shape : TEXCOORD1; float radius : TEXCOORD2; };
            Varying VSMain(float2 position : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR0, float4 shape : TEXCOORD1, float radius : TEXCOORD2) {
                Varying result;
                result.position = float4(position, 0, 1); result.uv = uv; result.color = color; result.shape = shape; result.radius = radius;
                return result;
            }
            float4 FSMain(Varying input) : SV_Target {
                float4 color = image.Sample(imageSampler, input.uv) * input.color;
                if (input.radius > 0) {
                    float2 q = abs(input.shape.xy) - input.shape.zw + input.radius;
                    float d = length(max(q, 0)) + min(max(q.x, q.y), 0) - input.radius;
                    color.a *= saturate(0.5 - d / max(fwidth(d), 0.0001));
                }
                return color;
            }
        )";
    }
    std::variant<RendererError, std::shared_ptr<IFrameGraphFeature>> CreateUiRenderFeature(Name name, RenderTechniqueData code)
    {
        if (name.Empty() || !code.vertex || !code.fragment || code.compute)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "UI feature requires a name and compiled shader"};
        const auto &resources = code.reflection.resources;
        if (code.vertex->data.size() > 16 * 1024 * 1024 || code.fragment->data.size() > 16 * 1024 * 1024 || resources.size() != 2 ||
            !code.reflection.blocks.empty() || !code.reflection.pushConstants.empty())
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "UI shader exceeds its code or binding budget"};
        bool image = false, sampler = false;
        for (const auto &resource : resources) {
            if (resource.set != 3 || resource.count != 1 || resource.descriptorArray)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "UI shader requires scalar Batch set bindings"};
            image |= resource.binding == 0 && resource.type == ShaderResourceType::SAMPLED_IMAGE &&
                     resource.texture == ShaderTextureType{ShaderTextureDimension::D2, ShaderScalarType::FLOAT, 4, false, false};
            sampler |= resource.binding == 1 && resource.type == ShaderResourceType::SAMPLER && resource.sampler == ShaderSamplerType::REGULAR;
        }
        if (!image || !sampler)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "UI shader requires Texture2D at zero and sampler at one"};
        return std::shared_ptr<IFrameGraphFeature>(std::make_shared<UiRenderFeature>(name, std::move(code)));
    }
} // namespace sky::aurora
