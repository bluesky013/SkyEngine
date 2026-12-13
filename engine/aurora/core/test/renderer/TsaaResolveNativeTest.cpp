//
// Created on 2026/12/06.
//

#include "HostSceneFixture.h"
#include "TextureToScreenPass.h"
#include "TsaaPass.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Instance.h>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <numeric>
#include <string_view>
#include <thread>

using namespace sky;
using namespace sky::aurora;
using namespace std::chrono_literals;

namespace {
    constexpr Extent2D extent{8, 8};

    std::variant<FrameError, GraphImageHandle> NewImage(FrameGraphBuildContext &context, PixelFormat format, Extent2D size = extent)
    {
        Image::Descriptor desc;
        desc.extent = {size.width, size.height, 1};
        desc.format = format;
        desc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::TRANSFER_SRC;
        return context.CreateImage(desc);
    }

    FrameOperationResult Fill(FrameGraphBuildContext &context,
                              ShaderPtr               shader,
                              GraphImageHandle        image,
                              Vector4                 color,
                              LoadOp                  load       = LoadOp::CLEAR,
                              Rect2D                  rectangle  = {{0, 0}, extent},
                              StoreOp                 store      = StoreOp::STORE,
                              bool                    fullscreen = true)
    {
        PassResourceBindings bindings(shared::GetOpaquePassReflection());
        auto result = bindings.UniformData(shared::OpaquePassBindings::gOpaquePass, shared::OpaquePassParams{RenderIdentityMatrix(), color});
        if (std::holds_alternative<FrameError>(result))
            return result;
        RasterDraw draw;
        draw.shader  = shader;
        draw.command = {3, 1, 0, 0};
        draw.scissor = rectangle;
        const PassResourceBindings *groups[]{&bindings};
        result = PassResourceBindings::Apply(context, draw, groups);
        if (std::holds_alternative<FrameError>(result))
            return result;
        FrameRasterPass pass;
        pass.color        = image;
        pass.load         = load;
        pass.store        = store;
        pass.profileLabel = "test.tsaa.fill";
        pass.draws.push_back(std::move(draw));
        return fullscreen ? context.Fullscreen(std::move(pass)) : context.Raster(std::move(pass));
    }

    FrameOperationResult Sample(FrameGraphBuildContext &context,
                                ShaderPtr               shader,
                                GraphImageHandle        source,
                                GraphImageHandle        target,
                                float                   scale,
                                Extent2D                size = extent)
    {
        PassResourceBindings bindings(shared::GetTextureToScreenPassReflection());
        for (const auto &result :
             {bindings.UniformData(shared::TextureToScreenPassBindings::gTextureToScreen, shared::TextureToScreenParams{{scale, 0, 0, 0}}),
              bindings.Image(shared::TextureToScreenPassBindings::gSourceTexture, source)})
            if (std::holds_alternative<FrameError>(result))
                return result;
        RasterDraw draw;
        draw.shader         = shader;
        draw.command        = {3, 1, 0, 0};
        draw.scissor.extent = size;
        const PassResourceBindings *groups[]{&bindings};
        const auto                  result = PassResourceBindings::Apply(context, draw, groups);
        if (std::holds_alternative<FrameError>(result))
            return result;
        FrameRasterPass pass;
        pass.color        = target;
        pass.profileLabel = "test.tsaa.sample";
        pass.draws.push_back(std::move(draw));
        return context.Fullscreen(std::move(pass));
    }

