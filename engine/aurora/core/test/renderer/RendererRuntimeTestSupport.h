#pragma once

#include "SceneAssetFixtures.h"
#include "ShaderSourcesFixture.h"

#include <aurora/rdg/FrameBindings.h>
//
// Created on 2026/10/17.
//

#include "DepthSamplingFixture.h"
#include "FrameFeatureTestSupport.h"
#include "HostSceneFixture.h"
#include "OpaquePass.h"
#include "SceneBridgeFixture.h"
#include "frame/ViewportMapping.h"
#include "graph/FrameFeatureRegistry.h"
#include <D3D12Device.h>
#include <VulkanDevice.h>
#include <VulkanInstance.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/adaptor/renderer/UiRenderFeature.h>
#include <aurora/pipeline/SceneHighlight.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/pipeline/TextureToScreenFeature.h>
#include <aurora/renderer/ISceneGeometryResolver.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Instance.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderTechnique.h>
#include <chrono>
#include <cmath>
#include <core/math/MathUtil.h>
#include <core/shapes/TriangleMesh.h>
#include <cstdlib>
#include <cstring>
#include <d3d12sdklayers.h>
#include <editor/render/UiSnapshotProducer.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <ui/UIPaintContext.h>
#include <windows.h>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;
using namespace std::chrono_literals;

namespace sky::aurora::test {
    struct TestEntity {
        RenderResourceBinding                     mesh;
        RenderResourceBinding                     material;
        Matrix4                                   world         = RenderIdentityMatrix();
        RenderVisibilityDesc                      visibility    = {};
        bool                                      castShadow    = false;
        bool                                      receiveShadow = false;
        std::shared_ptr<const RenderSkinningData> skinning;
        std::optional<RenderLightDesc>            light;

        RenderMeshDesc MeshDesc() const
        {
            return RenderMeshDesc{mesh, material, 0, castShadow, receiveShadow};
        }

        CreateRenderEntity Create(RenderEntityRef id) const
        {
            std::optional<RenderMeshDesc> meshComponent;
            if (mesh.resource.product || material.resource.product || castShadow || receiveShadow)
                meshComponent = MeshDesc();
            return CreateRenderEntity{id, world, visibility, meshComponent, skinning, light};
        }
    };

    class ExplicitPassFeature final : public IFrameGraphFeature {
    public:
        ExplicitPassFeature(RenderTechniqueData compute, RenderTechniqueData fullscreen)
            : compute(std::move(compute)), fullscreen(std::move(fullscreen))
        {
        }
        Name GetName() const override
        {
            return Name("explicit.passes");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &payload) override
        {
            if (payload.outputs.size() != 1)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Expected one output"};
            const auto output = context.GetOutput(payload.outputs.front());
            if (!output)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing output"};
            const auto cs = context.CreateShader(compute);
            if (const auto *error = std::get_if<FrameError>(&cs))
                return *error;
            const auto raster = context.CreateShader(fullscreen);
            if (const auto *error = std::get_if<FrameError>(&raster))
                return *error;
            Image::Descriptor desc;
            desc.extent      = {output->output.extent.width, output->output.extent.height, 1};
            desc.format      = PixelFormat::RGBA8_UNORM;
            desc.usage       = ImageUsageFlagBit::STORAGE | ImageUsageFlagBit::SAMPLED;
            const auto image = context.CreateImage(desc);
            if (const auto *error = std::get_if<FrameError>(&image))
                return *error;
            const auto       target = std::get<GraphImageHandle>(image);
            FrameComputePass dispatch;
            dispatch.shader   = std::get<ShaderPtr>(cs);
            dispatch.dispatch = CmdDispatch{desc.extent.width, desc.extent.height, 1};
            ComputeBindingDraft dispatchBindings;
            dispatchBindings.images.push_back({1, 0, target, {}, FrameAccessMode::WRITE});
            const auto boundCompute = SetComputeBindings(dispatch, std::move(dispatchBindings));
            if (const auto *error = std::get_if<FrameError>(&boundCompute))
                return *error;
            const auto executed = context.Compute(std::move(dispatch));
            if (std::holds_alternative<FrameError>(executed))
                return executed;
            const auto sampler = context.CreateSampler({});
            if (const auto *error = std::get_if<FrameError>(&sampler))
                return *error;
            RasterDraw draw;
            draw.shader              = std::get<ShaderPtr>(raster);
            draw.command.vertexCount = 3;
            draw.scissor.extent      = output->output.extent;
            RasterBindingDraft bindings;
            bindings.images.push_back({1, 0, target});
            bindings.samplers.push_back({1, 1, std::get<SamplerPtr>(sampler)});
            const auto boundRaster = SetRasterBindings(draw, std::move(bindings));
            if (const auto *error = std::get_if<FrameError>(&boundRaster))
                return *error;
            FrameRasterPass pass;
            pass.color = output->color;
            pass.draws.push_back(std::move(draw));
            const auto rendered = context.Fullscreen(std::move(pass));
            if (std::holds_alternative<FrameError>(rendered))
                return rendered;
            return context.Export(output->color);
        }

    private:
        RenderTechniqueData compute, fullscreen;
    };