    struct ProbeShaders {
        ShaderPtr            fill, scalar, sample;
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context)
        {
            if (fill && scalar && sample)
                return FrameOperationComplete{};
            const std::string                                        vertex = R"(
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
)";
            const std::array<std::pair<ShaderPtr *, std::string>, 3> programs{{
                {&fill,
                 "#include <aurora/pipeline/OpaquePass.slangh>\n" + vertex + "float4 FSMain() : SV_Target { return gOpaquePass.cameraPosition; }"},
                {&scalar,
                 "#include <aurora/pipeline/OpaquePass.slangh>\n" + vertex + "float FSMain() : SV_Target { return gOpaquePass.cameraPosition.x; }"},
                {&sample, "#include <aurora/pipeline/TextureToScreenPass.slangh>\n" + vertex +
                              "float4 FSMain(float4 p : SV_Position) : SV_Target { return float4(gSourceTexture.Load(int3(int2(p.xy),0)).rgb * "
                              "gTextureToScreen.Misc.x,1); }"},
            }};
            for (const auto &[destination, source] : programs) {
                const auto program = CompileHostRaster(context.GetRendererInfo(), source);
                if (!program.vertex || !program.fragment)
                    return FrameError{FrameErrorCode::COMPILE_FAILED, "TSAA probe shader compilation failed"};
                auto created = context.CreateShader(program);
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                *destination = std::get<ShaderPtr>(created);
            }
            return FrameOperationComplete{};
        }
    };

    enum class ReconstructionPattern : uint32_t { CONSTANT, AFFINE, IMPULSE, END };

    struct ResolveInput {
        float                 current = .25f, history = .25f;
        float                 depth = .5f, historyDepth = .5f, reactive = 0;
        Vector4               motion{0, 0, .5f, 1};
        Vector4               exposure{1, 1, 0, 0};
        float                 hasHistory = 1, unknown = 0;
        bool                  mismatchingTap      = false;
        bool                  produceHistoryDepth = false;
        float                 producerReactive    = 0;
        Vector2               jitter{};
        ReconstructionPattern pattern   = ReconstructionPattern::CONSTANT;
        bool                  readFloat = false;
        bool                  grazingDepthRamp    = false;
        bool                  skySilhouette       = false;
    };

    class ResolveProbe final : public IFrameGraphFeature {
    public:
        explicit ResolveProbe(bool reconstruction = false) : reconstruction(reconstruction)
        {
        }
        Name GetName() const override
        {
            return Name("test.tsaa.resolve");
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            auto result = shaders.Prepare(context);
            if (std::holds_alternative<FrameError>(result))
                return result;
            if (reconstruction && (!pattern || !floatBytes)) {
                const std::string                                        vertex = R"(
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
)";
                const std::array<std::pair<ShaderPtr *, std::string>, 2> programs{{
                    {&pattern, "#include <aurora/pipeline/OpaquePass.slangh>\n" + vertex + R"(
float4 FSMain(float4 p : SV_Position) : SV_Target {
    float4 parameters = gOpaquePass.cameraPosition;
    float value = parameters.w;
    if (parameters.x == 1)
        value += .125 * (p.x - parameters.y) + .25 * (p.y - parameters.z);
    else if (parameters.x == 2)
        value *= all(int2(p.xy) == int2(4, 4)) ? 1 : 0;
    return float4(value, value, value, 1);
}
)"},
                    {&floatBytes, "#include <aurora/pipeline/TextureToScreenPass.slangh>\n" + vertex + R"(
float4 FSMain(float4 p : SV_Position) : SV_Target {
    uint bits = asuint(gSourceTexture.Load(int3(int2(p.xy), 0)).r);
    return float4(bits & 255, (bits >> 8) & 255, (bits >> 16) & 255, bits >> 24) / 255.0;
}
)"},
                }};
                for (const auto &[destination, source] : programs) {
                    const auto program = CompileHostRaster(context.GetRendererInfo(), source);
                    if (!program.vertex || !program.fragment)
                        return FrameError{FrameErrorCode::COMPILE_FAILED, "Current reconstruction probe compilation failed"};
                    auto created = context.CreateShader(program);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    *destination = std::get<ShaderPtr>(created);
                }
            }
            ShaderFileSystem files;
            if (!LoadTestShaderSources(files))
                return FrameError{FrameErrorCode::COMPILE_FAILED, "TSAA sources unavailable"};
            for (const auto &[destination, entry] : {std::pair{&resolve, "FSResolve"}, std::pair{&statistics, "FSStatistics"}}) {
                if (reconstruction && destination != &resolve)
                    continue;
                if (*destination)
                    continue;
                auto program = CompileShaderTechnique(files, context.GetRendererInfo().backend,
                                                      {{"aurora/pipeline/Tsaa.slang", "VSMain"}, {"aurora/pipeline/Tsaa.slang", entry}});
                if (const auto *error = std::get_if<RendererError>(&program))
                    return FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
                auto created = context.CreateShader(std::get<RenderTechniqueData>(program));
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                *destination = std::get<ShaderPtr>(created);
            }
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &payload) override
        {
            if (payload.bytes.size() != sizeof(ResolveInput))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Malformed resolve probe input"};
            ResolveInput input;
            std::memcpy(&input, payload.bytes.data(), sizeof(input));
            if (input.readFloat != reconstruction || static_cast<uint32_t>(input.pattern) >= static_cast<uint32_t>(ReconstructionPattern::END))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Unexpected reconstruction probe input"};
            const auto output = context.GetOutput({0, 1});
            if (!output)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing resolve probe output"};
            const Extent2D                   size = output->output.extent;
            std::array<GraphImageHandle, 8> images;
            for (size_t index = 0; index < images.size(); ++index) {
                const auto format = index == 1 || index == 4 ? PixelFormat::R32_SFLOAT
                                    : index == 7             ? PixelFormat::RGBA8_UNORM
                                                             : PixelFormat::RGBA32_SFLOAT;
                const auto image  = NewImage(context, format, size);
                if (const auto *error = std::get_if<FrameError>(&image))
                    return *error;
                images[index] = std::get<GraphImageHandle>(image);
            }
            const std::array<Vector4, 6> constants{{{input.current, input.current, input.current, 1},
                                                    {input.depth, 0, 0, 0},
                                                    input.motion,
                                                    {input.history, input.history, input.history, 1},
                                                    {input.historyDepth, 0, 0, 0},
                                                    {input.reactive, 0, 0, 0}}};
            for (size_t index = 0; index < constants.size(); ++index) {
                const auto result =
                    Fill(context, index == 1 || index == 4 ? shaders.scalar : shaders.fill, images[index], constants[index], LoadOp::CLEAR, {{0, 0}, size});
                if (std::holds_alternative<FrameError>(result))
                    return result;
            }
            if (input.mismatchingTap) {
                const auto result = Fill(context, shaders.scalar, images[4], {.75f, 0, 0, 0}, LoadOp::LOAD, {{4, 4}, {1, 1}});
                if (std::holds_alternative<FrameError>(result))
                    return result;
            }
            if (input.grazingDepthRamp) {
                // Smooth 5%-per-row grazing depth ramp (exceeds flat 1% tolerance) with matching motion.z and historyDepth.
                for (uint32_t row = 0; row < size.height; ++row) {
                    const float z = 0.25f + 0.05f * float(row);
                    const Rect2D strip{{0, int32_t(row)}, {size.width, 1}};
                    for (const auto result : {Fill(context, shaders.scalar, images[1], {z, 0, 0, 0}, LoadOp::LOAD, strip),
                                              Fill(context, shaders.fill, images[2], {0, 0, z, 1}, LoadOp::LOAD, strip),
                                              Fill(context, shaders.scalar, images[4], {z, 0, 0, 0}, LoadOp::LOAD, strip)})
                        if (std::holds_alternative<FrameError>(result))
                            return result;
                }
            }
            if (input.skySilhouette) {
                // Left half (x < 4): background sky with reactive = 1; right half (x >= 4): foreground geometry with reactive = 0.
                const Rect2D skyRect{{0, 0}, {4, size.height}};
                for (const auto result : {Fill(context, shaders.scalar, images[1], {1.f, 0, 0, 0}, LoadOp::LOAD, skyRect),
                                          Fill(context, shaders.fill, images[2], {0, 0, 0, 1}, LoadOp::LOAD, skyRect),
                                          Fill(context, shaders.scalar, images[4], {0.f, 0, 0, 0}, LoadOp::LOAD, skyRect),
                                          Fill(context, shaders.fill, images[5], {1.f, 0, 0, 1}, LoadOp::LOAD, skyRect)})
                    if (std::holds_alternative<FrameError>(result))
                        return result;
            }
            if (reconstruction) {
                const auto result =
                    Fill(context, pattern, images[0], {static_cast<float>(input.pattern), input.jitter.x, input.jitter.y, input.current},
                         LoadOp::CLEAR, {{0, 0}, size});
                if (std::holds_alternative<FrameError>(result))
                    return result;
            }
            shared::TsaaParams params{};
            params.inverseViewProjection = params.view = params.previousViewProjection = params.previousView = RenderIdentityMatrix();
            params.extentJitter = {float(size.width), float(size.height), input.jitter.x, input.jitter.y};
            params.filter       = {.9f, 1, .01f, .01f};
            params.options      = {input.hasHistory, input.unknown, 0, 0};
            params.temporal     = {0, 0, 0, input.skySilhouette ? 1.f : 0.f};
            params.exposure     = input.exposure;
            const auto execute = [&](ShaderPtr shader, std::initializer_list<RasterColorAttachment> destinations,
                                     const std::array<GraphImageHandle, 8> &sources, const char *label) -> FrameOperationResult {
                PassResourceBindings bindings(shared::GetTsaaPassReflection());
                auto                 result = bindings.UniformData(shared::TsaaPassBindings::gTsaa, params);
                if (std::holds_alternative<FrameError>(result))
                    return result;
                const std::array slots{shared::TsaaPassBindings::gCurrent,      shared::TsaaPassBindings::gDepth,
                                       shared::TsaaPassBindings::gMotion,       shared::TsaaPassBindings::gHistory,
                                       shared::TsaaPassBindings::gHistoryDepth, shared::TsaaPassBindings::gReactive};
                for (size_t i = 0; i < slots.size(); ++i) {
                    result = bindings.Image(slots[i], sources[i]);
                    if (std::holds_alternative<FrameError>(result))
                        return result;
                }
                RasterDraw draw;
                draw.shader         = shader;
                draw.command        = {3, 1, 0, 0};
                draw.scissor.extent = size;
                const PassResourceBindings *groups[]{&bindings};
                result = PassResourceBindings::Apply(context, draw, groups);
                if (std::holds_alternative<FrameError>(result))
                    return result;
                FrameRasterPass pass;
                if (destinations.size() == 1) {
                    const auto &single = *destinations.begin();
                    pass.color         = single.image;
                    pass.clear         = single.clear;
                } else {
                    pass.colors.assign(destinations.begin(), destinations.end());
                }
                pass.profileLabel = label;
                pass.draws.push_back(std::move(draw));
                return context.Fullscreen(std::move(pass));
            };
            if (input.produceHistoryDepth) {
                const auto scratchColor = NewImage(context, PixelFormat::RGBA32_SFLOAT, size);
                if (const auto *error = std::get_if<FrameError>(&scratchColor))
                    return *error;
                const auto depth = NewImage(context, PixelFormat::R32_SFLOAT, size);
                if (const auto *error = std::get_if<FrameError>(&depth))
                    return *error;
                const auto response = NewImage(context, PixelFormat::RGBA32_SFLOAT, size);
                if (const auto *error = std::get_if<FrameError>(&response))
                    return *error;
                auto previousInputs = images;
                previousInputs[5]   = std::get<GraphImageHandle>(response);
                auto result         = Fill(context, shaders.fill, previousInputs[5], {input.producerReactive, 0, 0, 0}, LoadOp::CLEAR, {{0, 0}, size});
                if (std::holds_alternative<FrameError>(result))
                    return result;
                const auto produced = std::get<GraphImageHandle>(depth);
                result              = execute(resolve,
                                              {RasterColorAttachment{.image = std::get<GraphImageHandle>(scratchColor)},
                                               RasterColorAttachment{.image = produced, .clear = {-1.f, 0.f, 0.f, 0.f}}},
                                              previousInputs, "test.tsaa.history-depth");
                if (std::holds_alternative<FrameError>(result))
                    return result;
                images[4] = produced;
            }
            const auto resolveDepth = NewImage(context, PixelFormat::R32_SFLOAT, size);
            if (const auto *error = std::get_if<FrameError>(&resolveDepth))
                return *error;
            auto result = execute(resolve,
                                  {RasterColorAttachment{.image = images[6]},
                                   RasterColorAttachment{.image = std::get<GraphImageHandle>(resolveDepth), .clear = {-1.f, 0.f, 0.f, 0.f}}},
                                  images, "test.tsaa.resolve");
            if (std::holds_alternative<FrameError>(result))
                return result;
            if (!reconstruction) {
                result = execute(statistics, {RasterColorAttachment{.image = images[7]}}, images, "test.tsaa.statistics");
                if (std::holds_alternative<FrameError>(result))
                    return result;
                result = context.CollectImageStatistics(
                    {images[7], GetName(), {0, 1}, size, {{Name("packet"), context.GetInputs().prepared->packetSequence}}});
                if (std::holds_alternative<FrameError>(result))
                    return result;
            }
            const float scale = std::isfinite(input.exposure.x) && input.exposure.x > 0 ? 1.f / input.exposure.x : 1;
            result            = Sample(context, reconstruction ? floatBytes : shaders.sample, images[6], output->color, scale, size);
            if (std::holds_alternative<FrameError>(result))
                return result;
            return context.Export(output->color);
        }

    private:
        ProbeShaders shaders;
        ShaderPtr    resolve, statistics;
        ShaderPtr    pattern, floatBytes;
        bool         reconstruction;
    };

    enum class ResponseWrite : uint8_t { PRESERVE, CLEAR, DISCARD_LOAD, DISCARD_STORE, RESOLVE, COPY, COMPUTE, CUSTOM, END };
    enum class ResponseTarget : uint8_t { COLOR, DEPTH, REACTIVE, END };

    class ResponseProbe final : public ISceneRenderExtension {
    public:
        explicit ResponseProbe(bool late) : late(late)
        {
        }
        Name GetName() const override
        {
            return Name(late ? "test.tsaa.response.late" : "test.tsaa.response.early");
        }
        uint32_t GetOrder() const override
        {
            return late ? 100 : 0;
        }
        bool RequiresDepth() const override
        {
            return false;
        }
        SceneTemporalResponse GetTemporalResponse() const override
        {
            return SceneTemporalResponse::REACTIVE;
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
        {
            if (payload.bytes.size() != 3 || payload.bytes[0] >= static_cast<uint8_t>(ResponseWrite::END) || payload.bytes[1] > 1 ||
                payload.bytes[2] >= static_cast<uint8_t>(ResponseTarget::END))
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Unexpected reactive response probe input"};
            return {};
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            const auto prepared = shaders.Prepare(context);
            if (std::holds_alternative<FrameError>(prepared) || !late || compute)
                return prepared;
            ShaderFileSystem files;
            if (!files.AddVirtualFile("test/ResponseWrite.slang", std::string(HostShaderAttributes) + R"(
[AuroraResource(1,0,"test/ResponseWrite")] [[vk::binding(0,1)]] RWTexture2D<float4> target
#if AURORA_TARGET_DXIL
    : register(u0, space1)
#endif
;
[numthreads(1, 1, 1)] void CSMain(uint3 id : SV_DispatchThreadID) { target[id.xy] = 0; }
)") || !files.AddVirtualFile("test/ResponseWrite.slang.json", R"({"entries":["CSMain"],"variants":[]})"))
                return FrameError{FrameErrorCode::COMPILE_FAILED, "Reactive response probe shader registration failed"};
            ShaderTechnique technique;
            technique.compute = {"test/ResponseWrite.slang", "CSMain"};
            auto program      = CompileShaderTechnique(files, context.GetRendererInfo().backend, technique);
            if (const auto *error = std::get_if<RendererError>(&program))
                return FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
            auto shader = context.CreateShader(std::get<RenderTechniqueData>(program));
            if (const auto *error = std::get_if<FrameError>(&shader))
                return *error;
            compute = std::get<ShaderPtr>(std::move(shader));
            return FrameOperationComplete{};
        }
        FrameOperationResult
        Build(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &payload) override
        {
            if (!stage.temporalResponse.graph)
                return FrameError{FrameErrorCode::INVALID_STATE, "Expected reactive response attachment"};
            const auto write      = static_cast<ResponseWrite>(payload.bytes[0]);
            const auto targetKind = static_cast<ResponseTarget>(payload.bytes[2]);
            const auto target     = targetKind == ResponseTarget::COLOR   ? stage.color
                                    : targetKind == ResponseTarget::DEPTH ? stage.depth
                                                                          : stage.temporalResponse;
            if (write == ResponseWrite::RESOLVE) {
                Image::Descriptor descriptor;
                descriptor.extent  = {extent.width, extent.height, 1};
                descriptor.samples = SampleCount::X4;
                descriptor.format  = targetKind == ResponseTarget::COLOR   ? PixelFormat::RGBA16_SFLOAT
                                     : targetKind == ResponseTarget::DEPTH ? PixelFormat::D32
                                                                           : PixelFormat::RGBA8_UNORM;
                descriptor.usage   = targetKind == ResponseTarget::DEPTH ? ImageUsageFlagBit::DEPTH_STENCIL : ImageUsageFlagBit::RENDER_TARGET;
                const auto image   = context.CreateImage(descriptor);
                if (const auto *error = std::get_if<FrameError>(&image))
                    return *error;
                FrameRasterPass pass;
                if (targetKind == ResponseTarget::DEPTH) {
                    pass.depth          = RasterDepthAttachment{.image = std::get<GraphImageHandle>(image)};
                    pass.depth->resolve = RasterDepthResolve{.image = target, .mode = DepthResolveMode::MINIMUM};
                } else {
                    pass.color        = std::get<GraphImageHandle>(image);
                    pass.colorResolve = RasterColorResolve{.image = target};
                }
                if (payload.bytes[1]) {
                    RasterDraw draw;
                    draw.command = {3, 1, 0, 0};
                    pass.draws.push_back(std::move(draw));
                    return context.Fullscreen(std::move(pass));
                }
                return context.Raster(std::move(pass));
            }
            if (write == ResponseWrite::COPY) {
                const uint32_t               stride = targetKind == ResponseTarget::COLOR ? 8 : 4;
                const std::vector<std::byte> bytes(extent.width * extent.height * stride);
                const auto                   uploaded = context.Upload(bytes, BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::STORAGE);
                if (const auto *error = std::get_if<FrameError>(&uploaded))
                    return *error;
                const auto          buffer = std::get<RasterBufferRange>(uploaded);
                BufferImageCopyPass pass;
                pass.buffer              = buffer.buffer;
                pass.image               = target;
                pass.region.bufferOffset = buffer.offset;
                pass.region.imageExtent  = {extent.width, extent.height, 1};
                return context.Copy(std::move(pass));
            }
            if (write == ResponseWrite::COMPUTE) {
                FrameComputePass pass;
                pass.shader   = compute;
                pass.dispatch = CmdDispatch{extent.width, extent.height, 1};
                ComputeBindingDraft bindings;
                bindings.images.push_back({1, 0, target, {}, FrameAccessMode::WRITE});
                const auto bound = SetComputeBindings(pass, std::move(bindings));
                if (std::holds_alternative<FrameError>(bound))
                    return bound;
                return context.Compute(std::move(pass));
            }
            if (write == ResponseWrite::CUSTOM) {
                class ProbeEncoder final : public FrameCustomPassEncoder {
                    FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
                    {
                        return FrameOperationComplete{};
                    }
                };
                FrameCustomPass pass;
                pass.name    = "test.response.overwrite";
                pass.encoder = std::make_shared<ProbeEncoder>();
                pass.images.push_back({1, 0, target, {}, FrameAccessMode::WRITE, FrameImageBindingKind::STORAGE});
                return context.Custom(std::move(pass));
            }
            const auto load = write == ResponseWrite::CLEAR ? LoadOp::CLEAR : write == ResponseWrite::DISCARD_LOAD ? LoadOp::DONT_CARE : LoadOp::LOAD;
            const auto store = write == ResponseWrite::DISCARD_STORE ? StoreOp::DONT_CARE : StoreOp::STORE;
            return Fill(context, shaders.fill, stage.temporalResponse, {1, 1, 1, 1}, load, {late ? Offset2D{3, 3} : Offset2D{1, 1}, {4, 4}}, store,
                        payload.bytes[1] != 0);
        }
        FrameOperationResult
        MeasureSceneColor(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &) override
        {
            if (!late)
                return FrameOperationComplete{};
            const auto image = NewImage(context, PixelFormat::RGBA8_UNORM);
            if (const auto *error = std::get_if<FrameError>(&image))
                return *error;
            const auto measured = std::get<GraphImageHandle>(image);
            const auto sampled  = Sample(context, shaders.sample, stage.temporalResponse, measured, 1);
            if (std::holds_alternative<FrameError>(sampled))
                return sampled;
            return context.CollectImageStatistics({measured, GetName(), stage.view.id, extent, {}});
        }

    private:
        bool         late;
        ProbeShaders shaders;
        ShaderPtr    compute;
    };

    enum class MeterWrite : uint8_t { NONE, COLOR, DEPTH, REACTIVE, END };

    class MeterProbe final : public ISceneRenderExtension {
    public:
        explicit MeterProbe(bool measure) : measure(measure)
        {
        }
        Name GetName() const override
        {
            return Name(measure ? "test.tsaa.meter" : "test.tsaa.last-contributor");
        }
        uint32_t GetOrder() const override
        {
            return measure ? 0 : 100;
        }
        bool RequiresDepth() const override
        {
            return false;
        }
        SceneTemporalResponse GetTemporalResponse() const override
        {
            return SceneTemporalResponse::STABLE;
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
        {
            if (!payload.bytes.empty() && (payload.bytes.size() != 1 || payload.bytes.front() >= static_cast<uint8_t>(MeterWrite::END)))
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Unexpected meter input"};
            return {};
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            return shaders.Prepare(context);
        }
        FrameOperationResult Build(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &) override
        {
            source            = stage.color;
            const float value = measure ? .125f : .25f;
            return Fill(context, shaders.fill, stage.color, {value, value, value, 1}, LoadOp::LOAD);
        }
        FrameOperationResult
        MeasureSceneColor(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &payload) override
        {
            if (!measure)
                return FrameOperationComplete{};
            ++measurements;
            if (stage.color != source)
                return FrameError{FrameErrorCode::INVALID_STATE, "Meter did not receive the current scene attachment"};
            const auto write = payload.bytes.empty() ? MeterWrite::NONE : static_cast<MeterWrite>(payload.bytes.front());
            if (write == MeterWrite::COLOR || write == MeterWrite::REACTIVE) {
                const auto target = write == MeterWrite::COLOR ? stage.color : stage.temporalResponse;
                if (!target.graph)
                    return FrameError{FrameErrorCode::INVALID_STATE, "Expected protected metering attachment"};
                return Fill(context, shaders.fill, target, {.9f, .9f, .9f, 1}, LoadOp::LOAD);
            }
            const auto created = NewImage(context, PixelFormat::RGBA8_UNORM);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            const auto measured = std::get<GraphImageHandle>(created);
            if (write == MeterWrite::DEPTH) {
                if (!stage.depth.graph)
                    return FrameError{FrameErrorCode::INVALID_STATE, "Expected protected metering depth"};
                FrameRasterPass pass;
                pass.color = measured;
                pass.depth = RasterDepthAttachment{.image = stage.depth, .load = LoadOp::CLEAR};
                return context.Raster(std::move(pass));
            }
            const auto result = Sample(context, shaders.sample, stage.color, measured, 1);
            if (std::holds_alternative<FrameError>(result))
                return result;
            return context.CollectImageStatistics({measured,
                                                   GetName(),
                                                   stage.view.id,
                                                   extent,
                                                   {{Name("graph"), source.graph},
                                                    {Name("buildColor"), source.index},
                                                    {Name("meterReadColor"), stage.color.index},
                                                    {Name("meterOutput"), measured.index}}});
        }
        std::atomic_uint32_t measurements = 0;

    private:
        bool             measure;
        ProbeShaders     shaders;
        GraphImageHandle source;
    };

    class TsaaResolveNativeTest : public testing::TestWithParam<uint32_t> {
    protected:
        void SetUp() override
        {
            previous = ShaderCompilerFactory::Get().GetCompiler();
            ShaderCompilerFactory::Get().Register(&compiler);
            RendererInitInfo info;
            info.backend                 = GetParam() == 2 ? API::DX12 : API::VULKAN;
            info.vulkan.dynamicRendering = GetParam() != 1;
            info.prepareWorkers = info.encodeWorkers = 3;
            info.enableValidation                    = true;
            provider                                 = CreateRendererProvider();
            auto created                             = provider->Create(info);
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<IRenderer>>(created));
            renderer = std::move(std::get<std::unique_ptr<IRenderer>>(created));
        }
        void TearDown() override
        {
            if (renderer) {
                renderer->RequestShutdown();
                EXPECT_TRUE(Until([&] { return Find<RendererStopped>(); }));
                renderer.reset();
            }
            provider.reset();
            Instance::Destroy();
            ShaderCompilerFactory::Get().Register(previous);
        }
        template <class T>
        const T *Find() const
        {
            for (const auto &event : events)
                if (const auto *value = std::get_if<T>(&event))
                    return value;
            return nullptr;
        }
        template <class Predicate>
        bool Until(Predicate predicate)
        {
            const auto start    = std::chrono::steady_clock::now();
            const auto deadline = start + 120s;
            do {
                std::array<RendererEvent, 16> batch;
                const auto                    count = renderer->PollEvents(batch);
                for (size_t i = 0; i < count; ++i)
                    events.push_back(std::move(batch[i]));
                if (predicate())
                    return true;
                if (std::chrono::steady_clock::now() - start < 5ms)
                    std::this_thread::yield();
                else
                    std::this_thread::sleep_for(1ms);
            } while (std::chrono::steady_clock::now() < deadline);
            return false;
        }
        void Submit(std::unique_ptr<FramePacket> packet, std::string_view expectedFailure = {})
        {
            events.clear();
            packet->sequence  = ++sequence;
            packet->readbacks = {{0, 1}};
            auto result       = renderer->TrySubmit(packet);
            if (result.status == PacketSubmitStatus::BUSY)
                ASSERT_TRUE(Until([&] {
                    result = renderer->TrySubmit(packet);
                    return result.status != PacketSubmitStatus::BUSY;
                }));
            ASSERT_EQ(result.status, PacketSubmitStatus::ACCEPTED) << result.error.message;
            ASSERT_TRUE(Until([&] { return Find<RendererFailure>() || (Find<FrameCompleted>() && Find<ViewportReadback>()); }));
            if (!expectedFailure.empty()) {
                const auto *failure = Find<RendererFailure>();
                ASSERT_TRUE(failure);
                EXPECT_EQ(failure->packetSequence, sequence);
                EXPECT_NE(failure->error.message.find(expectedFailure), std::string::npos) << failure->error.message;
                EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
                EXPECT_FALSE(Find<FrameCompleted>());
                EXPECT_FALSE(Find<ViewportReadback>());
                return;
            }
            if (const auto *failure = Find<RendererFailure>())
                FAIL() << failure->error.message;
            ASSERT_EQ(Find<FrameCompleted>()->sequence, sequence);
            ASSERT_EQ(Find<ViewportReadback>()->sequence, sequence);
        }
        std::unique_ptr<FramePacket>
        MeterFrame(const SceneViewSettings &settings, const std::shared_ptr<MeterProbe> &meter, MeterWrite write = MeterWrite::NONE)
        {
            auto packet = std::make_unique<FramePacket>();
            if (!sequence) {
                packet->commands = {CreateScene{{0, 1}, {}}, CreateViewport{{0, 1}, {.extent = extent}},
                                    CreateView{{0, 1}, {.scene = {0, 1}, .output = {0, 1}}}};
                EXPECT_FALSE(RegisterScenePass(*packet, {63, 1}, TestShaderSources()));
                packet->featureCommands.push_back(RegisterSceneExtension{{1, 1}, {63, 1}, meter});
                packet->featureCommands.push_back(RegisterSceneExtension{{2, 1}, {63, 1}, std::make_shared<MeterProbe>(false)});
            }
            packet->extensions = {SceneViewInput(Name("aurora.scene"), {0, 1}, settings),
                                  {Name("test.tsaa.meter"), {static_cast<uint8_t>(write)}, {{0, 1}}, {}},
                                  {Name("test.tsaa.last-contributor"), {}, {{0, 1}}, {}}};
            return packet;
        }
        void Resolve(const ResolveInput &input, Extent2D size = extent)
        {
            auto packet = std::make_unique<FramePacket>();
            if (!sequence) {
                packet->commands.push_back(CreateViewport{{0, 1}, {.extent = size}});
                packet->featureCommands.push_back(
                    RegisterRenderFeature{{1, 1}, Name("test.tsaa.resolve"), std::make_shared<ResolveProbe>(input.readFloat)});
            }
            FrameExtensionPayload payload{Name("test.tsaa.resolve"), {}, {{0, 1}}, {}};
            payload.bytes.resize(sizeof(input));
            std::memcpy(payload.bytes.data(), &input, sizeof(input));
            packet->extensions.push_back(std::move(payload));
            ASSERT_NO_FATAL_FAILURE(Submit(std::move(packet)));
        }
        void ReadReconstruction(std::array<float, 64> &values)
        {
            const auto *pixels = Find<ViewportReadback>();
            ASSERT_TRUE(pixels);
            ASSERT_EQ(pixels->format, PixelFormat::RGBA8_UNORM);
            ASSERT_EQ(pixels->bytes.size(), values.size() * 4);
            for (size_t i = 0; i < values.size(); ++i) {
                const auto    *bytes = pixels->bytes.data() + i * 4;
                const uint32_t bits  = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
                values[i]            = std::bit_cast<float>(bits);
                ASSERT_TRUE(std::isfinite(values[i])) << "pixel=" << i;
            }
        }
        const FrameImageStatistics *Statistics(Name name) const
        {
            const auto *completed = Find<FrameCompleted>();
            if (!completed)
                return nullptr;
            const auto found = std::ranges::find(completed->imageStatistics, name, &FrameImageStatistics::feature);
            return found == completed->imageStatistics.end() ? nullptr : &*found;
        }
        void CheckBins(SceneTsaaRejectReason reason, bool)
        {
            const auto *statistics = Statistics(Name("test.tsaa.resolve"));
            ASSERT_TRUE(statistics);
            EXPECT_EQ(std::accumulate(statistics->bins.begin(), statistics->bins.end(), uint64_t{0}), 64u);
            EXPECT_EQ(statistics->bins[static_cast<uint32_t>(reason)], 64u);
            if (reason != SceneTsaaRejectReason::ACCEPTED)
                EXPECT_EQ(statistics->channelSums[1], 0u);
            EXPECT_EQ(statistics->channelSums[3], 64u * 255);
            ASSERT_EQ(statistics->values.size(), 1u);
            EXPECT_EQ(statistics->values.front().value, sequence);
        }
        ShaderCompilerSlang                compiler;
        IShaderCompiler                   *previous = nullptr;
        std::unique_ptr<IRendererProvider> provider;
        std::unique_ptr<IRenderer>         renderer;
        std::vector<RendererEvent>         events;
        uint64_t                           sequence = 0;
    };
    class TsaaResolveAttachmentTest : public TsaaResolveNativeTest {};
} // namespace

TEST_P(TsaaResolveNativeTest, CurrentReconstructionPreservesConstantsAtEveryJitterPhase)
{
    for (const uint32_t sample : {0u, 1u, 4u, 8u}) {
        const auto jitter = sample ? SceneTsaaJitter(sample - 1) : Vector2{};
        SCOPED_TRACE(testing::Message() << "sample=" << sample << " jitter=" << jitter.x << ',' << jitter.y);
        for (const float value : {0.f, .25f, 4.f}) {
            SCOPED_TRACE(value);
            ResolveInput input;
            input.current    = value;
            input.hasHistory = 0;
            input.jitter     = jitter;
            input.readFloat  = true;
            ASSERT_NO_FATAL_FAILURE(Resolve(input));
            std::array<float, 64> actual;
            ASSERT_NO_FATAL_FAILURE(ReadReconstruction(actual));
            double maximum = 0;
            for (const float reconstructed : actual)
                maximum = std::max(maximum, std::abs(double(reconstructed) - value));
            EXPECT_LE(maximum, 1.e-5);
        }
    }
}

TEST_P(TsaaResolveNativeTest, CurrentReconstructionPreservesAffineFirstMoment)
{
    for (const uint32_t sample : {0u, 1u, 4u, 8u}) {
        const auto jitter = sample ? SceneTsaaJitter(sample - 1) : Vector2{};
        SCOPED_TRACE(testing::Message() << "sample=" << sample << " jitter=" << jitter.x << ',' << jitter.y);
        ResolveInput input;
        input.hasHistory = 0;
        input.jitter     = jitter;
        input.pattern    = ReconstructionPattern::AFFINE;
        input.readFloat  = true;
        ASSERT_NO_FATAL_FAILURE(Resolve(input));
        std::array<float, 64> actual;
        ASSERT_NO_FATAL_FAILURE(ReadReconstruction(actual));
        double   maximum = 0, signedError = 0;
        uint32_t worst = 0;
        for (uint32_t y = 1; y < 7; ++y)
            for (uint32_t x = 1; x < 7; ++x) {
                const double expected   = .25 + .125 * (x + .5) + .25 * (y + .5);
                const double difference = actual[y * 8 + x] - expected;
                signedError += difference;
                if (std::abs(difference) > maximum) {
                    maximum = std::abs(difference);
                    worst   = y * 8 + x;
                }
            }
        EXPECT_LE(maximum, 1.e-5) << "worst_pixel=" << worst << " mean_signed_error=" << signedError / 36;
    }
}

TEST_P(TsaaResolveNativeTest, CurrentReconstructionImpulseHasBilinearFootprintAndMoments)
{
    for (const uint32_t sample : {0u, 1u, 4u, 8u}) {
        const auto jitter = sample ? SceneTsaaJitter(sample - 1) : Vector2{};
        SCOPED_TRACE(testing::Message() << "sample=" << sample << " jitter=" << jitter.x << ',' << jitter.y);
        ResolveInput input;
        input.current    = 4;
        input.hasHistory = 0;
        input.jitter     = jitter;
        input.pattern    = ReconstructionPattern::IMPULSE;
        input.readFloat  = true;
        ASSERT_NO_FATAL_FAILURE(Resolve(input));
        std::array<float, 64> actual;
        ASSERT_NO_FATAL_FAILURE(ReadReconstruction(actual));
        const double centerX = 4.0 - jitter.x, centerY = 4.0 - jitter.y;
        const auto   axisWeight = [](uint32_t pixel, double center) {
            const double lower = std::floor(center), fraction = center - lower;
            return pixel == lower ? 1 - fraction : pixel == lower + 1 ? fraction : 0.0;
        };
        double mass = 0, firstX = 0, firstY = 0, secondX = 0, secondY = 0, maximum = 0, minimum = 4;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 8; ++x) {
                const double value    = actual[y * 8 + x];
                const double expected = 4 * axisWeight(x, centerX) * axisWeight(y, centerY);
                mass += value;
                firstX += value * x;
                firstY += value * y;
                secondX += value * (x - centerX) * (x - centerX);
                secondY += value * (y - centerY) * (y - centerY);
                maximum = std::max(maximum, std::abs(value - expected));
                minimum = std::min(minimum, value);
            }
        ASSERT_GT(mass, 0);
        EXPECT_NEAR(mass, 4, 1.e-5);
        EXPECT_GE(minimum, 0);
        EXPECT_LE(maximum, 1.e-5);
        EXPECT_NEAR(firstX / mass, centerX, 1.e-5);
        EXPECT_NEAR(firstY / mass, centerY, 1.e-5);
        EXPECT_NEAR(secondX / mass, std::abs(jitter.x) * (1 - std::abs(jitter.x)), 1.e-5);
        EXPECT_NEAR(secondY / mass, std::abs(jitter.y) * (1 - std::abs(jitter.y)), 1.e-5);
    }
}

TEST_P(TsaaResolveNativeTest, PreExposureRatioIsAppliedExactlyOnceBeforeHistoryComparison)
{
    uint64_t             baselineWeight = 0;
    std::vector<uint8_t> baselinePixels;
    for (const auto exposure : {Vector4{1, 1, 0, 0}, Vector4{1, 4, 0, 0}, Vector4{2, .5f, 0, 0}, Vector4{.5f, 2, 0, 0}}) {
        ResolveInput input;
        input.exposure = exposure;
        input.current *= exposure.x;
        input.history *= exposure.y;
        ASSERT_NO_FATAL_FAILURE(Resolve(input));
        ASSERT_NO_FATAL_FAILURE(CheckBins(SceneTsaaRejectReason::ACCEPTED, false));
        const auto *statistics = Statistics(Name("test.tsaa.resolve"));
        ASSERT_TRUE(statistics);
        const auto *pixels = Find<ViewportReadback>();
        ASSERT_TRUE(pixels);
        if (baselinePixels.empty()) {
            baselineWeight = statistics->channelSums[1];
            baselinePixels = pixels->bytes;
            EXPECT_NEAR(double(baselineWeight) / 64, .9 * 255, 1);
            EXPECT_NEAR(pixels->bytes[(4 * 8 + 4) * 4], 64, 1);
        } else {
            EXPECT_EQ(statistics->channelSums[1], baselineWeight);
            EXPECT_EQ(pixels->bytes, baselinePixels);
        }
    }
}