    inline std::shared_ptr<IFrameGraphFeature> ExplicitPasses(API backend, bool missingBatch, bool fullscreenBatch = false)
    {
        struct CompilerScope {
            ShaderCompilerSlang compiler;
            IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
            CompilerScope()
            {
                ShaderCompilerFactory::Get().Register(&compiler);
            }
            ~CompilerScope()
            {
                ShaderCompilerFactory::Get().Register(previous);
            }
        } scope;
        ShaderFileSystem  files;
        const std::string batch = R"(
            struct Batch { [AuroraField("color")] float4 color; };
            [AuroraResource(2,0,"fixture/Batch")] [[vk::binding(0,2)]] ConstantBuffer<Batch> batch : register(b0, space2);
        )";
        files.AddVirtualFile("custom/Compute.slang", std::string(HostShaderAttributes) + R"(
            [AuroraResource(1,0,"fixture/Compute")] [[vk::binding(0,1)]] RWTexture2D<float4> image : register(u0, space1);
        )" + (missingBatch ? batch : "") + "[numthreads(1, 1, 1)] void FillTarget(uint3 id : SV_DispatchThreadID) { image[id.xy] = " +
                                                         (missingBatch ? "batch.color" : "float4(0, 0, 1, 1)") + "; }");
        files.AddVirtualFile("custom/Fullscreen.slang", std::string(HostShaderAttributes) + (fullscreenBatch ? batch : "") + R"(
            [AuroraResource(1,0,"fixture/Fullscreen")] [[vk::binding(0,1)]] Texture2D<float4> image : register(t0, space1);
            [AuroraResource(1,1,"fixture/Fullscreen")] [[vk::binding(1,1)]] SamplerState linearSampler : register(s1, space1);
            struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
            Vertex DrawQuad(uint id : SV_VertexID) {
                float2 p = float2((id << 1) & 2, id & 2);
                Vertex v; v.position = float4(p * 2 - 1, 0, 1); v.uv = p; return v;
            }
            float4 SampleTarget(Vertex v) : SV_Target { return image.Sample(linearSampler, v.uv)
        )" + (fullscreenBatch ? " * batch.color; }" : "; }"));
        files.AddVirtualFile("custom/Compute.slang.json", R"({"entries":["FillTarget"],"variants":[]})");
        files.AddVirtualFile("custom/Fullscreen.slang.json", R"({"entries":["DrawQuad","SampleTarget"],"variants":[]})");
        ShaderTechnique cs;
        cs.compute         = {"custom/Compute.slang", "FillTarget"};
        const auto compute = CompileShaderTechnique(files, backend, cs);
        const auto raster =
            CompileShaderTechnique(files, backend, {{"custom/Fullscreen.slang", "DrawQuad"}, {"custom/Fullscreen.slang", "SampleTarget"}});
        EXPECT_TRUE(std::holds_alternative<RenderTechniqueData>(compute)) << std::get<RendererError>(compute).message;
        EXPECT_TRUE(std::holds_alternative<RenderTechniqueData>(raster)) << std::get<RendererError>(raster).message;
        if (!std::holds_alternative<RenderTechniqueData>(compute) || !std::holds_alternative<RenderTechniqueData>(raster))
            return {};
        return std::make_shared<ExplicitPassFeature>(std::get<RenderTechniqueData>(compute), std::get<RenderTechniqueData>(raster));
    }

    class HeaderColorFeature final : public IFrameGraphFeature {
    public:
        HeaderColorFeature(RenderTechniqueData code, bool shortRange) : code(std::move(code)), shortRange(shortRange)
        {
        }
        Name GetName() const override
        {
            return Name("header.color");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &payload) override
        {
            if (payload.outputs.size() != 1 || payload.bytes.size() != sizeof(shared::OpaquePassParams))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid color pass payload"};
            const auto output = context.GetOutput(payload.outputs.front());
            if (!output)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing color pass output"};
            if (!shader) {
                auto created = context.CreateShader(code);
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                shader = std::get<ShaderPtr>(created);
            }
            const auto &layout = shared::GetOpaquePassParamsLayout();
            auto        written =
                context.WriteUniform(layout.set, layout.binding, std::as_bytes(std::span{payload.bytes}), ShaderResourceType::UNIFORM_BUFFER_DYNAMIC);
            if (const auto *error = std::get_if<FrameError>(&written))
                return *error;
            RasterDraw draw;
            draw.shader              = shader;
            draw.command.vertexCount = 3;
            draw.scissor.extent      = output->output.extent;
            RasterBindingDraft bindings;
            bindings.uniforms.push_back(std::get<RasterUniformBinding>(written));
            if (shortRange)
                bindings.uniforms.front().range.size -= 4;
            const auto bound = SetRasterBindings(draw, std::move(bindings));
            if (const auto *error = std::get_if<FrameError>(&bound))
                return *error;
            FrameRasterPass pass;
            pass.color = output->color;
            pass.draws.push_back(std::move(draw));
            const auto rendered = context.Fullscreen(std::move(pass));
            if (std::holds_alternative<FrameError>(rendered))
                return rendered;
            return context.Export(output->color);
        }
        void OnRetired() override
        {
            shader = {};
        }

    private:
        RenderTechniqueData code;
        bool                shortRange;
        ShaderPtr           shader;
    };

    inline std::shared_ptr<IFrameGraphFeature> HeaderColor(RendererInfo info, bool shortRange = false)
    {
        auto code = CompileHostRaster(info, R"(
            #include <aurora/pipeline/OpaquePass.slangh>
            float4 VSMain(uint id : SV_VertexID) : SV_Position {
                float2 p = float2((id << 1) & 2, id & 2);
                return float4(p * 2 - 1, 0, 1);
            }
            float4 FSMain() : SV_Target { return gOpaquePass.cameraPosition; }
        )");
        for (auto &resource : code.reflection.resources) {
            code.bindingPolicies.push_back({resource.set, resource.binding, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC});
            resource.type = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
        }
        return std::make_shared<HeaderColorFeature>(std::move(code), shortRange);
    }

    inline FrameExtensionPayload HeaderColorPayload(ViewportId output, Vector4 color)
    {
        FrameExtensionPayload payload;
        payload.feature = Name("header.color");
        payload.outputs = {output};
        const shared::OpaquePassParams params{RenderIdentityMatrix(), color};
        payload.bytes.resize(sizeof(params));
        std::memcpy(payload.bytes.data(), &params, sizeof(params));
        return payload;
    }

    inline std::shared_ptr<IFrameGraphFeature> SampledColor(RendererInfo info)
    {
        return CreateTextureToScreenFeature(Name("sampled.color"), CompileHostRaster(info, R"(
            #include <aurora/pipeline/TextureToScreenPass.slangh>
            struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
            Vertex VSMain(uint id : SV_VertexID) {
                float2 p = float2((id << 1) & 2, id & 2);
                Vertex result;
                result.position = float4(p * 2 - 1, 0, 1);
                result.uv = p;
                return result;
            }
            float4 FSMain(Vertex vertex) : SV_Target {
                return gSourceTexture.Sample(gSourceSampler, vertex.uv) * gTextureToScreen.Misc;
            }
        )"));
    }
    struct EncodeFault {
        explicit EncodeFault(Device &device, bool fatal = false) : owner(&device), fatal(fatal)
        {
            active = this;
            if (device.GetAPI() == API::VULKAN) {
                vk                     = &const_cast<VulkanDeviceFunctions &>(static_cast<VulkanDevice &>(device).GetDeviceFn());
                savedVk                = vk->vkEndCommandBuffer;
                vk->vkEndCommandBuffer = [](VkCommandBuffer command) -> VkResult {
                    return !active->triggered.exchange(true) ? (active->fatal ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY)
                                                             : active->savedVk(command);
                };
            } else {
                dx            = &const_cast<D3D12Functions &>(static_cast<D3D12Device &>(device).GetFunctions());
                savedDx       = dx->closeList;
                dx->closeList = [](ID3D12GraphicsCommandList *command) -> HRESULT {
                    return !active->triggered.exchange(true) ? (active->fatal ? DXGI_ERROR_DEVICE_REMOVED : E_OUTOFMEMORY) : active->savedDx(command);
                };
            }
        }
        ~EncodeFault()
        {
            if (Instance::Get()->GetDevice() == owner) {
                if (vk)
                    vk->vkEndCommandBuffer = savedVk;
                if (dx)
                    dx->closeList = savedDx;
            }
            active = nullptr;
        }
        static inline EncodeFault *active = nullptr;
        Device                    *owner;
        bool                       fatal;
        std::atomic_bool           triggered            = false;
        VulkanDeviceFunctions     *vk                   = nullptr;
        PFN_vkEndCommandBuffer     savedVk              = nullptr;
        D3D12Functions            *dx                   = nullptr;
        HRESULT (*savedDx)(ID3D12GraphicsCommandList *) = nullptr;
    };
    struct SubmitFault {
        explicit SubmitFault(VulkanDevice &device)
            : functions(const_cast<VulkanDeviceFunctions &>(device.GetDeviceFn())), saved(functions.vkQueueSubmit2)
        {
            active                   = this;
            functions.vkQueueSubmit2 = [](VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence) -> VkResult {
                return !active->triggered.exchange(true) ? VK_ERROR_OUT_OF_HOST_MEMORY : active->saved(queue, count, submits, fence);
            };
        }
        ~SubmitFault()
        {
            functions.vkQueueSubmit2 = saved;
            active                   = nullptr;
        }
        static inline SubmitFault *active = nullptr;
        VulkanDeviceFunctions     &functions;
        PFN_vkQueueSubmit2         saved;
        std::atomic_bool           triggered = false;
    };

    enum class LifecycleFault : uint8_t { NONE, BUILD, COMPILE, ENCODE };
    class LifecycleFaultFeature final : public IFrameGraphFeature {
    public:
        Name GetName() const override
        {
            return Name("test.lifecycle.fault");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &) override
        {
            switch (fault.load()) {
            case LifecycleFault::BUILD: return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Injected post-TSAA build failure"};
            case LifecycleFault::COMPILE: {
                Image::Descriptor desc;
                desc.extent      = {1, 1, 1};
                desc.format      = PixelFormat::RGBA8_UNORM;
                desc.usage       = ImageUsageFlagBit::RENDER_TARGET;
                const auto image = context.CreateImage(desc);
                if (const auto *error = std::get_if<FrameError>(&image))
                    return *error;
                // Exporting unwritten contents passes declaration but must fail backend Compile.
                return context.Export(std::get<GraphImageHandle>(image));
            }
            case LifecycleFault::ENCODE: {
                class FailedEncoder final : public FrameCustomPassEncoder {
                    FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
                    {
                        return FrameError{FrameErrorCode::ENCODE_FAILED, "Injected post-TSAA encoding failure"};
                    }
                };
                FrameCustomPass pass;
                pass.name       = "test.lifecycle.encode.failure";
                pass.encoder    = std::make_shared<FailedEncoder>();
                pass.sideEffect = true;
                return context.Custom(std::move(pass));
            }
            default: return FrameOperationComplete{};
            }
        }
        void OnFrameSubmitted(uint64_t sequence) override
        {
            submitted = sequence;
        }
        void OnFrameDiscarded(uint64_t sequence) override
        {
            ++discardCount;
            discarded = sequence;
        }
        void OnRetired() override
        {
            ++retired;
        }
        std::atomic<LifecycleFault> fault     = LifecycleFault::NONE;
        std::atomic_uint64_t        submitted = 0, discarded = 0;
        std::atomic_uint32_t        discardCount = 0, retired = 0;
    };

    struct IndeterminateFault {
        explicit IndeterminateFault(Device &device) : owner(&device)
        {
            active = this;
            if (device.GetAPI() == API::VULKAN) {
                vk                 = &const_cast<VulkanDeviceFunctions &>(static_cast<VulkanDevice &>(device).GetDeviceFn());
                savedVk            = vk->vkQueueSubmit2;
                vk->vkQueueSubmit2 = [](VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence) -> VkResult {
                    return !active->triggered.exchange(true) ? VK_ERROR_UNKNOWN : active->savedVk(queue, count, submits, fence);
                };
            } else {
                dx         = &const_cast<D3D12Functions &>(static_cast<D3D12Device &>(device).GetFunctions());
                savedDx    = dx->signal;
                dx->signal = [](ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value) -> HRESULT {
                    return !active->triggered.exchange(true) ? E_FAIL : active->savedDx(queue, fence, value);
                };
            }
        }
        ~IndeterminateFault()
        {
            if (Instance::Get()->GetDevice() == owner) {
                if (vk)
                    vk->vkQueueSubmit2 = savedVk;
                if (dx)
                    dx->signal = savedDx;
            }
            active = nullptr;
        }
        static inline IndeterminateFault *active = nullptr;
        Device                           *owner;
        std::atomic_bool                  triggered                     = false;
        VulkanDeviceFunctions            *vk                            = nullptr;
        PFN_vkQueueSubmit2                savedVk                       = nullptr;
        D3D12Functions                   *dx                            = nullptr;
        HRESULT (*savedDx)(ID3D12CommandQueue *, ID3D12Fence *, UINT64) = nullptr;
    };

    struct ScopeExit {
        std::function<void()> action;
        ~ScopeExit()
        {
            action();
        }
    };

    inline RenderResourcePayload TsaaMotionMaterial(RendererInfo info, const RenderMeshData &mesh, bool skinned, Vector4 tint = {1, 1, 1, 1})
    {
        auto              material      = HostMaterial(info);
        const std::string prefix        = skinned ? "#define SKINNED 1\n" : "";
        auto              opaque        = CompileHostRaster(info, prefix + "#include <aurora/materials/Unlit.slang>\n");
        opaque.depth                    = {true, true, CompareOp::LESS_OR_EQUAL};
        material.material               = TestSceneMaterial(std::move(opaque), tint);
        auto motion                     = material.material->techniques.front();
        motion.tag                      = Name("motion");
        motion.program                  = CompileHostRaster(info, prefix + "#include <aurora/materials/Motion.slang>\n");
        motion.program.parameterAliases = material.material->techniques.front().program.parameterAliases;
        motion.program.depth            = {true, false, CompareOp::EQUAL};
        material.material->techniques.push_back(std::move(motion));
        if (skinned)
            for (auto &technique : material.material->techniques)
                technique.variants.push_back(
                    {.program = technique.program, .skinned = true, .vertexMask = RenderVertexMask(mesh.streams, mesh.attributes).mask});
        return material;
    }

    inline RenderResourcePayload TsaaSkinnedMesh(RendererInfo info)
    {
        auto mesh = HostMesh(info);
        struct Vertex {
            float   position[3];
            uint8_t joints[4];
            float   weights[4];
        };
        const Vertex   vertices[] = {{{-.5f, -.5f, 0}, {0, 0, 0, 0}, {1, 0, 0, 0}},
                                     {{-.5f, .5f, 0}, {0, 0, 0, 0}, {1, 0, 0, 0}},
                                     {{.5f, -.5f, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}},
                                     {{.5f, .5f, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}}};
        const uint16_t indices[]{0, 1, 2, 2, 1, 3};
        mesh.bytes.resize(sizeof(vertices) + sizeof(indices));
        std::memcpy(mesh.bytes.data(), vertices, sizeof(vertices));
        std::memcpy(mesh.bytes.data() + sizeof(vertices), indices, sizeof(indices));
        mesh.metadata.bounds = AABB{{-.5f, -.5f, 0}, {.5f, .5f, 0}};
        mesh.mesh            = RenderMeshData{
                       {{0, sizeof(vertices), sizeof(Vertex)}},
                       {{0, 0, 0, Format::F_RGB32, "POSITION", 0}, {1, 0, 12, Format::U_RGBA8, "JOINTS", 0}, {2, 0, 16, Format::F_RGBA32, "WEIGHTS", 0}},
                       {{sizeof(vertices), sizeof(indices), sky::aurora::IndexType::U16, {6}}}};
        return mesh;
    }

    class MappedSceneFeature final : public IFrameGraphFeature {
        class Context final : public FrameGraphBuildContext {
        public:
            Context(FrameGraphBuildContext &source, SurfaceTransform transform, API backend) : source(source), transform(transform), backend(backend)
            {
            }
            const FrameBuildInputs &GetInputs() const override
            {
                return source.GetInputs();
            }
            std::optional<FrameRenderTarget> GetOutput(ViewportId id) const override
            {
                auto target = source.GetOutput(id);
                if (target) {
                    target->transform     = transform;
                    target->logicalToClip = ViewportMapping{target->output.extent, transform}.ClipTransform();
                    if (backend == API::DX12) {
                        target->logicalToClip.v[1] *= -1;
                        target->logicalToClip.v[5] *= -1;
                    }
                }
                return target;
            }
            std::optional<GraphImageHandle> ResolveViewOutput(ViewOutputRef value) const override
            {
                return source.ResolveViewOutput(value);
            }
            std::optional<GraphImageHandle> ResolveImage(const RenderResourceKey &value) const override
            {
                return source.ResolveImage(value);
            }
            std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &value) override
            {
                return source.CreateShader(value);
            }
            std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &value) override
            {
                return source.CreateSampler(value);
            }
            std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte> value, BufferUsageFlags usage, uint64_t alignment = 0) override
            {
                return source.Upload(value, usage, alignment);
            }
            std::variant<FrameError, RasterUniformBinding>
            WriteUniform(uint32_t set, uint32_t binding, std::span<const std::byte> value, ShaderResourceType type) override
            {
                return source.WriteUniform(set, binding, value, type);
            }
            std::variant<FrameError, std::vector<ResolvedRasterDraw>>
            ResolveDraws(Name tag, Rect2D scissor, PreparedDrawList list, const ShaderVariant *pipeline) override
            {
                return source.ResolveDraws(tag, scissor, list, pipeline);
            }
            std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &value) override
            {
                return source.CreateBuffer(value);
            }
            std::variant<FrameError, GraphImageHandle> CreateImage(const Image::Descriptor &value) override
            {
                return source.CreateImage(value);
            }
            FrameOperationResult Copy(BufferCopyPass value) override
            {
                return source.Copy(std::move(value));
            }
            FrameOperationResult Copy(BufferImageCopyPass value) override
            {
                return source.Copy(std::move(value));
            }
            FrameOperationResult Raster(FrameRasterPass value) override
            {
                return source.Raster(std::move(value));
            }
            FrameOperationResult Compute(FrameComputePass value) override
            {
                return source.Compute(std::move(value));
            }
            FrameOperationResult Custom(FrameCustomPass value) override
            {
                return source.Custom(std::move(value));
            }
            FrameOperationResult ClearImage(ClearImagePass value) override
            {
                return source.ClearImage(std::move(value));
            }
            FrameOperationResult Export(GraphBufferExport value) override
            {
                return source.Export(value);
            }
            FrameOperationResult Export(GraphImageHandle value) override
            {
                return source.Export(value);
            }
            std::variant<FrameError, GraphBufferHandle>
            ImportBuffer(BufferPtr buffer, CopyBufferState initial, CopyBufferState final, bool initialized) override
            {
                return source.ImportBuffer(std::move(buffer), initial, final, initialized);
            }
            std::variant<FrameError, FramePersistentImage> CreatePersistentImage(const Image::Descriptor &value) override
            {
                return source.CreatePersistentImage(value);
            }
            std::variant<FrameError, FrameImportedImage> ImportPersistentImage(const FramePersistentImage &value,
                                                                               ImageLayout finalLayout = ImageLayout::SHADER_READ_ONLY) override
            {
                return source.ImportPersistentImage(value, finalLayout);
            }
            FrameOperationResult CollectImageStatistics(FrameImageStatisticsRequest request) override
            {
                return source.CollectImageStatistics(std::move(request));
            }

        private:
            FrameGraphBuildContext &source;
            SurfaceTransform        transform;
            API                     backend;
        };

    public:
        MappedSceneFeature(std::shared_ptr<IFrameGraphFeature> source, API backend) : source(std::move(source)), backend(backend)
        {
        }
        Name GetName() const override
        {
            return source->GetName();
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
        {
            return source->Validate(payload);
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            return source->Prepare(context);
        }
        FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
        {
            Context mapped(context, transform, backend);
            return source->BuildView(mapped, view);
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &payload) override
        {
            Context mapped(context, transform, backend);
            return source->BuildFrame(mapped, payload);
        }
        void OnFrameSubmitted(uint64_t sequence) override
        {
            source->OnFrameSubmitted(sequence);
        }
        void OnFrameDiscarded(uint64_t sequence) override
        {
            source->OnFrameDiscarded(sequence);
        }
        void OnViewDestroyed(ViewId view) override
        {
            source->OnViewDestroyed(view);
        }
        void OnSceneDestroyed(SceneId scene) override
        {
            source->OnSceneDestroyed(scene);
        }
        void OnEnabledChanged(bool enabled) override
        {
            source->OnEnabledChanged(enabled);
        }
        void OnRetired() override
        {
            source->OnRetired();
        }
        bool SupportsSceneExtensions() const override
        {
            return source->SupportsSceneExtensions();
        }
        SurfaceTransform transform = SurfaceTransform::IDENTITY;

    private:
        std::shared_ptr<IFrameGraphFeature> source;
        API                                 backend;
    };

    class NativeTsaaMeasureFeature final : public IFrameGraphFeature {
    public:
        struct RasterCounts {
            uint64_t commands = 0, instances = 0;
        };
        struct Observation {
            uint64_t     sequence      = 0;
            size_t       preparedDraws = 0;
            Extent2D     extent;
            BufferPtr    capture;
            RasterCounts opaque, motion;
        };

    private:
        static FrameBuildInputs ConsumerInputs(const FrameBuildInputs &source, Name feature)
        {
            // CPU preparation has consumed the original flag; only the scene consumer's immutable copy is normalized.
            auto inputs = source;
            auto frame  = std::make_shared<PreparedFrame>(*source.prepared);
            for (auto &payload : frame->extensions)
                if (payload.feature == feature)
                    payload.conservativeRasterVisibility = true;
            inputs.prepared = std::move(frame);
            return inputs;
        }
        class PrepareContext final : public FrameFeaturePrepareContext {
        public:
            PrepareContext(FrameFeaturePrepareContext &source, Name feature) : source(source), inputs(ConsumerInputs(source.GetInputs(), feature))
            {
            }
            RendererInfo GetRendererInfo() const override
            {
                return source.GetRendererInfo();
            }
            const FrameBuildInputs &GetInputs() const override
            {
                return inputs;
            }
            std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &value) override
            {
                return source.CreateShader(value);
            }
            std::variant<FrameError, BufferPtr> CreatePersistentBuffer(const Buffer::Descriptor &value) override
            {
                return source.CreatePersistentBuffer(value);
            }

        private:
            FrameFeaturePrepareContext &source;
            FrameBuildInputs            inputs;
        };
        class Context final : public FrameGraphBuildContext {
        public:
            Context(FrameGraphBuildContext &source, Device &device, Observation &observation, bool captureEnabled, Name feature)
                : source(source)
                , device(device)
                , observation(observation)
                , captureEnabled(captureEnabled)
                , inputs(ConsumerInputs(source.GetInputs(), feature))
            {
            }
            const FrameBuildInputs &GetInputs() const override
            {
                return inputs;
            }
            std::optional<FrameRenderTarget> GetOutput(ViewportId id) const override
            {
                return source.GetOutput(id);
            }
            std::optional<GraphImageHandle> ResolveViewOutput(ViewOutputRef value) const override
            {
                return source.ResolveViewOutput(value);
            }
            std::optional<GraphImageHandle> ResolveImage(const RenderResourceKey &value) const override
            {
                return source.ResolveImage(value);
            }
            std::variant<FrameError, ShaderPtr> CreateShader(const RenderTechniqueData &value) override
            {
                return source.CreateShader(value);
            }
            std::variant<FrameError, SamplerPtr> CreateSampler(const Sampler::Descriptor &value) override
            {
                return source.CreateSampler(value);
            }
            std::variant<FrameError, RasterBufferRange> Upload(std::span<const std::byte> value, BufferUsageFlags usage, uint64_t alignment = 0) override
            {
                return source.Upload(value, usage, alignment);
            }
            std::variant<FrameError, RasterUniformBinding>
            WriteUniform(uint32_t set, uint32_t binding, std::span<const std::byte> value, ShaderResourceType type) override
            {
                return source.WriteUniform(set, binding, value, type);
            }
            std::variant<FrameError, std::vector<ResolvedRasterDraw>>
            ResolveDraws(Name tag, Rect2D scissor, PreparedDrawList list, const ShaderVariant *pipeline) override
            {
                return source.ResolveDraws(tag, scissor, list, pipeline);
            }
            std::variant<FrameError, GraphBufferHandle> CreateBuffer(const Buffer::Descriptor &value) override
            {
                return source.CreateBuffer(value);
            }
            std::variant<FrameError, GraphImageHandle> CreateImage(const Image::Descriptor &value) override
            {
                return source.CreateImage(value);
            }
            FrameOperationResult Copy(BufferCopyPass value) override
            {
                return source.Copy(std::move(value));
            }
            FrameOperationResult Copy(BufferImageCopyPass value) override
            {
                return source.Copy(std::move(value));
            }
            FrameOperationResult Raster(FrameRasterPass value) override
            {
                if (captureEnabled && value.profileLabel == "scene.tonemap") {
                    const auto extent   = observation.extent;
                    auto      &capture  = observation.capture;
                    auto       mirror   = value;
                    auto       rendered = source.Raster(std::move(value));
                    if (std::holds_alternative<FrameError>(rendered))
                        return rendered;
                    Image::Descriptor image;
                    image.format = PixelFormat::RGBA8_UNORM;
                    image.extent = {extent.width, extent.height, 1};
                    image.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::TRANSFER_SRC;
                    auto created = source.CreateImage(image);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    mirror.color        = std::get<GraphImageHandle>(created);
                    mirror.profileLabel = "test.tsaa.native.output.capture";
                    rendered            = source.Raster(std::move(mirror));
                    if (std::holds_alternative<FrameError>(rendered))
                        return rendered;
                    Buffer::Descriptor buffer;
                    buffer.size   = uint64_t(extent.width) * extent.height * 4;
                    buffer.usage  = BufferUsageFlagBit::TRANSFER_DST;
                    buffer.memory = device.GetAPI() == API::DX12 ? MemoryType::GPU_TO_CPU : MemoryType::CPU_ONLY;
                    capture       = BufferPtr(device.CreateBuffer(buffer));
                    if (!capture)
                        return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Native comparison capture allocation failed"};
                    auto imported = source.ImportBuffer(capture, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false);
                    if (const auto *error = std::get_if<FrameError>(&imported))
                        return *error;
                    BufferImageCopyPass copy;
                    copy.buffer             = std::get<GraphBufferHandle>(imported);
                    copy.image              = std::get<GraphImageHandle>(created);
                    copy.direction          = ImageCopyDirection::IMAGE_TO_BUFFER;
                    copy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
                    copy.region.imageExtent = {extent.width, extent.height, 1};
                    copy.sideEffect         = true;
                    return source.Copy(copy);
                }
                RasterCounts *counts = value.profileLabel == "scene.opaque"        ? &observation.opaque
                                       : value.profileLabel == "scene.tsaa.motion" ? &observation.motion
                                                                                   : nullptr;
                RasterCounts  next;
                if (counts)
                    for (const auto &draw : value.draws) {
                        if (draw.indirect)
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Native XY benchmark requires direct raster commands"};
                        const auto instances = draw.indexed ? draw.indexed->command.instanceCount : draw.command.instanceCount;
                        const auto vertices  = draw.indexed ? draw.indexed->command.indexCount : draw.command.vertexCount;
                        if (!instances || !vertices)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Native XY benchmark received an empty raster command"};
                        ++next.commands;
                        next.instances += instances;
                    }
                auto result = source.Raster(std::move(value));
                if (counts && !std::holds_alternative<FrameError>(result)) {
                    counts->commands += next.commands;
                    counts->instances += next.instances;
                }
                return result;
            }
            FrameOperationResult Compute(FrameComputePass value) override
            {
                return source.Compute(std::move(value));
            }
            FrameOperationResult Custom(FrameCustomPass value) override
            {
                return source.Custom(std::move(value));
            }
            FrameOperationResult ClearImage(ClearImagePass value) override
            {
                return source.ClearImage(std::move(value));
            }
            FrameOperationResult Export(GraphBufferExport value) override
            {
                return source.Export(value);
            }
            FrameOperationResult Export(GraphImageHandle value) override
            {
                return source.Export(value);
            }
            std::variant<FrameError, GraphBufferHandle>
            ImportBuffer(BufferPtr buffer, CopyBufferState initial, CopyBufferState final, bool initialized) override
            {
                return source.ImportBuffer(std::move(buffer), initial, final, initialized);
            }
            std::variant<FrameError, FramePersistentImage> CreatePersistentImage(const Image::Descriptor &value) override
            {
                return source.CreatePersistentImage(value);
            }
            std::variant<FrameError, FrameImportedImage> ImportPersistentImage(const FramePersistentImage &value,
                                                                               ImageLayout finalLayout = ImageLayout::SHADER_READ_ONLY) override
            {
                return source.ImportPersistentImage(value, finalLayout);
            }
            FrameOperationResult CollectImageStatistics(FrameImageStatisticsRequest request) override
            {
                return source.CollectImageStatistics(std::move(request));
            }

            std::variant<FrameError, FrameBindingGroupUse>
            MaterializeParameters(ShaderPtr shader, uint32_t set, const ShaderParameterTransactionState &state, RasterBindingDraft resources) override
            {
                return source.MaterializeParameters(std::move(shader), set, state, std::move(resources));
            }
            std::variant<FrameError, FrameBindingGroupUse>
            InternBindingGroup(ShaderPtr shader, uint32_t set, RasterBindingDraft resources) override
            {
                return source.InternBindingGroup(std::move(shader), set, std::move(resources));
            }

        private:
            FrameGraphBuildContext &source;
            Device                 &device;
            Observation            &observation;
            bool                    captureEnabled;
            FrameBuildInputs        inputs;
        };

    public:
        NativeTsaaMeasureFeature(std::shared_ptr<IFrameGraphFeature> source, Device &device) : source(std::move(source)), device(device)
        {
        }
        Name GetName() const override
        {
            return source->GetName();
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
        {
            // This fixture alone varies preparation coverage while retaining the production TSAA settings checks.
            auto checked                         = payload;
            checked.conservativeRasterVisibility = true;
            return source->Validate(checked);
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            PrepareContext consumer(context, source->GetName());
            return source->Prepare(consumer);
        }
        FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
        {
            const auto target = context.GetOutput(view.view.output);
            if (!target)
                return FrameError{FrameErrorCode::INVALID_STATE, "Native benchmark requires an acquired output"};
            Observation next{context.GetInputs().prepared->packetSequence, view.draws.size(), target->output.extent};
            Context     measured(context, device, next, capture.load(), source->GetName());
            const auto  result = source->BuildView(measured, view);
            if (std::holds_alternative<FrameError>(result))
                return result;
            std::lock_guard lock(mutex);
            observation = std::move(next);
            return result;
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &payload) override
        {
            Observation frame;
            Context     consumer(context, device, frame, false, source->GetName());
            auto        checked                  = payload;
            checked.conservativeRasterVisibility = true;
            return source->BuildFrame(consumer, checked);
        }
        void OnFrameSubmitted(uint64_t sequence) override
        {
            source->OnFrameSubmitted(sequence);
        }
        void OnFrameDiscarded(uint64_t sequence) override
        {
            source->OnFrameDiscarded(sequence);
        }
        void OnViewDestroyed(ViewId view) override
        {
            source->OnViewDestroyed(view);
        }
        void OnSceneDestroyed(SceneId scene) override
        {
            source->OnSceneDestroyed(scene);
        }
        void OnEnabledChanged(bool enabled) override
        {
            source->OnEnabledChanged(enabled);
        }
        void OnRetired() override
        {
            source->OnRetired();
            std::lock_guard lock(mutex);
            observation = {};
        }
        bool SupportsSceneExtensions() const override
        {
            return source->SupportsSceneExtensions();
        }
        Observation Read() const
        {
            std::lock_guard lock(mutex);
            return observation;
        }
        std::atomic_bool capture = false;

    private:
        std::shared_ptr<IFrameGraphFeature> source;
        Device                             &device;
        mutable std::mutex                  mutex;
        Observation                         observation;
    };

    class PersistentLifetimeFeature final : public IFrameGraphFeature {
    public:
        explicit PersistentLifetimeFeature(Device &device) : queue(device.GetQueue(QueueType::GRAPHICS))
        {
            sky::aurora::Semaphore::Descriptor descriptor;
            descriptor.type = SemaphoreType::TIMELINE;
            gate            = device.CreateSema(descriptor);
        }
        Name GetName() const override
        {
            return Name("test.persistent.lifetime");
        }
        bool HoldGpu(uint64_t value)
        {
            std::lock_guard lock(gateMutex);
            if (!gate)
                return false;
            gateValue = value;
            SubmitInfo submit;
            submit.waitSemaphores = {{gate.Get(), value, PipelineStageBit::TOP}};
            return queue->TrySubmit(submit).status == QueueSubmitStatus::ACCEPTED;
        }
        void ReleaseGpu(uint64_t value = UINT64_MAX)
        {
            std::lock_guard lock(gateMutex);
            const auto      signal = value == UINT64_MAX ? gateValue : value;
            if (gate && gate->GetCurrentValue() < signal)
                gate->Signal(signal);
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &) override
        {
            coordinator = std::this_thread::get_id();
            if (!image || (!readOnly && image->HasBorrowers())) {
                Image::Descriptor descriptor;
                descriptor.extent = {8, 8, 1};
                descriptor.format = PixelFormat::RGBA16_SFLOAT;
                descriptor.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                auto created      = context.CreatePersistentImage(descriptor);
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                image = std::get<FramePersistentImage>(std::move(created));
                ++allocations;
            }
            const auto imported = context.ImportPersistentImage(*image);
            if (const auto *error = std::get_if<FrameError>(&imported))
                return *error;
            const auto handle = std::get<FrameImportedImage>(imported).image;
            if (!readOnly) {
                FrameRasterPass clear;
                clear.color        = handle;
                const auto cleared = context.Raster(std::move(clear));
                if (const auto *error = std::get_if<FrameError>(&cleared))
                    return *error;
            }
            if (!retainPose)
                return context.Export(handle);
            auto pose = retainedPose.lock();
            if (!readOnly) {
                auto current = std::make_shared<RenderSkinningData>();
                current->matrices.assign(128, RenderIdentityMatrix());
                pose = std::move(current);
            }
            if (!pose)
                return FrameError{FrameErrorCode::INVALID_STATE, "Reader requires the retained writer pose"};
            retainedPose = pose;
            class PoseEncoder final : public FrameCustomPassEncoder {
            public:
                explicit PoseEncoder(std::shared_ptr<const RenderSkinningData> pose) : pose(std::move(pose))
                {
                }
                FrameOperationResult Encode(FrameCustomPassContext &) const noexcept override
                {
                    return FrameOperationComplete{};
                }

            private:
                std::shared_ptr<const RenderSkinningData> pose;
            };
            FrameCustomPass retain;
            retain.name       = "test.persistent.pose";
            retain.encoder    = std::make_shared<PoseEncoder>(std::move(pose));
            retain.sideEffect = true;
            if (readOnly)
                retain.images.push_back({0, 0, handle, {}, FrameAccessMode::READ, FrameImageBindingKind::SAMPLED});
            const auto retained = context.Custom(std::move(retain));
            if (const auto *error = std::get_if<FrameError>(&retained))
                return *error;
            return context.Export(handle);
        }
        void OnFrameSubmitted(uint64_t sequence) override
        {
            submitted = sequence;
        }
        void OnFrameDiscarded(uint64_t sequence) override
        {
            discardedAfterDrain = exited.load();
            ++discardCount;
            discarded = sequence;
        }
        void OnRetired() override
        {
            borrowedAtRetirement = image && image->HasBorrowers();
            image.reset();
            std::lock_guard lock(gateMutex);
            gate = nullptr;
            ++retired;
        }
        std::optional<FramePersistentImage>     image;
        std::weak_ptr<const RenderSkinningData> retainedPose;
        std::atomic_uint64_t                    submitted = 0, discarded = 0;
        std::atomic_uint32_t                    allocations = 0, retired = 0, discardCount = 0;
        std::atomic_bool                        readOnly = false, blockEncoding = false, entered = false, exited = false;
        std::atomic_bool                        discardedAfterDrain = false, borrowedAtRetirement = false;
        std::thread::id                         coordinator;
        bool                                    retainPose = true;

    private:
        Queue       *queue;
        SemaphorePtr gate;
        uint64_t     gateValue = 0;
        std::mutex   gateMutex;
    };

    struct WorkerEncodingGate {
        WorkerEncodingGate(Device &device, PersistentLifetimeFeature &probe) : owner(&device), probe(probe)
        {
            active = this;
            if (device.GetAPI() == API::VULKAN) {
                vk                     = &const_cast<VulkanDeviceFunctions &>(static_cast<VulkanDevice &>(device).GetDeviceFn());
                savedVk                = vk->vkEndCommandBuffer;
                vk->vkEndCommandBuffer = [](VkCommandBuffer command) -> VkResult {
                    const auto gated  = active->WaitForRelease();
                    const auto result = active->savedVk(command);
                    if (gated)
                        active->probe.exited = true;
                    return result;
                };
            } else {
                dx            = &const_cast<D3D12Functions &>(static_cast<D3D12Device &>(device).GetFunctions());
                savedDx       = dx->closeList;
                dx->closeList = [](ID3D12GraphicsCommandList *command) -> HRESULT {
                    const auto gated  = active->WaitForRelease();
                    const auto result = active->savedDx(command);
                    if (gated)
                        active->probe.exited = true;
                    return result;
                };
            }
        }
        bool WaitForRelease()
        {
            if (!probe.blockEncoding.load() || std::this_thread::get_id() == probe.coordinator)
                return false;
            probe.entered = true;
            while (probe.blockEncoding.load())
                std::this_thread::sleep_for(1ms);
            return true;
        }
        ~WorkerEncodingGate()
        {
            if (Instance::Get()->GetDevice() == owner) {
                if (vk)
                    vk->vkEndCommandBuffer = savedVk;
                if (dx)
                    dx->closeList = savedDx;
            }
            active = nullptr;
        }
        static inline WorkerEncodingGate *active = nullptr;
        Device                           *owner;
        PersistentLifetimeFeature        &probe;
        VulkanDeviceFunctions            *vk            = nullptr;
        PFN_vkEndCommandBuffer            savedVk       = nullptr;
        D3D12Functions                   *dx            = nullptr;
        HRESULT (*savedDx)(ID3D12GraphicsCommandList *) = nullptr;
    };

    struct CompletionFault {
        explicit CompletionFault(Device &device) : owner(&device)
        {
            active = this;
            if (device.GetAPI() == API::VULKAN) {
                vk                   = &const_cast<VulkanDeviceFunctions &>(static_cast<VulkanDevice &>(device).GetDeviceFn());
                savedVk              = vk->vkGetFenceStatus;
                vk->vkGetFenceStatus = [](VkDevice device, VkFence fence) -> VkResult {
                    return active->armed.exchange(false) ? VK_ERROR_DEVICE_LOST : active->savedVk(device, fence);
                };
            } else {
                dx            = &const_cast<D3D12Functions &>(static_cast<D3D12Device &>(device).GetFunctions());
                savedDx       = dx->completed;
                dx->completed = [](ID3D12Fence *fence) -> UINT64 { return active->armed.exchange(false) ? UINT64_MAX : active->savedDx(fence); };
            }
        }
        ~CompletionFault()
        {
            if (Instance::Get()->GetDevice() == owner) {
                if (vk)
                    vk->vkGetFenceStatus = savedVk;
                if (dx)
                    dx->completed = savedDx;
            }
            active = nullptr;
        }
        static inline CompletionFault *active = nullptr;
        Device                        *owner;
        std::atomic_bool               armed   = false;
        VulkanDeviceFunctions         *vk      = nullptr;
        PFN_vkGetFenceStatus           savedVk = nullptr;
        D3D12Functions                *dx      = nullptr;
        UINT64 (*savedDx)(ID3D12Fence *)       = nullptr;
    };

    struct RotatedSurfaceProbe {
        RotatedSurfaceProbe(VulkanDevice &device, std::function<void()> stop)
            : owner(&device)
            , functions(const_cast<VulkanInstanceFunctions &>(device.GetVulkanInstance().GetInstanceFn()))
            , deviceFunctions(const_cast<VulkanDeviceFunctions &>(device.GetDeviceFn()))
            , savedCaps(functions.vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
            , savedCreate(deviceFunctions.vkCreateSwapchainKHR)
            , stop(std::move(stop))
        {
            active                                              = this;
            functions.vkGetPhysicalDeviceSurfaceCapabilitiesKHR = [](VkPhysicalDevice gpu, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *caps) {
                const auto result = active->savedCaps(gpu, surface, caps);
                if (result == VK_SUCCESS) {
                    active->nativeTransform = caps->currentTransform;
                    const auto transform    = active->forcedTransform.load();
                    caps->supportedTransforms |= transform;
                    caps->currentTransform = transform;
                }
                return result;
            };
            deviceFunctions.vkCreateSwapchainKHR = [](VkDevice device, const VkSwapchainCreateInfoKHR *info, const VkAllocationCallbacks *allocator,
                                                      VkSwapchainKHR *swapchain) {
                // Exercise rotated output metadata without requiring native Windows rotation support.
                auto native         = *info;
                native.preTransform = active->nativeTransform;
                return active->savedCreate(device, &native, allocator, swapchain);
            };
        }
        ~RotatedSurfaceProbe()
        {
            stop();
            if (Instance::Get()->GetDevice() == owner) {
                functions.vkGetPhysicalDeviceSurfaceCapabilitiesKHR = savedCaps;
                deviceFunctions.vkCreateSwapchainKHR                = savedCreate;
            }
            active = nullptr;
        }
        VulkanDevice                                 *owner;
        VulkanInstanceFunctions                      &functions;
        VulkanDeviceFunctions                        &deviceFunctions;
        PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR savedCaps;
        PFN_vkCreateSwapchainKHR                      savedCreate;
        std::function<void()>                         stop;
        VkSurfaceTransformFlagBitsKHR                 nativeTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        std::atomic<VkSurfaceTransformFlagBitsKHR>    forcedTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
        static inline RotatedSurfaceProbe            *active          = nullptr;
    };
    constexpr SceneId    scene{0, 1};
    constexpr ViewportId viewport{0, 1};
    constexpr ViewId     view{0, 1};
    class RendererRuntimeTest : public testing::TestWithParam<uint32_t> {
    protected:
        void SetUp() override
        {
            const std::string_view testName = testing::UnitTest::GetInstance()->current_test_info()->name();
            if (testName.starts_with("SponzaVctComparisonBenchmark/")) {
                if (!std::getenv("SKY_GI_SPONZA_FILE") || !std::getenv("SKY_GI_SPONZA_OUTPUT"))
                    GTEST_SKIP() << "Set Sponza fixture and output paths to run the comparison";
            } else if (testName.starts_with("TsaaNativeConservativeXyPerformance/")) {
                const char *enabled = std::getenv("SKY_TSAA_NATIVE_XY_PERFORMANCE");
                if (!enabled || std::string_view(enabled) != "1")
                    GTEST_SKIP() << "Set SKY_TSAA_NATIVE_XY_PERFORMANCE=1 for native-window ABBA GPU measurements";
            }
            info.backend                 = GetParam() == 2 ? API::DX12 : API::VULKAN;
            info.vulkan.dynamicRendering = GetParam() != 1;
            info.prepareWorkers          = 3;
            info.encodeWorkers           = 3;
            info.enableValidation        = !testName.starts_with("TsaaNativeConservativeXyPerformance/");
            provider                     = CreateRendererProvider();
            const bool deferCreate       = testName.starts_with("SceneGeometrySameVersionCpuRetryAfterBudgetRelease/") ||
                                     testName.starts_with("ChunkBudgetDefersFrozenDrawUntilItsExactResourcesAreResident/") ||
                                     testName.starts_with("SharedUploadSurvivesOneSubscriberAndCancelsAfterTheLast/") ||
                                     testName.starts_with("ConfiguredDescriptorCapacityRendersLargeFramesAcrossLeaseReuse/") ||
                                     testName.starts_with("QueuedResizeFramesRetainTheirOwnOutputVersions/") ||
                                     testName.starts_with("TsaaAcceptedHistoryCutResizeAndMissingMotion/") ||
                                     testName.starts_with("SponzaVctComparisonBenchmark/") ||
                                     testName.starts_with("TsaaNativeConservativeXyPerformance/");
            if (!deferCreate)
                Create();
        }
        void Create()
        {
            auto created = provider->Create(info);
            if (const auto *error = std::get_if<RendererError>(&created))
                FAIL() << error->message;
            renderer = std::move(std::get<std::unique_ptr<IRenderer>>(created));
            ASSERT_TRUE(renderer);
            EXPECT_EQ(renderer->GetInfo().backend, info.backend);
            EXPECT_NE(renderer->GetInfo().deviceEpoch, 0u);
            if (info.backend == API::DX12 && info.enableValidation) {
                ASSERT_TRUE(
                    SUCCEEDED(static_cast<D3D12Device *>(Instance::Get()->GetDevice())->GetNativeHandle()->QueryInterface(IID_PPV_ARGS(&debug))));
                debug->ClearStoredMessages();
            }
        }
        void TearDown() override
        {
            Stop();
            provider.reset();
            Instance::Destroy();
        }
        void Pump()
        {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            std::array<RendererEvent, 8> batch;
            const auto                   count = renderer->PollEvents(batch);
            for (size_t i = 0; i < count; ++i)
                events.push_back(std::move(batch[i]));
        }
        template <typename Predicate>
        bool Until(Predicate predicate, std::chrono::steady_clock::duration timeout = 10s)
        {
            const auto start    = std::chrono::steady_clock::now();
            const auto deadline = start + timeout;
            do {
                Pump();
                if (predicate())
                    return true;
                if (benchmarkPolling || std::chrono::steady_clock::now() - start < 5ms)
                    std::this_thread::yield();
                else
                    std::this_thread::sleep_for(1ms);
            } while (std::chrono::steady_clock::now() < deadline);
            return false;
        }
        template <typename Event>
        const Event *Find() const
        {
            for (const auto &event : events)
                if (const auto *value = std::get_if<Event>(&event))
                    return value;
            return nullptr;
        }
        void Stop()
        {
            if (!renderer)
                return;
            renderer->RequestShutdown();
            EXPECT_TRUE(Until([&] { return Find<RendererStopped>(); }));
            EXPECT_EQ(renderer->GetState(), RendererState::STOPPED);
            renderer.reset();
            if (debug) {
                for (UINT64 i = 0; i < debug->GetNumStoredMessages(); ++i) {
                    SIZE_T size = 0;
                    debug->GetMessage(i, nullptr, &size);
                    std::vector<char> bytes(size);
                    auto             *message = reinterpret_cast<D3D12_MESSAGE *>(bytes.data());
                    if (SUCCEEDED(debug->GetMessage(i, message, &size)))
                        EXPECT_GT(message->Severity, D3D12_MESSAGE_SEVERITY_ERROR) << message->pDescription;
                }
                debug.Reset();
            }
        }
        std::unique_ptr<FramePacket> Packet(std::vector<RenderCommand> commands = {})
        {
            auto packet      = std::make_unique<FramePacket>();
            packet->sequence = ++sequence;
            packet->commands = std::move(commands);
            return packet;
        }
        std::unique_ptr<FramePacket> Scene()
        {
            ViewDesc camera;
            camera.scene  = scene;
            camera.output = viewport;
            ViewportDesc output;
            output.extent = {8, 8};
            auto packet   = Packet({CreateScene{scene, {}}, CreateViewport{viewport, output}, CreateView{view, camera}});
            EXPECT_FALSE(RegisterScenePass(*packet, {63, 1}, TestShaderSources()));
            packet->readbacks.push_back(viewport);
            return packet;
        }
        void Submit(std::unique_ptr<FramePacket> packet)
        {
            EXPECT_TRUE(Until([&] { return renderer->TrySubmit(packet).status != PacketSubmitStatus::BUSY; }));
            EXPECT_FALSE(packet);
        }
        void Complete(uint64_t target, std::chrono::steady_clock::duration timeout = 10s)
        {
            ASSERT_TRUE(Until(
                [&] {
                    return std::any_of(events.begin(), events.end(), [&](const auto &event) {
                        const auto *completed = std::get_if<FrameCompleted>(&event);
                        const auto *failed    = std::get_if<RendererFailure>(&event);
                        return (completed && completed->sequence == target) || (failed && failed->packetSequence == target);
                    });
                },
                timeout));
            for (const auto &event : events)
                if (const auto *failed = std::get_if<RendererFailure>(&event))
                    ADD_FAILURE() << failed->packetSequence << ": " << failed->error.message;
        }
        RenderResourceKey Key(uint32_t id, uint64_t revision = 1) const
        {
            return {Uuid::CreateWithSeed(id), revision, 1, renderer->GetInfo().deviceEpoch};
        }
        RenderResourcePayload Mesh()
        {
            return HostMesh(renderer->GetInfo());
        }
        void CheckGiLocalScale(SceneGiMethod method);
        enum class GiHistoryChange { LIGHTING, DISABLE, LAYOUT, RESOLUTION };
        void                  CheckGiRejectedHistory(SceneGiMethod method, GiHistoryChange change = GiHistoryChange::LIGHTING);
        RenderResourcePayload Material()
        {
            return HostMaterial(renderer->GetInfo());
        }
        std::shared_ptr<IFrameGraphFeature> Ui()
        {
            auto code           = CompileHostRaster(renderer->GetInfo(), std::string(RenderUiShaderSource()));
            code.blend.blendEn  = true;
            code.blend.srcColor = BlendFactor::SRC_ALPHA;
            code.blend.dstColor = BlendFactor::ONE_MINUS_SRC_ALPHA;
            code.blend.srcAlpha = BlendFactor::ONE;
            code.blend.dstAlpha = BlendFactor::ONE_MINUS_SRC_ALPHA;
            auto created        = CreateUiRenderFeature(Name("ui"), std::move(code));
            EXPECT_TRUE(std::holds_alternative<std::shared_ptr<IFrameGraphFeature>>(created));
            return std::get<std::shared_ptr<IFrameGraphFeature>>(created);
        }
        FrameExtensionPayload UiSnapshot(ViewportId target, ViewOutputRef source, float alpha = 1)
        {
            RenderUiSnapshot snapshot;
            snapshot.output   = target;
            snapshot.vertices = {{0, 0, 0, 0}, {1, 0, 1, 0}, {0, 1, 0, 1}, {1, 1, 1, 1}};
            for (auto &vertex : snapshot.vertices)
                vertex.color[3] = alpha;
            snapshot.indices = {0, 1, 2, 2, 1, 3};
            snapshot.draws   = {{source, 0, 6}};
            auto encoded     = EncodeRenderUiSnapshot(Name("ui"), snapshot);
            EXPECT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
            return std::get<FrameExtensionPayload>(std::move(encoded));
        }
        void AddMesh(FramePacket &packet)
        {
            TestEntity entity;
            entity.mesh     = {Key(1201), 1};
            entity.material = {Key(1202), 1};
            packet.commands.push_back(entity.Create({scene, {0, 1}}));
            packet.commands.push_back(ResourceCpuReady{Mesh()});
            packet.commands.push_back(ResourceCpuReady{Material()});
        }
        void AddStaticBatches(FramePacket &packet, uint32_t count)
        {
            for (uint32_t i = 0; i < count; ++i) {
                TestEntity entity;
                entity.mesh       = {Key(1201), 1};
                entity.material   = {Key(1202), 1};
                entity.world[3].x = static_cast<float>(i) * .0001f;
                packet.commands.push_back(entity.Create({scene, {i, 1}}));
            }
            packet.commands.push_back(ResourceCpuReady{Mesh()});
            packet.commands.push_back(ResourceCpuReady{HostMaterial(renderer->GetInfo(), false, false, false)});
        }
        const ViewportReadback *Pixels(uint64_t seq, ViewportId id) const
        {
            for (const auto &event : events)
                if (const auto *read = std::get_if<ViewportReadback>(&event); read && read->sequence == seq && read->viewport == id)
                    return read;
            return nullptr;
        }
        void Pixel(uint64_t seq, ViewportId id, uint32_t x, uint32_t y, std::array<int, 3> rgb)
        {
            const auto *read = Pixels(seq, id);
            ASSERT_TRUE(read);
            ASSERT_LT(x, read->extent.width);
            ASSERT_LT(y, read->extent.height);
            const auto offset = (y * read->extent.width + x) * 4;
            for (uint32_t i = 0; i < 3; ++i)
                EXPECT_NEAR(read->bytes[offset + i], rgb[i], 2) << "sequence=" << seq << " pixel=" << x << "," << y;
        }
        RendererInitInfo                   info;
        ComPtr<ID3D12InfoQueue>            debug;
        std::unique_ptr<IRendererProvider> provider;
        std::unique_ptr<IRenderer>         renderer;
        std::vector<RendererEvent>         events;
        uint64_t                           sequence         = 0;
        bool                               benchmarkPolling = false;
        bool                               giAssetsReady    = false;
        uint32_t                           giRunCounter     = 0;
    };
    class RendererRuntimeFeatureTest : public RendererRuntimeTest {};
    class RendererRuntimeProtocolTest : public RendererRuntimeTest {};
    class RendererRuntimeVulkanTest : public RendererRuntimeTest {};
    class RendererRuntimeBenchmarkTest : public RendererRuntimeTest {};

inline void RendererRuntimeTest::CheckGiLocalScale(SceneGiMethod method)
{
    constexpr uint32_t   size = 64;
    constexpr SceneId    scaledScene{1, 1};
    constexpr ViewportId scaledOutput{1, 1};
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    const auto compiled = CompileShaderTechnique(*TestShaderSources(), renderer->GetInfo().backend,
                                                 {.vertex   = {.relativePath = "aurora/materials/Lit.slang", .entry = "VSMain"},
                                                  .fragment = {.relativePath = "aurora/materials/Lit.slang", .entry = "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto program  = std::get<RenderTechniqueData>(compiled);
    program.depth = {.test = true, .write = true};
    auto packet   = Scene();
    for (auto &command : packet->commands)
        if (auto *output = std::get_if<CreateViewport>(&command))
            output->desc.extent = {size, size};
    packet->commands.emplace_back(CreateScene{scaledScene, {}});
    packet->commands.emplace_back(CreateViewport{scaledOutput, {.extent = {size, size}}});
    packet->commands.emplace_back(CreateView{{1, 1}, {.scene = scaledScene, .output = scaledOutput}});
    std::array<TestEntity, 3> entities;
    for (uint32_t i = 0; i < entities.size(); ++i) {
        RenderResourcePayload material;
        material.resource    = Key(1301 + i);
        material.format      = Name("runtime-material");
        material.material    = TestSceneMaterial(program, i == 0 ? Vector4{1, 1, 1, 1} : i == 1 ? Vector4{1, .02f, .02f, 1} : Vector4{0, 0, 0, 1});
        entities[i].mesh     = {Key(1201), 1};
        entities[i].material = {material.resource, 1};
        packet->commands.emplace_back(ResourceCpuReady{std::move(material)});
    }
    entities[0].world.v[14] = .5f;
    entities[1].world.v[0] = entities[1].world.v[5] = -4;
    entities[1].world.v[10]                         = -1;
    entities[1].world.v[14]                         = -1;
    entities[2].world.v[0] = entities[2].world.v[5] = 4;
    entities[2].world.v[12]                         = 10;
    entities[2].world.v[14]                         = -.25f;
    RenderLightDesc light{{1, 1, 1}, 1, 0, RenderLightKind::DIRECTIONAL, {0, 0, -1}};
    for (const auto target : {scene, scaledScene}) {
        for (uint32_t i = 0; i < entities.size(); ++i)
            packet->commands.emplace_back(entities[i].Create({target, {i, 1}}));
        packet->commands.emplace_back(CreateRenderEntity{{target, {3, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
    }
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    Submit(std::move(packet));
    Complete(sequence, 60s);
    const auto waitResident = [&](RenderResourceKey key) {
        ASSERT_TRUE(Until(
            [&] {
                return std::ranges::any_of(events, [&](const auto &event) {
                    const auto *ready = std::get_if<ResourceStateChanged>(&event);
                    return ready && ready->resource == key && ready->state == RenderResourceState::RESIDENT;
                });
            },
            60s));
    };
    waitResident(Key(1201));
    SceneViewSettings settings;
    settings.gi.enabled = 1;
    settings.gi.method  = method;
    settings.gi.debug   = SceneGiDebug::INDIRECT_ONLY;
    settings.gi.origin  = method != SceneGiMethod::PROBES ? Vector3{-4, -4, -2} : Vector3{-.75f, -.75f, -.5f};
    settings.gi.spacing = method != SceneGiMethod::PROBES ? 1.f : .5f;
    settings.gi.countX = settings.gi.countY = method != SceneGiMethod::PROBES ? 9 : 4;
    settings.gi.countZ                      = method != SceneGiMethod::PROBES ? 5 : 3;
    settings.gi.vctResolution               = 32;
    settings.gi.raysPerProbe                = 256;
    settings.gi.probesPerFrame              = 4096;
    settings.gi.maxDistance                 = 16;
    settings.gi.normalBias                  = .05f;
    settings.gi.historyWeight               = 0;
    const auto render                       = [&](std::vector<RenderCommand> commands = {}) {
        auto frame        = Packet(std::move(commands));
        frame->extensions = {SceneViewInput(Name("aurora.scene"), viewport, settings), SceneViewInput(Name("aurora.scene"), scaledOutput, settings)};
        frame->readbacks  = {viewport, scaledOutput};
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };
    // Two views in the same packet share the probe ray phase, independent of asset replacement timing.
    const std::array scales{Vector3{1, 1, 1}, Vector3{0x1p-30f, 0x1p-30f, 0x1p-30f}, Vector3{65536, 65536, 65536}, Vector3{.001f, .01f, 1000}};
    uint64_t         revision = 1;
    const size_t     center   = ((size / 2) * size + size / 2) * 4;
    for (size_t variant = 0; variant < scales.size(); ++variant) {
        SCOPED_TRACE(variant);
        const auto scale = scales[variant];
        auto       mesh  = Mesh();
        mesh.resource    = Key(1202, variant + 1);
        for (size_t vertex = 0; vertex < 4; ++vertex)
            for (uint32_t axis = 0; axis < 3; ++axis) {
                float coordinate;
                std::memcpy(&coordinate, mesh.bytes.data() + vertex * 12 + axis * 4, 4);
                coordinate *= scale.v[axis];
                std::memcpy(mesh.bytes.data() + vertex * 12 + axis * 4, &coordinate, 4);
            }
        ASSERT_TRUE(mesh.metadata.bounds);
        for (uint32_t axis = 0; axis < 3; ++axis) {
            mesh.metadata.bounds->min.v[axis] *= scale.v[axis];
            mesh.metadata.bounds->max.v[axis] *= scale.v[axis];
        }
        const auto key = mesh.resource;
        Submit(Packet({ResourceCpuReady{std::move(mesh)}}));
        Complete(sequence, 60s);
        waitResident(key);
        for (uint32_t state = 0; state < 3; ++state) {
            SCOPED_TRACE(state);
            entities[2].world.v[12] = state == 1 ? 0.f : 10.f;
            light.intensity         = state == 2 ? 0.f : 1.f;
            std::vector<RenderCommand> commands;
            const uint64_t             meshRev      = revision++;
            const uint64_t             transformRev = revision++;
            for (uint32_t i = 0; i < entities.size(); ++i) {
                auto scaled = entities[i];
                scaled.mesh = {key, 1};
                for (uint32_t column = 0; column < 3; ++column)
                    for (uint32_t row = 0; row < 3; ++row)
                        scaled.world.v[column * 4 + row] /= scale.v[column];
                commands.emplace_back(SetRenderTransform{{scene, {i, 1}}, entities[i].world, transformRev});
                commands.emplace_back(SetRenderMesh{{scaledScene, {i, 1}}, scaled.MeshDesc(), meshRev});
                commands.emplace_back(SetRenderTransform{{scaledScene, {i, 1}}, scaled.world, transformRev});
            }
            for (const auto target : {scene, scaledScene})
                commands.emplace_back(SetRenderLight{{target, {3, 1}}, light, transformRev});
            render(std::move(commands));
            ASSERT_TRUE(Pixels(sequence, viewport));
            ASSERT_TRUE(Pixels(sequence, scaledOutput));
            const auto reference = Pixels(sequence, viewport)->bytes;
            const auto actual    = Pixels(sequence, scaledOutput)->bytes;
            ASSERT_EQ(reference.size(), actual.size());
            uint32_t maximum    = 0;
            uint64_t difference = 0;
            for (size_t i = 0; i < reference.size(); ++i) {
                const auto delta = uint32_t(std::abs(int(reference[i]) - int(actual[i])));
                maximum          = std::max(maximum, delta);
                difference += delta;
            }
            RecordProperty("scale_" + std::to_string(variant) + "_state_" + std::to_string(state) + "_max_error", int(maximum));
            RecordProperty("scale_" + std::to_string(variant) + "_state_" + std::to_string(state) + "_mean_error",
                           std::to_string(double(difference) / reference.size()));
            if (maximum > 1 && std::getenv("SKY_GI_CAPTURE")) {
                const auto record = [&](const char *label, const std::vector<uint8_t> &pixels) {
                    constexpr char hex[] = "0123456789abcdef";
                    std::string    bytes;
                    bytes.reserve(pixels.size() * 2);
                    for (const auto value : pixels) {
                        bytes.push_back(hex[value >> 4]);
                        bytes.push_back(hex[value & 15]);
                    }
                    RecordProperty(label, bytes);
                };
                record("scale_reference_rgba8", reference);
                record("scale_actual_rgba8", actual);
            }
            ASSERT_LE(maximum, variant + 1 == scales.size() ? 1u : 0u);
            EXPECT_LE(double(difference) / reference.size(), .02);
            if (state == 0) {
                EXPECT_GT(reference[center], 8);
                EXPECT_GT(reference[center], 3 * reference[center + 1]);
            } else {
                EXPECT_LT(reference[center], 4);
            }
            if (method == SceneGiMethod::VCT) {
                settings.gi.vctForceFullUpdate = 1;
                render();
                ASSERT_TRUE(Pixels(sequence, scaledOutput));
                EXPECT_EQ(actual, Pixels(sequence, scaledOutput)->bytes);
                settings.gi.vctForceFullUpdate = 0;
            }
        }
    }
    settings.gi.enabled = 0;
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    ASSERT_TRUE(Pixels(sequence, scaledOutput));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, scaledOutput)->bytes);
}


inline void RendererRuntimeTest::CheckGiRejectedHistory(SceneGiMethod method, GiHistoryChange change)
{
    SCOPED_TRACE(int(change));
    constexpr uint32_t size = 64;
    ASSERT_TRUE(renderer->SetGpuProfilingEnabled(true));
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    if (!giAssetsReady) {
        const ShaderTechnique technique{.vertex   = {.relativePath = "aurora/materials/Lit.slang", .entry = "VSMain"},
                                        .fragment = {.relativePath = "aurora/materials/Lit.slang", .entry = "FSMain"}};
        const auto            compiled = CompileShaderTechnique(*TestShaderSources(), renderer->GetInfo().backend, technique);
        ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
        auto program = std::get<RenderTechniqueData>(compiled);
        ASSERT_TRUE(program.vertex && program.fragment);
        program.depth.test  = true;
        program.depth.write = true;
        const auto material = [&](uint32_t id, const Vector4 &color) {
            RenderResourcePayload result;
            result.resource = Key(id);
            result.format   = Name("runtime-material");
            result.material = TestSceneMaterial(program, color);
            return result;
        };
        constexpr SceneId pinScene{999, 1};
        auto              bootstrap = Packet({CreateScene{pinScene, {}}});
        ASSERT_FALSE(RegisterScenePass(*bootstrap, {63, 1}, TestShaderSources()));
        for (uint32_t i = 0; i < 3; ++i) {
            TestEntity pin;
            pin.mesh     = {Key(1201), 1};
            pin.material = {Key(1301 + i), 1};
            bootstrap->commands.emplace_back(pin.Create({pinScene, {i, 1}}));
        }
        bootstrap->commands.emplace_back(ResourceCpuReady{Mesh()});
        bootstrap->commands.emplace_back(ResourceCpuReady{material(1301, {1, 1, 1, 1})});
        bootstrap->commands.emplace_back(ResourceCpuReady{material(1302, {1, .02f, .02f, 1})});
        bootstrap->commands.emplace_back(ResourceCpuReady{material(1303, {0, 0, 0, 1})});
        Submit(std::move(bootstrap));
        Complete(sequence, 60s);
        ASSERT_TRUE(Until(
            [&] {
                return std::ranges::any_of(events, [&](const auto &event) {
                    const auto *ready = std::get_if<ResourceStateChanged>(&event);
                    return ready && ready->resource == Key(1201) && ready->state == RenderResourceState::RESIDENT;
                });
            },
            60s));
        events.clear();
        giAssetsReady = true;
    }
    std::vector<std::vector<uint8_t>> expected;
    for (uint32_t rejected = 0; rejected < 2; ++rejected) {
        const uint32_t   runId = ++giRunCounter;
        const SceneId    runScene{runId, 1};
        const ViewportId runViewport{runId, 1};
        const ViewId     runView{runId, 1};
        // Align sequence % 1024 across baseline and rejected runs so probe ray phases match without restarting the device.
        sequence = ((sequence / 1024) + 1) * 1024;
        events.clear();
        ViewDesc camera;
        camera.scene  = runScene;
        camera.output = runViewport;
        ViewportDesc output;
        output.extent = {size, size};
        auto packet   = Packet({CreateScene{runScene, {}}, CreateViewport{runViewport, output}, CreateView{runView, camera}});
        packet->readbacks.push_back(runViewport);
        const auto capture = [&](const char *label, uint64_t frame) {
            if (!std::getenv("SKY_GI_CAPTURE"))
                return;
            const auto *pixels = Pixels(frame, runViewport);
            ASSERT_TRUE(pixels);
            constexpr char hex[] = "0123456789abcdef";
            std::string    bytes;
            bytes.reserve(pixels->bytes.size() * 2);
            for (const uint8_t value : pixels->bytes) {
                bytes.push_back(hex[value >> 4]);
                bytes.push_back(hex[value & 15]);
            }
            RecordProperty(label, bytes);
            RecordProperty("capture_size", int(size));
        };
        TestEntity receiver;
        receiver.mesh        = {Key(1201), 1};
        receiver.material    = {Key(1301), 1};
        receiver.world.v[14] = .5f;
        TestEntity bounce    = receiver;
        bounce.material      = {Key(1302), 1};
        bounce.world.v[0]    = -4;
        bounce.world.v[5]    = -4;
        bounce.world.v[10]   = -1;
        bounce.world.v[14]   = -1;
        TestEntity blocker   = receiver;
        blocker.material     = {Key(1303), 1};
        blocker.world.v[0] = blocker.world.v[5] = 4;
        blocker.world.v[12]                     = 10;
        blocker.world.v[14]                     = -.25f;
        RenderLightDesc light{{1, 1, 1}, 1, 0, RenderLightKind::DIRECTIONAL, {0, 0, -1}};
        packet->commands.emplace_back(receiver.Create({runScene, {0, 1}}));
        packet->commands.emplace_back(bounce.Create({runScene, {1, 1}}));
        packet->commands.emplace_back(blocker.Create({runScene, {2, 1}}));
        packet->commands.emplace_back(CreateRenderEntity{{runScene, {3, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
        SceneViewSettings settings;
        settings.gi.origin  = {-.75f, -.75f, -.5f};
        settings.gi.spacing = .5f;
        settings.gi.countX = settings.gi.countY = 4;
        settings.gi.countZ                      = 3;
        settings.gi.raysPerProbe                = 256;
        settings.gi.probesPerFrame              = 48;
        settings.gi.maxDistance                 = 16;
        settings.gi.normalBias                  = .05f;
        settings.gi.historyWeight               = 0;
        settings.gi.method                      = method;
        if (method != SceneGiMethod::PROBES) {
            settings.gi.origin  = {-4, -4, -2};
            settings.gi.spacing = 1;
            settings.gi.countX = settings.gi.countY = 9;
            settings.gi.countZ                      = 5;
            settings.gi.vctResolution               = 32;
        }
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), runViewport, settings));
        Submit(std::move(packet));
        Complete(sequence, 60s);
        const auto render = [&](std::vector<RenderCommand> commands = {}) {
            auto frame = Packet(std::move(commands));
            frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), runViewport, settings));
            frame->readbacks.push_back(runViewport);
            Submit(std::move(frame));
            Complete(sequence, 60s);
        };

        settings.gi.enabled       = true;
        settings.gi.debug         = SceneGiDebug::INDIRECT_ONLY;
        settings.gi.historyWeight = .7f;
        if (method == SceneGiMethod::VCT_PROBES) {
            settings.gi.probesPerFrame = 4096;
            render();
            ASSERT_TRUE(Pixels(sequence, runViewport));
            EXPECT_GT(Pixels(sequence, runViewport)->bytes[((size / 2) * size + size / 2) * 4], 8);
        }
        settings.gi.probesPerFrame = method == SceneGiMethod::PROBES ? 7u : 64u;
        for (uint32_t frame = 0; frame < 8; ++frame)
            render();
        std::vector<RenderCommand> changes;
        if (change == GiHistoryChange::LIGHTING && method == SceneGiMethod::VCT_PROBES) {
            light.intensity     = .5f;
            blocker.world.v[12] = .5f;
            changes             = {SetRenderLight{{runScene, {3, 1}}, light, 2}, SetRenderTransform{{runScene, {2, 1}}, blocker.world, 2}};
        }
        const auto acceptedSettings = settings;
        switch (change) {
        case GiHistoryChange::DISABLE: settings.gi.enabled = 0; break;
        case GiHistoryChange::LAYOUT: settings.gi.origin.x += .25f; break;
        case GiHistoryChange::RESOLUTION: settings.gi.vctResolution = 64; break;
        default: break;
        }
        if (!rejected) {
            ++sequence;
        } else {
            events.clear();
            auto failed = Packet(changes);
            failed->extensions.push_back(SceneViewInput(Name("aurora.scene"), runViewport, settings));
            const auto failure = [&] {
                ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }, 60s));
                EXPECT_FALSE(Pixels(sequence, runViewport));
            };
            if (info.backend == API::VULKAN) {
                SubmitFault injection(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()));
                Submit(std::move(failed));
                failure();
                EXPECT_TRUE(injection.triggered);
            } else {
                EncodeFault injection(*Instance::Get()->GetDevice());
                Submit(std::move(failed));
                failure();
                EXPECT_TRUE(injection.triggered);
            }
            events.clear();
        }
        settings                        = acceptedSettings;
        const uint32_t comparisonFrames = change == GiHistoryChange::LIGHTING && method == SceneGiMethod::VCT_PROBES ? 10u : 6u;
        for (uint32_t frame = 0; frame < comparisonFrames; ++frame) {
            render(frame == 0 && !rejected ? changes : std::vector<RenderCommand>{});
            ASSERT_TRUE(Pixels(sequence, runViewport));
            if (!rejected)
                expected.push_back(Pixels(sequence, runViewport)->bytes);
            else {
                const auto &actual = Pixels(sequence, runViewport)->bytes;
                ASSERT_EQ(actual.size(), expected[frame].size());
                uint32_t maximum = 0;
                for (size_t i = 0; i < actual.size(); ++i)
                    maximum = std::max(maximum, uint32_t(std::abs(int(actual[i]) - int(expected[frame][i]))));
                EXPECT_EQ(maximum, 0u) << "frame=" << frame;
            }
        }
        if (change == GiHistoryChange::LIGHTING && method == SceneGiMethod::VCT_PROBES) {
            light.intensity = 0;
            render({SetRenderLight{{runScene, {3, 1}}, light, 3}});
            const uint32_t sweep =
                (settings.gi.countX * settings.gi.countY * settings.gi.countZ + settings.gi.probesPerFrame - 1) / settings.gi.probesPerFrame;
            for (uint32_t frame = 1; frame < sweep; ++frame)
                render();
            ASSERT_TRUE(Pixels(sequence, runViewport));
            const size_t center = ((size / 2) * size + size / 2) * 4;
            EXPECT_LT(Pixels(sequence, runViewport)->bytes[center], 4);
            settings.gi.enabled = 0;
            render();
            for (const auto &event : events)
                if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence)
                    if (const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile))
                        for (const auto &interval : profile->intervals) {
                            EXPECT_FALSE(interval.label.starts_with("scene.gi."));
                            EXPECT_FALSE(interval.label.starts_with("scene.vct."));
                        }
            light.intensity     = 1;
            blocker.world.v[12] = 10;
            settings.gi.enabled = 1;
            render({SetRenderLight{{runScene, {3, 1}}, light, 4}, SetRenderTransform{{runScene, {2, 1}}, blocker.world, 3}});
            for (uint32_t frame = 1; frame < sweep; ++frame)
                render();
            ASSERT_TRUE(Pixels(sequence, runViewport));
            EXPECT_GT(Pixels(sequence, runViewport)->bytes[center], 8);
        }
        Submit(Packet({DestroyView{runView}, DestroyViewport{runViewport}, DestroyScene{runScene}}));
        Complete(sequence, 60s);
        events.clear();
    }
}


} // namespace sky::aurora::test