TEST_P(TsaaResolveNativeTest, StatisticsReportExactHardRejectionReasons)
{
    struct Case {
        const char           *name;
        ResolveInput          input;
        SceneTsaaRejectReason reason;
        bool                  beforeBounds;
    };
    const float             nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    const std::vector<Case> cases{
        {"no history", {.hasHistory = 0}, SceneTsaaRejectReason::NO_HISTORY, true},
        {"nan current", {.current = nan}, SceneTsaaRejectReason::INVALID_CURRENT, true},
        {"infinite current", {.current = inf}, SceneTsaaRejectReason::INVALID_CURRENT, true},
        {"nan reactive", {.reactive = nan}, SceneTsaaRejectReason::INVALID_CURRENT, true},
        {"infinite reactive", {.reactive = inf}, SceneTsaaRejectReason::INVALID_CURRENT, true},
        {"negative infinite reactive", {.reactive = -inf}, SceneTsaaRejectReason::INVALID_CURRENT, true},
        {"missing motion", {.motion = {0, 0, .5f, 0}}, SceneTsaaRejectReason::INVALID_MOTION, true},
        {"nonfinite motion", {.motion = {inf, 0, .5f, 1}}, SceneTsaaRejectReason::INVALID_MOTION, true},
        {"outside history", {.motion = {2, 0, .5f, 1}}, SceneTsaaRejectReason::OUT_OF_BOUNDS, true},
        {"invalid depth", {.depth = 1.5f}, SceneTsaaRejectReason::INVALID_MOTION, true},
        {"nan history", {.history = nan}, SceneTsaaRejectReason::INVALID_HISTORY, false},
        {"infinite history", {.history = inf}, SceneTsaaRejectReason::INVALID_HISTORY, false},
        {"negative history depth", {.historyDepth = -1}, SceneTsaaRejectReason::INVALID_HISTORY, false},
        {"zero current exposure", {.exposure = {0, 1, 0, 0}}, SceneTsaaRejectReason::INVALID_HISTORY, false},
        {"zero previous exposure", {.exposure = {1, 0, 0, 0}}, SceneTsaaRejectReason::INVALID_HISTORY, false},
        {"nan exposure", {.exposure = {nan, 1, 0, 0}}, SceneTsaaRejectReason::INVALID_HISTORY, false},
        {"infinite exposure", {.exposure = {1, inf, 0, 0}}, SceneTsaaRejectReason::INVALID_HISTORY, false},
        {"underflow ratio",
         {.exposure = {std::numeric_limits<float>::min(), std::numeric_limits<float>::max(), 0, 0}},
         SceneTsaaRejectReason::INVALID_HISTORY,
         false},
        {"overflow ratio",
         {.exposure = {std::numeric_limits<float>::max(), std::numeric_limits<float>::min(), 0, 0}},
         SceneTsaaRejectReason::INVALID_HISTORY,
         false},
        {"depth mismatch", {.historyDepth = .75f}, SceneTsaaRejectReason::DEPTH_MISMATCH, false},
        {"reactive", {.reactive = 1}, SceneTsaaRejectReason::REACTIVE, false},
        {"unknown response", {.unknown = 1}, SceneTsaaRejectReason::UNKNOWN_RESPONSE, true},
    };
    for (const auto &test : cases) {
        SCOPED_TRACE(test.name);
        ASSERT_NO_FATAL_FAILURE(Resolve(test.input));
        ASSERT_NO_FATAL_FAILURE(CheckBins(test.reason, test.beforeBounds));
        if (test.reason == SceneTsaaRejectReason::INVALID_CURRENT) {
            const auto *pixels = Find<ViewportReadback>();
            ASSERT_TRUE(pixels);
            for (size_t i = 0; i < pixels->bytes.size(); ++i)
                if (i % 4 != 3)
                    EXPECT_EQ(pixels->bytes[i], 0u) << "channel=" << i;
        }
    }
    ASSERT_NO_FATAL_FAILURE(Resolve({.mismatchingTap = true}));
    const auto *statistics = Statistics(Name("test.tsaa.resolve"));
    ASSERT_TRUE(statistics);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::DEPTH_MISMATCH)], 4u);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::ACCEPTED)], 60u);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::OUT_OF_BOUNDS)], 0u);
}

TEST_P(TsaaResolveNativeTest, BorderAndNonPowerOfTwoTopRowRemainInBoundsWhenStatic)
{
    const Extent2D nonPot{8, 1080};
    ASSERT_NO_FATAL_FAILURE(Resolve({}, nonPot));
    const auto *statistics = Statistics(Name("test.tsaa.resolve"));
    ASSERT_TRUE(statistics);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::ACCEPTED)], uint64_t(nonPot.width) * nonPot.height);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::OUT_OF_BOUNDS)], 0u);
}

TEST_P(TsaaResolveNativeTest, GrazingDepthPlaneAcceptsWhileSilhouetteMismatchStillRejects)
{
    ASSERT_NO_FATAL_FAILURE(Resolve({.produceHistoryDepth = true, .grazingDepthRamp = true}));
    const auto *statistics = Statistics(Name("test.tsaa.resolve"));
    ASSERT_TRUE(statistics);
    // Smooth 5%-per-row grazing ramp exceeds flat 1% tolerance, yet minmod slope accepts interior rows.
    EXPECT_GE(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::ACCEPTED)], 48u);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::OUT_OF_BOUNDS)], 0u);
}

TEST_P(TsaaResolveNativeTest, HighContrastEdgeRetainsBoundedHistoryWeight)
{
    ASSERT_NO_FATAL_FAILURE(Resolve({.current = 0.02f, .history = 4.0f}));
    const auto *statistics = Statistics(Name("test.tsaa.resolve"));
    ASSERT_TRUE(statistics);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::ACCEPTED)], 64u);
    // Bounded luminance confidence keeps >= 0.25 * 0.9 = 0.225 history weight (~57/255) instead of collapsing near 0.
    EXPECT_GE(double(statistics->channelSums[1]) / 64.0, 50.0);
}

TEST_P(TsaaResolveNativeTest, SkyReactiveDoesNotBleedAcrossForegroundSilhouette)
{
    ASSERT_NO_FATAL_FAILURE(Resolve({.jitter = {-0.25f, 0.f}, .skySilhouette = true}));
    const auto *statistics = Statistics(Name("test.tsaa.resolve"));
    ASSERT_TRUE(statistics);
    // Sky x=0..2 rejects as REACTIVE (24), sky silhouette x=3 hits foreground depth (8), all 32 foreground pixels including x=4 accept.
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::REACTIVE)], 24u);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::DEPTH_MISMATCH)], 8u);
    EXPECT_EQ(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::ACCEPTED)], 32u);
}

TEST_P(TsaaResolveNativeTest, ProducedHistoryDepthRejectsNonfiniteResponseOnTheNextResolve)
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    for (const float response : {0.f, 1.f, nan, inf, -inf, 0.f}) {
        SCOPED_TRACE(response);
        ASSERT_NO_FATAL_FAILURE(Resolve({.produceHistoryDepth = true, .producerReactive = response}));
        const auto reason = std::isfinite(response) ? SceneTsaaRejectReason::ACCEPTED : SceneTsaaRejectReason::INVALID_HISTORY;
        ASSERT_NO_FATAL_FAILURE(CheckBins(reason, false));
        const auto *pixels = Find<ViewportReadback>();
        ASSERT_TRUE(pixels);
        for (size_t i = 0; i < pixels->bytes.size(); ++i)
            if (i % 4 != 3)
                EXPECT_NEAR(pixels->bytes[i], 64, 1) << "channel=" << i;
    }
}

TEST_P(TsaaResolveAttachmentTest, MeterReadsAllCurrentContributionsBeforeTemporalSharpenAndExposure)
{
    SceneViewSettings    settings{.hdr = 1};
    std::vector<uint8_t> baseline;
    for (uint32_t frame = 0; frame < 5; ++frame) {
        auto packet = std::make_unique<FramePacket>();
        if (!sequence) {
            packet->commands = {CreateScene{{0, 1}, {}}, CreateViewport{{0, 1}, {.extent = extent}},
                                CreateView{{0, 1}, {.scene = {0, 1}, .output = {0, 1}}}};
            ASSERT_FALSE(RegisterScenePass(*packet, {63, 1}, TestShaderSources()));
            packet->featureCommands.push_back(RegisterSceneExtension{{1, 1}, {63, 1}, std::make_shared<MeterProbe>(true)});
            packet->featureCommands.push_back(RegisterSceneExtension{{2, 1}, {63, 1}, std::make_shared<MeterProbe>(false)});
        }
        settings.tsaa.mode       = frame == 0 || frame == 4 ? SceneTsaaMode::NONE : SceneTsaaMode::TSAA;
        settings.tsaa.statistics = true;
        settings.tsaa.sharpen    = frame >= 2 ? 1 : 0;
        settings.exposure        = frame >= 3 ? 1 : 0;
        packet->extensions       = {SceneViewInput(Name("aurora.scene"), {0, 1}, settings),
                                    {Name("test.tsaa.meter"), {}, {{0, 1}}, {}},
                                    {Name("test.tsaa.last-contributor"), {}, {{0, 1}}, {}}};
        ASSERT_NO_FATAL_FAILURE(Submit(std::move(packet)));
        const auto *meter = Statistics(Name("test.tsaa.meter"));
        ASSERT_TRUE(meter);
        EXPECT_EQ(meter->bins[64], 64u);
        EXPECT_EQ(meter->channelSums[0], 64u * 64);
        EXPECT_EQ(meter->channelSums[1], 64u * 64);
        EXPECT_EQ(meter->channelSums[2], 64u * 64);
        ASSERT_EQ(meter->values.size(), 4u);
        EXPECT_NE(meter->values[0].value, 0u);
        EXPECT_EQ(meter->values[1].value, meter->values[2].value);
        EXPECT_NE(meter->values[2].value, meter->values[3].value);
        EXPECT_EQ(Statistics(Name("scene.tsaa")) != nullptr, settings.tsaa.mode == SceneTsaaMode::TSAA);
        EXPECT_EQ(Find<FrameCompleted>()->imageStatistics.size(), settings.tsaa.mode == SceneTsaaMode::TSAA ? 2u : 1u);
        const auto *pixels = Find<ViewportReadback>();
        ASSERT_TRUE(pixels);
        if (!frame)
            baseline = pixels->bytes;
        else if (frame < 3)
            EXPECT_EQ(pixels->bytes, baseline);
        else
            EXPECT_GT(pixels->bytes[(4 * 8 + 4) * 4], baseline[(4 * 8 + 4) * 4]);
    }
}

TEST_P(TsaaResolveAttachmentTest, MeterCannotWriteColorDepthOrReactiveAndRejectedFramesRecover)
{
    auto              meter = std::make_shared<MeterProbe>(true);
    SceneViewSettings settings{.hdr = 1};
    settings.tsaa.mode       = SceneTsaaMode::TSAA;
    settings.tsaa.statistics = true;
    ASSERT_NO_FATAL_FAILURE(Submit(MeterFrame(settings, meter)));
    ASSERT_TRUE(Statistics(Name("test.tsaa.meter")));
    uint64_t phase = 0;
    for (const auto write : {MeterWrite::COLOR, MeterWrite::DEPTH, MeterWrite::REACTIVE}) {
        SCOPED_TRACE(static_cast<uint32_t>(write));
        ASSERT_NO_FATAL_FAILURE(Submit(MeterFrame(settings, meter, write), "Scene metering cannot write"));
        ASSERT_NO_FATAL_FAILURE(Submit(MeterFrame(settings, meter)));
        const auto *statistics = Statistics(Name("test.tsaa.meter"));
        ASSERT_TRUE(statistics);
        EXPECT_EQ(statistics->bins[64], 64u);
        const auto *temporal = Statistics(Name("scene.tsaa"));
        ASSERT_TRUE(temporal);
        const auto found = std::ranges::find(temporal->values, Name("phase"), &FrameStatisticValue::name);
        ASSERT_NE(found, temporal->values.end());
        EXPECT_EQ(found->value, ++phase);
    }
    EXPECT_EQ(meter->measurements.load(), 7u);
}

TEST_P(TsaaResolveAttachmentTest, ReactiveContributorsPreserveCoverageAndRejectDestructiveAttachmentOps)
{
    SceneViewSettings settings{.hdr = 1};
    settings.tsaa.mode = SceneTsaaMode::TSAA;
    const auto frame   = [&](ResponseWrite write, bool fullscreen, ResponseTarget target = ResponseTarget::REACTIVE) {
        auto packet = std::make_unique<FramePacket>();
        if (!sequence) {
            packet->commands = {CreateScene{{0, 1}, {}}, CreateViewport{{0, 1}, {.extent = extent}},
                                CreateView{{0, 1}, {.scene = {0, 1}, .output = {0, 1}}}};
            EXPECT_FALSE(RegisterScenePass(*packet, {63, 1}, TestShaderSources()));
            packet->featureCommands.push_back(RegisterSceneExtension{{1, 1}, {63, 1}, std::make_shared<ResponseProbe>(false)});
            packet->featureCommands.push_back(RegisterSceneExtension{{2, 1}, {63, 1}, std::make_shared<ResponseProbe>(true)});
        }
        packet->extensions = {SceneViewInput(Name("aurora.scene"), {0, 1}, settings),
                              {Name("test.tsaa.response.early"), {0, 1, static_cast<uint8_t>(ResponseTarget::REACTIVE)}, {{0, 1}}, {}},
                              {Name("test.tsaa.response.late"),
                               {static_cast<uint8_t>(write), static_cast<uint8_t>(fullscreen), static_cast<uint8_t>(target)},
                               {{0, 1}},
                               {}}};
        return packet;
    };
    const auto checkCoverage = [&] {
        const auto *statistics = Statistics(Name("test.tsaa.response.late"));
        ASSERT_TRUE(statistics);
        // Two 4x4 rectangles overlap by 2x2; both providers' exclusive coverage must survive.
        EXPECT_EQ(statistics->bins[255], 28u);
        EXPECT_EQ(statistics->bins[0], 36u);
        EXPECT_EQ(statistics->channelSums[0], 28u * 255);
    };
    ASSERT_NO_FATAL_FAILURE(Submit(frame(ResponseWrite::PRESERVE, true)));
    ASSERT_NO_FATAL_FAILURE(checkCoverage());
    for (const bool fullscreen : {false, true}) {
        for (const auto write : {ResponseWrite::CLEAR, ResponseWrite::DISCARD_LOAD, ResponseWrite::DISCARD_STORE}) {
            SCOPED_TRACE(testing::Message() << "fullscreen=" << fullscreen << " write=" << static_cast<uint32_t>(write));
            ASSERT_NO_FATAL_FAILURE(Submit(frame(write, fullscreen), "Scene extensions must load and preserve shared attachments"));
            ASSERT_NO_FATAL_FAILURE(Submit(frame(ResponseWrite::PRESERVE, fullscreen)));
            ASSERT_NO_FATAL_FAILURE(checkCoverage());
        }
        for (const auto target : {ResponseTarget::COLOR, ResponseTarget::DEPTH, ResponseTarget::REACTIVE}) {
            SCOPED_TRACE(testing::Message() << "fullscreen=" << fullscreen << " resolve_target=" << static_cast<uint32_t>(target));
            ASSERT_NO_FATAL_FAILURE(
                Submit(frame(ResponseWrite::RESOLVE, fullscreen, target), "Scene extensions must load and preserve shared attachments"));
            ASSERT_NO_FATAL_FAILURE(Submit(frame(ResponseWrite::PRESERVE, fullscreen)));
            ASSERT_NO_FATAL_FAILURE(checkCoverage());
        }
    }
    for (const auto write : {ResponseWrite::COPY, ResponseWrite::COMPUTE, ResponseWrite::CUSTOM}) {
        for (const auto target : {ResponseTarget::COLOR, ResponseTarget::DEPTH, ResponseTarget::REACTIVE}) {
            SCOPED_TRACE(testing::Message() << "write=" << static_cast<uint32_t>(write) << " target=" << static_cast<uint32_t>(target));
            ASSERT_NO_FATAL_FAILURE(Submit(frame(write, false, target), "Scene extensions must load and preserve shared attachments"));
            ASSERT_NO_FATAL_FAILURE(Submit(frame(ResponseWrite::PRESERVE, false)));
            ASSERT_NO_FATAL_FAILURE(checkCoverage());
        }
    }
}

TEST_P(TsaaResolveAttachmentTest, NonHdrNoneDoesNotInvokeMeterAndHdrToggleRestoresIt)
{
    auto              meter = std::make_shared<MeterProbe>(true);
    SceneViewSettings settings;
    settings.hdr       = 0;
    settings.tsaa.mode = SceneTsaaMode::NONE;
    for (uint32_t frame = 0; frame < 2; ++frame) {
        ASSERT_NO_FATAL_FAILURE(Submit(MeterFrame(settings, meter)));
        EXPECT_EQ(meter->measurements.load(), 0u);
        EXPECT_TRUE(Find<FrameCompleted>()->imageStatistics.empty());
    }
    settings.hdr = 1;
    ASSERT_NO_FATAL_FAILURE(Submit(MeterFrame(settings, meter)));
    EXPECT_EQ(meter->measurements.load(), 1u);
    const auto *statistics = Statistics(Name("test.tsaa.meter"));
    ASSERT_TRUE(statistics);
    EXPECT_EQ(statistics->bins[64], 64u);
    EXPECT_EQ(Statistics(Name("scene.tsaa")), nullptr);
    settings.hdr = 0;
    ASSERT_NO_FATAL_FAILURE(Submit(MeterFrame(settings, meter)));
    EXPECT_EQ(meter->measurements.load(), 1u);
    EXPECT_TRUE(Find<FrameCompleted>()->imageStatistics.empty());
}

INSTANTIATE_TEST_SUITE_P(Backends, TsaaResolveNativeTest, testing::Values(0u, 2u));
INSTANTIATE_TEST_SUITE_P(Backends, TsaaResolveAttachmentTest, testing::Values(0u, 1u, 2u));
