#include "SceneAssetFixtures.h"
#include "ShaderSourcesFixture.h"

#include <aurora/rdg/FrameBindings.h>
//
// Created on 2026/10/17.
//

#include "DepthSamplingFixture.h"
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
using namespace std::chrono_literals;

namespace {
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

    std::shared_ptr<IFrameGraphFeature> ExplicitPasses(API backend, bool missingBatch, bool fullscreenBatch = false)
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

    std::shared_ptr<IFrameGraphFeature> HeaderColor(RendererInfo info, bool shortRange = false)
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

    FrameExtensionPayload HeaderColorPayload(ViewportId output, Vector4 color)
    {
        FrameExtensionPayload payload;
        payload.feature = Name("header.color");
        payload.outputs = {output};
        const shared::OpaquePassParams params{RenderIdentityMatrix(), color};
        payload.bytes.resize(sizeof(params));
        std::memcpy(payload.bytes.data(), &params, sizeof(params));
        return payload;
    }

    std::shared_ptr<IFrameGraphFeature> SampledColor(RendererInfo info)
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
    struct FeatureCounters {
        uint32_t builds = 0, retired = 0, preparations = 0;
        bool     fail = false, failPreparation = false;
    };
    class CountingFeature final : public IFrameGraphFeature {
    public:
        explicit CountingFeature(std::shared_ptr<FeatureCounters> counters) : counters(std::move(counters))
        {
        }
        Name GetName() const override
        {
            return Name("count");
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &) override
        {
            ++counters->preparations;
            if (counters->failPreparation)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Injected preparation failure"};
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            ++counters->builds;
            if (counters->fail)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Injected feature failure"};
            return FrameOperationComplete{};
        }
        void OnRetired() override
        {
            ++counters->retired;
        }

    private:
        std::shared_ptr<FeatureCounters> counters;
    };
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

    RenderResourcePayload TsaaMotionMaterial(RendererInfo info, const RenderMeshData &mesh, bool skinned, Vector4 tint = {1, 1, 1, 1})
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

    RenderResourcePayload TsaaSkinnedMesh(RendererInfo info)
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
} // namespace

void RendererRuntimeTest::CheckGiLocalScale(SceneGiMethod method)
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

TEST_P(RendererRuntimeFeatureTest, ProbeEquivalentWorldGeometryAcrossLocalScales)
{
    CheckGiLocalScale(SceneGiMethod::PROBES);
}

TEST_P(RendererRuntimeFeatureTest, VctEquivalentWorldGeometryAcrossLocalScales)
{
    CheckGiLocalScale(SceneGiMethod::VCT);
}

TEST_P(RendererRuntimeFeatureTest, VctProbeCacheEquivalentWorldGeometryAcrossLocalScales)
{
    CheckGiLocalScale(SceneGiMethod::VCT_PROBES);
}

TEST_P(RendererRuntimeFeatureTest, DynamicGiOffscreenBounceLightAndOccluderChanges)
{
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
    auto packet = Scene();
    for (auto &command : packet->commands)
        if (auto *output = std::get_if<CreateViewport>(&command))
            output->desc.extent = {size, size};
    const auto capture = [&](const char *label, uint64_t frame) {
        if (!std::getenv("SKY_GI_CAPTURE"))
            return;
        const auto *pixels = Pixels(frame, viewport);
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
    packet->commands.emplace_back(receiver.Create({scene, {0, 1}}));
    packet->commands.emplace_back(bounce.Create({scene, {1, 1}}));
    packet->commands.emplace_back(blocker.Create({scene, {2, 1}}));
    packet->commands.emplace_back(CreateRenderEntity{{scene, {3, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    packet->commands.emplace_back(ResourceCpuReady{material(1301, {1, 1, 1, 1})});
    packet->commands.emplace_back(ResourceCpuReady{material(1302, {1, .02f, .02f, 1})});
    packet->commands.emplace_back(ResourceCpuReady{material(1303, {0, 0, 0, 1})});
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
    packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(packet));
    Complete(sequence, 60s);
    const auto render = [&] {
        auto frame = Packet();
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };
    render();
    const auto baseline = sequence;
    settings.gi.enabled = true;
    settings.gi.debug   = SceneGiDebug::INDIRECT_ONLY;
    render();
    const auto first = sequence;
    render();
    const auto second = sequence;
    ASSERT_TRUE(Pixels(baseline, viewport));
    ASSERT_TRUE(Pixels(first, viewport));
    ASSERT_TRUE(Pixels(second, viewport));
    const size_t center = ((size / 2) * size + size / 2) * 4;
    const int    red    = Pixels(second, viewport)->bytes[center];
    EXPECT_GT(red, Pixels(baseline, viewport)->bytes[center] + 8);
    EXPECT_LT(red, 250);
    EXPECT_GT(red, 4 * Pixels(second, viewport)->bytes[center + 1]);
    for (const auto &event : events)
        if (const auto *complete = std::get_if<FrameCompleted>(&event); complete && complete->sequence == second) {
            const auto *profile = std::get_if<FrameGpuProfile>(&complete->gpuProfile);
            ASSERT_TRUE(profile);
            for (const auto &interval : profile->intervals)
                if (interval.label.starts_with("scene.gi."))
                    RecordProperty(interval.label, std::to_string(interval.milliseconds));
        }
    RecordProperty("bounce_red", red);
    capture("baseline_rgba8", baseline);
    capture("bounce_rgba8", second);
    blocker.world.v[12] = 0;
    auto changed        = Packet({SetRenderTransform{{scene, {2, 1}}, blocker.world, 1}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_LT(Pixels(sequence, viewport)->bytes[center], std::max(3, red / 3));
    RecordProperty("occluded_red", int(Pixels(sequence, viewport)->bytes[center]));
    capture("occluded_rgba8", sequence);
    light.intensity     = 0;
    blocker.world.v[12] = 10;
    changed             = Packet({SetRenderLight{{scene, {3, 1}}, light, 1}, SetRenderTransform{{scene, {2, 1}}, blocker.world, 2}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});

    light.intensity = 1;
    const SceneId    otherScene{1, 1};
    const ViewId     otherView{1, 1};
    const ViewportId otherOutput{1, 1};
    changed =
        Packet({SetRenderLight{{scene, {3, 1}}, light, 2}, CreateScene{otherScene, {}}, CreateViewport{otherOutput, {.extent = {size, size}}},
                CreateView{otherView, {.scene = otherScene, .output = otherOutput}}, receiver.Create({otherScene, {0, 1}})});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), otherOutput, settings));
    changed->readbacks = {viewport, otherOutput};
    Submit(std::move(changed));
    Complete(sequence, 60s);
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[center], 8);
    Pixel(sequence, otherOutput, size / 2, size / 2, {0, 0, 0});

    settings.gi.enabled = false;
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(baseline, viewport)->bytes);
    settings.gi.enabled       = true;
    settings.gi.historyWeight = .99f;
    light.intensity           = 0;
    changed                   = Packet({SetRenderLight{{scene, {3, 1}}, light, 3}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});

    light.intensity      = 1;
    settings.gi.origin.x = 100;
    changed              = Packet({SetRenderLight{{scene, {3, 1}}, light, 4}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});

    settings.gi.origin         = {-.75f, -.75f, -.5f};
    settings.gi.probesPerFrame = 1;
    render();
    Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});
    settings.gi.probesPerFrame = 48;
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[center], 8);

    auto unsupported   = material(1304, {1, 0, 0, 1});
    auto customProgram = CompileHostRaster(renderer->GetInfo(), "#include <aurora/materials/Lit.slang>\n");
    ASSERT_TRUE(customProgram.vertex && customProgram.fragment);
    customProgram.depth  = program.depth;
    unsupported.material = TestSceneMaterial(customProgram, {1, 0, 0, 1});
    bounce.material      = {Key(1304), 1};
    changed              = Packet({ResourceCpuReady{std::move(unsupported)}, SetRenderMesh{{scene, {1, 1}}, bounce.MeshDesc(), 1}});
    bool rejected        = false;
    for (uint32_t attempt = 0; attempt < 3 && !rejected; ++attempt) {
        if (!changed)
            changed = Packet();
        changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        Submit(std::move(changed));
        ASSERT_TRUE(Until(
            [&] {
                return std::ranges::any_of(events, [&](const auto &event) {
                    const auto *failed    = std::get_if<RendererFailure>(&event);
                    const auto *completed = std::get_if<FrameCompleted>(&event);
                    return (failed && failed->packetSequence == sequence) || (completed && completed->sequence == sequence);
                });
            },
            60s));
        for (const auto &event : events)
            if (const auto *failed = std::get_if<RendererFailure>(&event); failed && failed->packetSequence == sequence) {
                EXPECT_NE(failed->error.message.find("uniform opaque Lit surface contract"), std::string::npos);
                rejected = true;
            }
    }
    ASSERT_TRUE(rejected);
    events.clear();
    bounce.material           = {Key(1302), 1};
    settings.gi.historyWeight = 0;
    changed                   = Packet({ResourceCpuReady{material(1302, {1, .02f, .02f, 1})}, SetRenderMesh{{scene, {1, 1}}, bounce.MeshDesc(), 2}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[center], 8);
    if (!std::getenv("SKY_GI_BENCHMARK"))
        return;

    struct GeometryProbe final : IFrameGraphFeature {
        std::atomic<uint32_t> triangles{0};
        std::atomic<float>    bounceX{0};
        Name                  GetName() const override
        {
            return Name("gi.benchmark.geometry");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &prepared) override
        {
            if (prepared.id != view)
                return FrameOperationComplete{};
            const auto &resolver = context.GetInputs().sceneGeometry;
            if (!resolver)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Benchmark requires scene geometry"};
            const auto resolved = resolver->Resolve(prepared.sceneGeometry);
            if (const auto *error = std::get_if<RendererError>(&resolved))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
            uint32_t count = 0;
            for (const auto &instance : std::get<std::vector<ResolvedSceneGeometry>>(resolved)) {
                count += instance.geometry->views[instance.instance.subMesh].numTris;
                if (instance.instance.entity.entity.index == 1)
                    bounceX.store(instance.instance.world.v[12]);
            }
            triangles.store(count);
            return FrameOperationComplete{};
        }
    };
    auto geometryProbe = std::make_shared<GeometryProbe>();
    changed            = Packet();
    changed->featureCommands.push_back(RegisterRenderFeature{{62, 1}, geometryProbe->GetName(), geometryProbe});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(changed));
    Complete(sequence, 60s);
    benchmarkPolling = true;

    settings.gi.historyWeight = 0;
    settings.gi.origin        = {-1.75f, -.75f, -.5f};
    settings.gi.countX = settings.gi.countZ = 8;
    settings.gi.countY                      = 4;
    settings.gi.raysPerProbe = settings.gi.probesPerFrame = 64;
    const auto grid                                       = [&](uint32_t subdivisions) {
        auto mesh     = Mesh();
        mesh.resource = Key(1400 + subdivisions);
        std::vector<Vector3>  positions;
        std::vector<uint32_t> indices;
        for (uint32_t y = 0; y <= subdivisions; ++y)
            for (uint32_t x = 0; x <= subdivisions; ++x)
                positions.push_back({-.8f + 1.6f * x / subdivisions, -.8f + 1.6f * y / subdivisions, 0});
        for (uint32_t y = 0; y < subdivisions; ++y)
            for (uint32_t x = 0; x < subdivisions; ++x) {
                const uint32_t a = y * (subdivisions + 1) + x, b = a + subdivisions + 1;
                indices.insert(indices.end(), {a, b, a + 1, a + 1, b, b + 1});
            }
        const uint64_t vertexBytes = positions.size() * sizeof(Vector3), indexBytes = indices.size() * sizeof(uint32_t);
        mesh.bytes.resize(vertexBytes + indexBytes);
        std::memcpy(mesh.bytes.data(), positions.data(), vertexBytes);
        std::memcpy(mesh.bytes.data() + vertexBytes, indices.data(), indexBytes);
        mesh.mesh = RenderMeshData{{{0, vertexBytes, sizeof(Vector3)}},
                                                                         {{0, 0, 0, Format::F_RGB32, "POSITION", 0}},
                                                                         {{vertexBytes, indexBytes, sky::aurora::IndexType::U32, {static_cast<uint32_t>(indices.size())}}}};
        return mesh;
    };
    uint64_t transformRevision = 10;
    for (const uint32_t subdivisions : {1u, 16u, 64u, 128u}) {
        auto mesh     = grid(subdivisions);
        receiver.mesh = bounce.mesh = blocker.mesh = {mesh.resource, 1};
        changed = Packet({ResourceCpuReady{std::move(mesh)}, SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), ++transformRevision},
                          SetRenderMesh{{scene, {1, 1}}, bounce.MeshDesc(), ++transformRevision},
                          SetRenderMesh{{scene, {2, 1}}, blocker.MeshDesc(), ++transformRevision}});
        changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        Submit(std::move(changed));
        Complete(sequence, 60s);
        for (uint32_t mode = 0; mode < (subdivisions == 64 ? 3u : 2u); ++mode) {
            const bool moving          = mode == 1;
            settings.gi.raysPerProbe   = mode == 2 ? 256 : 64;
            settings.gi.probesPerFrame = mode == 2 ? 256 : 64;
            std::vector<double> gpu, wall;
            for (uint32_t sample = 0; sample < 24; ++sample) {
                events.clear();
                auto frame = Packet();
                if (moving) {
                    bounce.world.v[12] = sample % 2 ? .05f : 0;
                    frame->commands.emplace_back(SetRenderTransform{{scene, {1, 1}}, bounce.world, ++transformRevision});
                }
                frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
                const auto start = std::chrono::steady_clock::now();
                Submit(std::move(frame));
                Complete(sequence, 60s);
                const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                ASSERT_EQ(geometryProbe->triangles.load(), subdivisions * subdivisions * 6);
                ASSERT_FLOAT_EQ(geometryProbe->bounceX.load(), bounce.world.v[12]);
                if (sample < 4)
                    continue;
                double   total     = 0;
                uint32_t intervals = 0;
                for (const auto &event : events)
                    if (const auto *complete = std::get_if<FrameCompleted>(&event); complete && complete->sequence == sequence) {
                        const auto *profile = std::get_if<FrameGpuProfile>(&complete->gpuProfile);
                        ASSERT_TRUE(profile);
                        for (const auto &interval : profile->intervals)
                            if (interval.label == "scene.gi.trace" || interval.label == "scene.gi.integrate") {
                                total += interval.milliseconds;
                                ++intervals;
                            }
                    }
                ASSERT_EQ(intervals, 2u);
                gpu.push_back(total);
                wall.push_back(elapsed);
            }
            std::ranges::sort(gpu);
            std::ranges::sort(wall);
            const std::string label = "bench_" + std::to_string(subdivisions * subdivisions * 6) +
                                      (moving      ? "_moving"
                                       : mode == 2 ? "_high"
                                                   : "_static");
            RecordProperty(label + "_gpu_median_ms", std::to_string(gpu[gpu.size() / 2]));
            RecordProperty(label + "_gpu_p95_ms", std::to_string(gpu[18]));
            RecordProperty(label + "_wall_median_ms", std::to_string(wall[wall.size() / 2]));
            RecordProperty(label + "_wall_p95_ms", std::to_string(wall[18]));
        }
    }
    benchmarkPolling = false;
}

TEST_P(RendererRuntimeFeatureTest, VctIncrementalMatchesFullRebuildAndRecoversAfterRejectedFrames)
{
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
    auto packet = Scene();
    for (auto &command : packet->commands)
        if (auto *output = std::get_if<CreateViewport>(&command))
            output->desc.extent = {size, size};
    const auto capture = [&](const char *label, uint64_t frame) {
        if (!std::getenv("SKY_GI_CAPTURE"))
            return;
        const auto *pixels = Pixels(frame, viewport);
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
    packet->commands.emplace_back(receiver.Create({scene, {0, 1}}));
    packet->commands.emplace_back(bounce.Create({scene, {1, 1}}));
    packet->commands.emplace_back(blocker.Create({scene, {2, 1}}));
    packet->commands.emplace_back(CreateRenderEntity{{scene, {3, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    packet->commands.emplace_back(ResourceCpuReady{material(1301, {1, 1, 1, 1})});
    packet->commands.emplace_back(ResourceCpuReady{material(1302, {1, .02f, .02f, 1})});
    packet->commands.emplace_back(ResourceCpuReady{material(1303, {0, 0, 0, 1})});
    SceneViewSettings settings;
    settings.gi.origin        = {-4, -4, -2};
    settings.gi.method        = SceneGiMethod::VCT;
    settings.gi.vctResolution = 32;
    settings.gi.spacing       = 1;
    settings.gi.countX = settings.gi.countY = 9;
    settings.gi.countZ                      = 5;
    settings.gi.raysPerProbe                = 256;
    settings.gi.probesPerFrame              = 48;
    settings.gi.maxDistance                 = 16;
    settings.gi.normalBias                  = .05f;
    settings.gi.historyWeight               = 0;
    packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(packet));
    Complete(sequence, 60s);
    const auto render = [&] {
        auto frame = Packet();
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };

    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    const auto baseline = Pixels(sequence, viewport)->bytes;
    settings.gi.enabled = true;
    settings.gi.debug   = SceneGiDebug::INDIRECT_ONLY;
    render();
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    const size_t center  = ((size / 2) * size + size / 2) * 4;
    const auto   initial = Pixels(sequence, viewport)->bytes;
    const int    red     = initial[center];
    EXPECT_GT(red, 8);
    EXPECT_GT(red, 3 * initial[center + 1]);
    RecordProperty("vct_bounce_red", red);
    capture("vct_bounce_rgba8", sequence);
    const auto reference = [&] {
        ASSERT_TRUE(Pixels(sequence, viewport));
        const auto incremental         = Pixels(sequence, viewport)->bytes;
        settings.gi.vctForceFullUpdate = 1;
        render();
        ASSERT_TRUE(Pixels(sequence, viewport));
        EXPECT_EQ(incremental, Pixels(sequence, viewport)->bytes);
        settings.gi.vctForceFullUpdate = 0;
    };
    reference();
    render();
    for (const auto &event : events)
        if (const auto *complete = std::get_if<FrameCompleted>(&event); complete && complete->sequence == sequence) {
            const auto *profile = std::get_if<FrameGpuProfile>(&complete->gpuProfile);
            ASSERT_TRUE(profile);
            for (const auto &interval : profile->intervals)
                EXPECT_FALSE(interval.label.starts_with("scene.vct."));
        }
    uint64_t   revision = 1;
    const auto move     = [&](float x) {
        blocker.world.v[12] = x;
        auto changed        = Packet({SetRenderTransform{{scene, {2, 1}}, blocker.world, revision++}});
        changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        changed->readbacks.push_back(viewport);
        Submit(std::move(changed));
        Complete(sequence, 60s);
    };
    move(0);
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_LT(Pixels(sequence, viewport)->bytes[center], std::max(3, red / 2));
    capture("vct_occluded_rgba8", sequence);
    reference();
    move(10);
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_EQ(initial, Pixels(sequence, viewport)->bytes);
    reference();
    move(0);
    auto removed = Packet({DestroyRenderEntity{{scene, {2, 1}}}});
    removed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    removed->readbacks.push_back(viewport);
    Submit(std::move(removed));
    Complete(sequence, 60s);
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_EQ(initial, Pixels(sequence, viewport)->bytes);
    reference();
    for (uint32_t fault = 0; fault < (info.backend == API::VULKAN ? 2u : 1u); ++fault) {
        light.intensity = 0;
        auto rejected   = Packet({SetRenderLight{{scene, {3, 1}}, light, revision++}});
        rejected->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        rejected->readbacks.push_back(viewport);
        events.clear();
        const auto waitFailure = [&] {
            ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }, 60s));
            EXPECT_FALSE(Pixels(sequence, viewport));
            EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
        };
        if (fault == 0) {
            EncodeFault injection(*Instance::Get()->GetDevice());
            Submit(std::move(rejected));
            waitFailure();
            EXPECT_TRUE(injection.triggered);
        } else {
            SubmitFault injection(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()));
            Submit(std::move(rejected));
            waitFailure();
            EXPECT_TRUE(injection.triggered);
        }
        events.clear();
        render();
        Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});
        reference();
        light.intensity = 1;
        auto restored   = Packet({SetRenderLight{{scene, {3, 1}}, light, revision++}});
        restored->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        restored->readbacks.push_back(viewport);
        Submit(std::move(restored));
        Complete(sequence, 60s);
        ASSERT_TRUE(Pixels(sequence, viewport));
        EXPECT_EQ(initial, Pixels(sequence, viewport)->bytes);
    }
    settings.gi.enabled = false;
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    // The original direct-only image remains the expected output after GI is disabled.
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, baseline);
    settings.gi.enabled = true;
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_EQ(initial, Pixels(sequence, viewport)->bytes);
    settings.gi.vctResolution = 64;
    render();
    reference();
    capture("vct64_bounce_rgba8", sequence);
    settings.gi.method         = SceneGiMethod::PROBES;
    settings.gi.probesPerFrame = 4096;
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    settings.gi.method = SceneGiMethod::VCT;
    render();
    reference();
    auto green      = material(1302, {.02f, 1, .02f, 1});
    green.resource  = Key(1302, 2);
    bounce.material = {green.resource, 1};
    auto recolored  = Packet({ResourceCpuReady{std::move(green)}, SetRenderMesh{{scene, {1, 1}}, bounce.MeshDesc(), revision++}});
    recolored->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(recolored));
    Complete(sequence, 60s);
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[center + 1], 3 * Pixels(sequence, viewport)->bytes[center]);
    reference();
    const auto greenImage  = Pixels(sequence, viewport)->bytes;
    auto       redMaterial = material(1305, {1, .02f, .02f, 1});
    auto       overlap     = bounce;
    overlap.material       = {redMaterial.resource, 1};
    auto added             = Packet({ResourceCpuReady{std::move(redMaterial)}, overlap.Create({scene, {4, 1}})});
    added->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(added));
    Complete(sequence, 60s);
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[center], 3 * Pixels(sequence, viewport)->bytes[center + 1]);
    reference();
    auto uncovered = Packet({DestroyRenderEntity{{scene, {4, 1}}}});
    uncovered->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(uncovered));
    Complete(sequence, 60s);
    render();
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_EQ(greenImage, Pixels(sequence, viewport)->bytes);
    reference();
    for (uint32_t scenario = 0; scenario < 4; ++scenario) {
        const bool meshRevision = scenario >= 2;
        if (meshRevision) {
            auto mesh     = Mesh();
            mesh.resource = Key(1201, scenario);
            for (size_t vertex = 0; vertex < 4; ++vertex) {
                float x;
                std::memcpy(&x, mesh.bytes.data() + vertex * 12, sizeof(float));
                x *= .6f;
                std::memcpy(mesh.bytes.data() + vertex * 12, &x, sizeof(float));
            }
            const auto readyKey = mesh.resource;
            events.clear();
            Submit(Packet({ResourceCpuReady{std::move(mesh)}}));
            Complete(sequence, 60s);
            ASSERT_TRUE(Until(
                [&] {
                    return std::ranges::any_of(events, [&](const auto &event) {
                        const auto *ready = std::get_if<ResourceStateChanged>(&event);
                        return ready && ready->resource == readyKey && ready->state == RenderResourceState::RESIDENT;
                    });
                },
                60s));
            bounce.mesh = {readyKey, 1};
        }
        std::vector<RenderCommand> rejectedCommands;
        if (meshRevision)
            rejectedCommands.emplace_back(SetRenderMesh{{scene, {1, 1}}, bounce.MeshDesc(), revision++});
        bounce.world.v[12] = scenario % 2 ? -.75f : .75f;
        rejectedCommands.emplace_back(SetRenderTransform{{scene, {1, 1}}, bounce.world, revision++});
        auto rejected = Packet(std::move(rejectedCommands));
        rejected->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        events.clear();
        const auto waitFailure = [&] {
            ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }, 60s));
            EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
        };
        if (scenario % 2 && info.backend == API::VULKAN) {
            SubmitFault injection(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()));
            Submit(std::move(rejected));
            waitFailure();
            EXPECT_TRUE(injection.triggered);
        } else {
            EncodeFault injection(*Instance::Get()->GetDevice());
            Submit(std::move(rejected));
            waitFailure();
            EXPECT_TRUE(injection.triggered);
        }
        events.clear();
        render();
        ASSERT_TRUE(Pixels(sequence, viewport));
        const auto retried = Pixels(sequence, viewport)->bytes;
        reference();
        settings.gi.enabled = false;
        render();
        settings.gi.enabled = true;
        render();
        ASSERT_TRUE(Pixels(sequence, viewport));
        EXPECT_EQ(retried, Pixels(sequence, viewport)->bytes) << "scenario=" << scenario;
    }
    std::array<std::vector<uint8_t>, 2> queuedReference;
    const auto                          enqueueBounce = [&](uint32_t position) {
        bounce.world.v[12] = position ? -.75f : .75f;
        auto frame         = Packet({SetRenderTransform{{scene, {1, 1}}, bounce.world, revision++}});
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        const auto frameSequence = sequence;
        Submit(std::move(frame));
        return frameSequence;
    };
    for (uint32_t position = 0; position < 2; ++position) {
        settings.gi.enabled = false;
        render();
        settings.gi.enabled = true;
        Complete(enqueueBounce(position), 60s);
        ASSERT_TRUE(Pixels(sequence, viewport));
        queuedReference[position] = Pixels(sequence, viewport)->bytes;
    }
    events.clear();
    std::vector<uint64_t> queued;
    for (uint32_t frame = 0; frame < 6; ++frame)
        queued.push_back(enqueueBounce(frame % 2));
    Complete(queued.back(), 60s);
    for (size_t i = 0; i < queued.size(); ++i) {
        Complete(queued[i], 60s);
        ASSERT_TRUE(Pixels(queued[i], viewport));
        EXPECT_EQ(queuedReference[i % 2], Pixels(queued[i], viewport)->bytes);
    }
}

TEST_P(RendererRuntimeFeatureTest, SceneGeometrySameVersionCpuRetryAfterBudgetRelease)
{
    Stop();
    events.clear();
    info.maxPendingResourceBytes = 4 * 1024 * 1024;
    Create();
    struct GeometryProbe final : IFrameGraphFeature {
        std::atomic<uint32_t> successes{0}, budgetFailures{0};
        Name                  GetName() const override
        {
            return Name("test.scene.geometry.retry");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &) override
        {
            const auto &inputs = context.GetInputs();
            if (!inputs.sceneGeometry || inputs.prepared->views.empty())
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Expected frozen scene geometry"};
            const auto result = inputs.sceneGeometry->Resolve(inputs.prepared->views.front().sceneGeometry);
            if (const auto *error = std::get_if<RendererError>(&result)) {
                if (error->code != RendererErrorCode::OUT_OF_MEMORY)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                ++budgetFailures;
            } else {
                const auto &instances = std::get<std::vector<ResolvedSceneGeometry>>(result);
                if (instances.empty())
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Expected a retained mesh"};
                ++successes;
            }
            return FrameOperationComplete{};
        }
    };
    auto probe      = std::make_shared<GeometryProbe>();
    auto filler     = Mesh();
    filler.resource = Key(1209);
    filler.bytes.resize(2 * 1024 * 1024);
    auto mesh = Mesh();
    mesh.bytes.resize(2 * 1024 * 1024);
    auto initial = Scene();
    initial->featureCommands.emplace_back(RegisterRenderFeature{{62, 1}, probe->GetName(), probe});
    TestEntity entity;
    entity.mesh     = {filler.resource, 1};
    entity.material = {Key(1202), 1};
    initial->commands.emplace_back(entity.Create({scene, {1, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{std::move(filler)});
    initial->commands.emplace_back(ResourceCpuReady{Material()});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    const auto render = [&](std::unique_ptr<FramePacket> frame, bool inspect = true) {
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {}));
        if (inspect) {
            FrameExtensionPayload payload;
            payload.feature              = probe->GetName();
            payload.outputs              = {viewport};
            payload.requireSceneGeometry = true;
            frame->extensions.push_back(std::move(payload));
        }
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };
    entity.mesh = {mesh.resource, 1};
    render(Packet({ResourceCpuReady{mesh}, entity.Create({scene, {0, 1}})}));
    ASSERT_GT(probe->budgetFailures.load(), 0u);
    ASSERT_EQ(probe->successes.load(), 0u);
    auto release = Packet({DestroyRenderEntity{{scene, {1, 1}}}});
    release->releasedResources.push_back(Key(1209));
    render(std::move(release), false);
    render(Packet(), false);
    render(Packet({ResourceCpuReady{mesh}}));
    EXPECT_EQ(probe->successes.load(), 1u);
    render(Packet());
    EXPECT_EQ(probe->successes.load(), 2u);
}

TEST_P(RendererRuntimeFeatureTest, VctLargeOriginIncrementalMatchesFullRebuild)
{
    constexpr uint32_t  size = 64;
    ShaderCompilerSlang compiler;
    auto               *previous = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    struct RestoreCompiler {
        IShaderCompiler *previous;
        ~RestoreCompiler()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } restore{previous};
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
    std::vector<RenderResourcePayload> materials;
    for (uint32_t i = 0; i < 2; ++i) {
        RenderResourcePayload material;
        material.resource = Key(1301 + i);
        material.format   = Name("runtime-material");
        material.material = TestSceneMaterial(program, i ? Vector4{1, .02f, .02f, 1} : Vector4{1, 1, 1, 1});
        materials.push_back(material);
        packet->commands.emplace_back(ResourceCpuReady{std::move(material)});
    }
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    Submit(std::move(packet));
    Complete(sequence, 60s);
    uint64_t          revision       = 1;
    uint32_t          nextGeneration = 1;
    SceneViewSettings settings;
    settings.gi.enabled = 1;
    settings.gi.method  = SceneGiMethod::VCT;
    settings.gi.debug   = SceneGiDebug::INDIRECT_ONLY;
    settings.gi.spacing = .05f;
    settings.gi.countX = settings.gi.countY = settings.gi.countZ = 2;
    settings.gi.normalBias                                       = .008f;
    settings.gi.maxDistance                                      = 1;
    const auto render                                            = [&](std::vector<RenderCommand> commands = {}) {
        auto frame = Packet(std::move(commands));
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };
    uint32_t   comparison = 0;
    const auto compare    = [&] {
        ASSERT_TRUE(Pixels(sequence, viewport));
        const auto incremental         = Pixels(sequence, viewport)->bytes;
        settings.gi.vctForceFullUpdate = 1;
        render();
        ASSERT_TRUE(Pixels(sequence, viewport));
        const auto &full = Pixels(sequence, viewport)->bytes;
        ASSERT_EQ(incremental.size(), full.size());
        uint32_t maximum = 0;
        for (size_t i = 0; i < full.size(); ++i)
            maximum = std::max(maximum, uint32_t(std::abs(int(incremental[i]) - int(full[i]))));
        RecordProperty("large_origin_comparison_" + std::to_string(comparison++) + "_max_error", int(maximum));
        EXPECT_EQ(maximum, 0u);
        settings.gi.vctForceFullUpdate = 0;
    };
    for (const float origin : {-100000.f, 100000.f}) {
        for (const uint32_t resolution : {32u, 64u}) {
            SCOPED_TRACE(origin);
            SCOPED_TRACE(resolution);
            settings.gi.origin        = {-.025f, -.025f, origin};
            settings.gi.vctResolution = resolution;
            ViewDesc camera;
            camera.scene           = scene;
            camera.output          = viewport;
            camera.projection.v[0] = camera.projection.v[5] = 40;
            camera.view.v[14]                               = -origin - .0390625f;
            camera.cameraPosition                           = {0, 0, origin - .1f};
            TestEntity receiver;
            receiver.mesh       = {Key(1201), 1};
            receiver.material   = {Key(1301), 1};
            receiver.world.v[0] = receiver.world.v[5] = .025f;
            receiver.world.v[14]                      = origin + .046875f;
            auto bounce                               = receiver;
            bounce.material                           = {Key(1302), 1};
            bounce.world.v[0] = bounce.world.v[5] = -.025f;
            bounce.world.v[10]                    = -1;
            bounce.world.v[14]                    = origin + .0234375f;
            RenderLightDesc light{{1, 1, 1}, 4, 0, RenderLightKind::DIRECTIONAL, {-1, 0, -.25f}};
            const uint32_t generation = nextGeneration++;
            render({ResourceCpuReady{Mesh()}, ResourceCpuReady{materials[0]}, ResourceCpuReady{materials[1]}, UpdateView{view, camera, revision++},
                    receiver.Create({scene, {0, generation}}), bounce.Create({scene, {1, generation}}),
                    CreateRenderEntity{{scene, {2, generation}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light}});
            render();
            ASSERT_TRUE(Pixels(sequence, viewport));
            const size_t center = ((size / 2) * size + size / 2) * 4;
            RecordProperty("large_origin_case_" + std::to_string(generation) + "_red", int(Pixels(sequence, viewport)->bytes[center]));
            EXPECT_GT(Pixels(sequence, viewport)->bytes[center], 8);
            compare();
            bounce.world.v[14] += .0078125f;
            render({SetRenderTransform{{scene, {1, generation}}, bounce.world, revision++}});
            compare();
            render({DestroyRenderEntity{{scene, {1, generation}}}});
            compare();
            Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});
            render({DestroyRenderEntity{{scene, {0, generation}}}, DestroyRenderEntity{{scene, {2, generation}}}});
        }
    }
}

TEST_P(RendererRuntimeFeatureTest, ProbeHistoryRejectedFrameMatchesSkippedSubmission)
{
    CheckGiRejectedHistory(SceneGiMethod::PROBES);
}

TEST_P(RendererRuntimeFeatureTest, VctProbeCacheRejectedFrameAndRefreshRecovery)
{
    CheckGiRejectedHistory(SceneGiMethod::VCT_PROBES);
}

TEST_P(RendererRuntimeFeatureTest, ProbeRejectedSettingsRollbackPreservesAcceptedHistory)
{
    for (const auto change : {GiHistoryChange::DISABLE, GiHistoryChange::LAYOUT})
        CheckGiRejectedHistory(SceneGiMethod::PROBES, change);
}

TEST_P(RendererRuntimeFeatureTest, VctProbeCacheRejectedSettingsRollbackPreservesAcceptedHistory)
{
    for (const auto change : {GiHistoryChange::DISABLE, GiHistoryChange::LAYOUT, GiHistoryChange::RESOLUTION})
        CheckGiRejectedHistory(SceneGiMethod::VCT_PROBES, change);
}

TEST_P(RendererRuntimeFeatureTest, VctRejectedSettingsRollbackPreservesAcceptedHistory)
{
    for (const auto change : {GiHistoryChange::DISABLE, GiHistoryChange::LAYOUT, GiHistoryChange::RESOLUTION})
        CheckGiRejectedHistory(SceneGiMethod::VCT, change);
}

void RendererRuntimeTest::CheckGiRejectedHistory(SceneGiMethod method, GiHistoryChange change)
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

TEST_P(RendererRuntimeBenchmarkTest, SponzaVctComparisonBenchmark)
{
    const char *fixture     = std::getenv("SKY_GI_SPONZA_FILE");
    const char *destination = std::getenv("SKY_GI_SPONZA_OUTPUT");
    if (!fixture || !destination)
        GTEST_SKIP() << "Set Sponza fixture and output paths to run the comparison";
    Stop();
    events.clear();
    info.gpuProfiling     = true;
    info.enableValidation = std::getenv("SKY_GI_BENCH_VALIDATION") != nullptr;
    Create();
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    struct RestoreCompiler {
        IShaderCompiler *previous;
        ~RestoreCompiler()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } restore{previousCompiler};
    auto compiled = CompileShaderTechnique(*TestShaderSources(), renderer->GetInfo().backend,
                                           {.vertex   = {.relativePath = "aurora/materials/Lit.slang", .entry = "VSMain"},
                                            .fragment = {.relativePath = "aurora/materials/Lit.slang", .entry = "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto program              = std::get<RenderTechniqueData>(compiled);
    program.depth             = {.test = true, .write = true};
    auto               packet = Scene();
    constexpr uint32_t width = 1280, height = 720;
    ViewDesc           camera;
    camera.scene          = scene;
    camera.output         = viewport;
    camera.cameraPosition = {10, 1.8f, 0};
    const float inverse   = 1.f / std::sqrt(1.01f);
    Matrix4     cameraWorld{{0, 0, -1, 0}, {.1f * inverse, inverse, 0, 0}, {inverse, -.1f * inverse, 0, 0}, {10, 1.8f, 0, 1}};
    camera.view       = cameraWorld.Inverse();
    camera.projection = MakePerspective(1.047197551f, float(width) / height, .1f, 100);
    for (auto &command : packet->commands) {
        if (auto *output = std::get_if<CreateViewport>(&command))
            output->desc.extent = {width, height};
        if (auto *view = std::get_if<CreateView>(&command))
            view->desc = camera;
    }
    std::ifstream input(fixture, std::ios::binary);
    ASSERT_TRUE(input);
    uint32_t magic = 0, count = 0, triangles = 0;
    input.read(reinterpret_cast<char *>(&magic), 4);
    input.read(reinterpret_cast<char *>(&count), 4);
    ASSERT_EQ(magic, 0x31494753u);
    ASSERT_EQ(count, 25u);
    const bool                           meshOnly = std::getenv("SKY_GI_SPONZA_MESH_ONLY") != nullptr;
    std::optional<RenderResourcePayload> revisionMesh;
    std::vector<TestEntity>              entities;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t vertices = 0, indices = 0;
        input.read(reinterpret_cast<char *>(&vertices), 4);
        input.read(reinterpret_cast<char *>(&indices), 4);
        ASSERT_LT(vertices, 1000000u);
        ASSERT_LT(indices, 1572864u);
        ASSERT_EQ(indices % 3, 0u);
        RenderResourcePayload mesh;
        mesh.resource     = Key(2000 + i);
        mesh.format       = Name("runtime-mesh");
        const uint64_t vb = uint64_t(vertices) * sizeof(Vector3), ib = uint64_t(indices) * 4;
        mesh.bytes.resize(vb + ib);
        input.read(reinterpret_cast<char *>(mesh.bytes.data()), mesh.bytes.size());
        ASSERT_TRUE(input);
        mesh.mesh = RenderMeshData{
            {{0, vb, sizeof(Vector3)}}, {{0, 0, 0, Format::F_RGB32, "POSITION", 0}}, {{vb, ib, sky::aurora::IndexType::U32, {indices}}}};
        AABB bounds;
        for (uint32_t v = 0; v < vertices; ++v) {
            Vector3 point;
            std::memcpy(&point, mesh.bytes.data() + size_t(v) * sizeof(Vector3), sizeof(point));
            if (v == 0)
                bounds = {point, point};
            else
                for (uint32_t axis = 0; axis < 3; ++axis) {
                    bounds.min.v[axis] = std::min(bounds.min.v[axis], point.v[axis]);
                    bounds.max.v[axis] = std::max(bounds.max.v[axis], point.v[axis]);
                }
        }
        mesh.metadata.bounds = bounds;
        if (meshOnly && i == 0)
            revisionMesh = mesh;
        Vector4 tint{.58f, .50f, .38f, 1};
        if (i == 3)
            tint = {.08f, .22f, .045f, 1};
        if (i >= 13 && i <= 16 && i != 14)
            tint = {.42f, .25f, .12f, 1};
        if (i >= 18 && i <= 23)
            tint = {.55f, .055f, .025f, 1};
        if (i == 18)
            tint = {.10f, .38f, .13f, 1};
        if (i == 20)
            tint = {.08f, .15f, .42f, 1};
        if (i == 23)
            tint = {.12f, .32f, .10f, 1};
        if (i == 24)
            tint = {.24f, .13f, .07f, 1};
        RenderResourcePayload material;
        material.resource = Key(2100 + i);
        material.format   = Name("runtime-material");
        material.material = TestSceneMaterial(program, tint);
        TestEntity entity;
        entity.mesh       = {mesh.resource, 1};
        entity.material   = {material.resource, 1};
        entity.castShadow = entity.receiveShadow = true;
        entities.push_back(entity);
        packet->commands.emplace_back(entity.Create({scene, {i, 1}}));
        packet->commands.emplace_back(ResourceCpuReady{std::move(mesh)});
        packet->commands.emplace_back(ResourceCpuReady{std::move(material)});
        triangles += indices / 3;
    }
    ASSERT_EQ(triangles, 262241u);
    RenderLightDesc light{{1, .94f, .84f}, 2, 0, RenderLightKind::DIRECTIONAL, {.45f, -1, .3f}, 0, .785398f, true};
    packet->commands.emplace_back(CreateRenderEntity{{scene, {25, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
    auto movingMesh     = Mesh();
    movingMesh.resource = Key(2200);
    TestEntity blocker;
    blocker.mesh        = {movingMesh.resource, 1};
    blocker.material    = {Key(2105), 1};
    blocker.world.v[13] = 2;
    packet->commands.emplace_back(ResourceCpuReady{std::move(movingMesh)});
    packet->commands.emplace_back(blocker.Create({scene, {26, 1}}));
    SceneViewSettings settings;
    settings.hdr                  = 1;
    settings.exposure             = 1;
    settings.toneMap              = RenderToneMapMode::ACES_FITTED;
    settings.environmentIntensity = 0;
    settings.gi.origin            = {-14, -1.5f, -6};
    settings.gi.spacing           = 1.5f;
    settings.gi.countX            = 20;
    settings.gi.countY            = 11;
    settings.gi.countZ            = 10;
    settings.gi.raysPerProbe      = 64;
    settings.gi.probesPerFrame    = 128;
    settings.gi.maxDistance       = 40;
    settings.gi.normalBias        = .12f;
    settings.gi.historyWeight     = .85f;
    packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(packet));
    Complete(sequence, 60s);
    ASSERT_TRUE(Until(
        [&] {
            return std::count_if(events.begin(), events.end(), [](const auto &e) {
                       const auto *r = std::get_if<ResourceStateChanged>(&e);
                       return r && r->state == RenderResourceState::RESIDENT;
                   }) >= 51;
        },
        60s));
    benchmarkPolling    = true;
    uint64_t   revision = 10;
    const auto render   = [&](std::vector<RenderCommand> commands = {}, bool capture = false) {
        events.clear();
        auto frame = Packet(std::move(commands));
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        if (capture)
            frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };
    const auto save = [&](const std::string &name) {
        render({}, true);
        const auto *pixels = Pixels(sequence, viewport);
        ASSERT_TRUE(pixels);
        std::ofstream file(std::filesystem::path(destination) / (name + ".ppm"), std::ios::binary);
        ASSERT_TRUE(file);
        file << "P6\n" << width << " " << height << "\n255\n";
        for (size_t i = 0; i < pixels->bytes.size(); i += 4)
            file.write(reinterpret_cast<const char *>(pixels->bytes.data() + i), 3);
    };
    if (const char *attribution = std::getenv("SKY_GI_ATTRIBUTION_PAIRS")) {
        const uint32_t pairs = static_cast<uint32_t>(std::strtoul(attribution, nullptr, 10));
        ASSERT_GE(pairs, 1u);
        ASSERT_LE(pairs, 100u);
        const char *method = std::getenv("SKY_GI_ATTRIBUTION_METHOD");
        ASSERT_TRUE(!method || std::strcmp(method, "vct") == 0 || std::strcmp(method, "probes") == 0 || std::strcmp(method, "vct-probes") == 0);
        settings.gi.method        = method && std::strcmp(method, "probes") == 0       ? SceneGiMethod::PROBES
                                    : method && std::strcmp(method, "vct-probes") == 0 ? SceneGiMethod::VCT_PROBES
                                                                                       : SceneGiMethod::VCT;
        settings.gi.vctResolution = 64;
        settings.gi.vctConeCount  = 4;
        const char    *warmupText = std::getenv("SKY_GI_ATTRIBUTION_WARMUP");
        const uint32_t warmup     = warmupText ? static_cast<uint32_t>(std::strtoul(warmupText, nullptr, 10)) : 64;
        ASSERT_LE(warmup, 4096u);
        settings.gi.enabled = true;
        for (uint32_t i = 0; i < warmup; ++i)
            render();
        struct Times {
            uint64_t sequence = 0, begin = 0, end = 0;
            double   total = 0, opaque = 0, voxelize = 0, relight = 0, filter = 0, upload = 0, repack = 0;
            double   trace = 0, irradiance = 0, visibility = 0, cache = 0;
            uint32_t uploadCopies = 0, repackCopies = 0;
        };
        const auto collect = [&] {
            Times result;
            result.sequence = sequence;
            for (const auto &event : events)
                if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence) {
                    const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile);
                    EXPECT_TRUE(profile);
                    if (!profile)
                        return result;
                    result.total = profile->totalMilliseconds;
                    for (const auto &interval : profile->intervals) {
                        if (interval.label == "scene.opaque")
                            result.opaque += interval.milliseconds;
                        if (interval.label == "scene.vct.voxelize")
                            result.voxelize += interval.milliseconds;
                        if (interval.label == "scene.vct.relight")
                            result.relight += interval.milliseconds;
                        if (interval.label == "scene.vct.filter")
                            result.filter += interval.milliseconds;
                        if (interval.label == "scene.gi.trace")
                            result.trace += interval.milliseconds;
                        if (interval.label == "scene.gi.cache")
                            result.cache += interval.milliseconds;
                        if (interval.label == "scene.gi.integrate")
                            result.irradiance += interval.milliseconds;
                        if (interval.label == "scene.gi.upload") {
                            result.upload += interval.milliseconds;
                            ++result.uploadCopies;
                        }
                        if (interval.label == "scene.gi.repack") {
                            result.repack += interval.milliseconds;
                            ++result.repackCopies;
                        }
                    }
                }
            return result;
        };
        const auto wallTime = [] {
            return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
        };
        const auto print = [&](const char *mode, int32_t pair, const char *state, const Times &t) {
            std::printf("GI_ATTR mode=%s pair=%d state=%s sequence=%llu begin_ms=%llu end_ms=%llu total_ms=%.6f opaque_ms=%.6f "
                        "voxelize_ms=%.6f relight_ms=%.6f filter_ms=%.6f upload_ms=%.6f repack_ms=%.6f upload_copies=%u repack_copies=%u "
                        "trace_ms=%.6f irradiance_ms=%.6f visibility_ms=%.6f cache_ms=%.6f\n",
                        mode, pair, state, t.sequence, t.begin, t.end, t.total, t.opaque, t.voxelize, t.relight, t.filter, t.upload, t.repack,
                        t.uploadCopies, t.repackCopies, t.trace, t.irradiance, t.visibility, t.cache);
        };
        const auto change = [&](uint32_t mode, bool target) {
            blocker.world.v[12]     = mode == 1 && target ? .3f : 0;
            entities[0].world.v[12] = mode == 2 && target ? .05f : 0;
            light.direction.x       = mode == 3 && target ? .5f : .45f;
            return std::vector<RenderCommand>{SetRenderTransform{{scene, {26, 1}}, blocker.world, ++revision},
                                              SetRenderTransform{{scene, {0, 1}}, entities[0].world, ++revision},
                                              SetRenderLight{{scene, {25, 1}}, light, ++revision}};
        };
        const char        *modes[]{"static", "small-motion", "mesh-motion", "light"};
        const char        *states[]{"on", "no-sampling", "off"};
        constexpr uint32_t orders[6][3]{{0, 1, 2}, {2, 1, 0}, {1, 0, 2}, {2, 0, 1}, {0, 2, 1}, {1, 2, 0}};
        for (uint32_t mode = 0; mode < 4; ++mode) {
            std::array<std::vector<uint8_t>, 3> images;
            for (int32_t pair = -2; pair < int32_t(pairs); ++pair) {
                for (uint32_t state : orders[(pair + 2) % 6]) {
                    // Each state follows the same cold warmup; only the subsequent warm frame is compared.
                    settings.gi.enabled = false;
                    render(change(mode, false));
                    settings.gi.enabled  = true;
                    settings.gi.strength = 1;
                    // Initialize the complete probe volume, then measure the ordinary 128-probe budget.
                    if (settings.gi.method != SceneGiMethod::VCT)
                        settings.gi.probesPerFrame = 4096;
                    render();
                    settings.gi.probesPerFrame = 128;
                    if (pair == 0 && state == 0) {
                        const auto cold = collect();
                        print(modes[mode], pair, "cold", cold);
                        EXPECT_GT(cold.uploadCopies, 0u);
                    }
                    settings.gi.enabled  = state != 2;
                    settings.gi.strength = state == 1 ? 0.f : 1.f;
                    const auto begin     = wallTime();
                    render(change(mode, true));
                    auto timing  = collect();
                    timing.begin = begin;
                    timing.end   = wallTime();
                    if (pair >= 0)
                        print(modes[mode], pair, states[state], timing);
                    const bool moved = mode == 1 || mode == 2;
                    EXPECT_EQ(timing.uploadCopies, state != 2 && moved ? 2u : 0u);
                    EXPECT_EQ(timing.repackCopies, 0u);
                    if (state == 2) {
                        EXPECT_EQ(timing.voxelize, 0);
                        EXPECT_EQ(timing.relight, 0);
                        EXPECT_EQ(timing.filter, 0);
                        EXPECT_EQ(timing.trace, 0);
                        EXPECT_EQ(timing.cache, 0);
                        EXPECT_EQ(timing.irradiance, 0);
                        EXPECT_EQ(timing.visibility, 0);
                    }
                    if (pair == 0) {
                        render({}, true);
                        ASSERT_TRUE(Pixels(sequence, viewport));
                        images[state] = Pixels(sequence, viewport)->bytes;
                    }
                }
                if (pair == 0) {
                    EXPECT_EQ(images[1], images[2]) << modes[mode];
                    EXPECT_NE(images[0], images[2]) << modes[mode];
                }
            }
        }
        benchmarkPolling = false;
        return;
    }
    for (uint32_t method = 0; method < (meshOnly ? 0u : 7u); ++method) {
        settings.gi.enabled       = method != 0;
        settings.gi.method        = method < 2 ? SceneGiMethod::PROBES : method == 6 ? SceneGiMethod::VCT_PROBES : SceneGiMethod::VCT;
        settings.gi.vctResolution = method < 4 ? 32 : 64;
        settings.gi.vctConeCount  = method % 2 ? 7 : 4;
        const char       *names[]{"off", "probes", "vct32", "vct32-7", "vct64", "vct64-7", "vct-probes"};
        const std::string prefix = names[method];
        for (uint32_t warmup = 0; warmup < (settings.gi.method != SceneGiMethod::VCT ? 512u : 24u); ++warmup)
            render();
        save(prefix);
        if (method != 0) {
            settings.gi.debug = SceneGiDebug::INDIRECT_ONLY;
            save(prefix + "-indirect");
            settings.gi.debug = SceneGiDebug::COMPOSITE;
        }
        for (uint32_t mode = 0; mode < (method == 0 ? 1u : 5u); ++mode) {
            settings.gi.vctForceFullUpdate = method >= 2 && mode == 4;
            const char *modeName           = mode == 0   ? "static"
                                             : mode == 1 ? "small-motion"
                                             : mode == 2 ? "mesh-motion"
                                             : mode == 3 ? "light"
                                                         : "full-small-motion";
            for (uint32_t sample = 0; sample < 28; ++sample) {
                std::vector<RenderCommand> commands;
                if (mode == 1 || mode == 4) {
                    blocker.world.v[12] = sample % 2 ? .3f : 0;
                    commands.emplace_back(SetRenderTransform{{scene, {26, 1}}, blocker.world, ++revision});
                }
                if (mode == 2) {
                    entities[0].world.v[12] = sample % 2 ? .05f : 0;
                    commands.emplace_back(SetRenderTransform{{scene, {0, 1}}, entities[0].world, ++revision});
                }
                if (mode == 3) {
                    light.direction.x = sample % 2 ? .5f : .45f;
                    commands.emplace_back(SetRenderLight{{scene, {25, 1}}, light, ++revision});
                }
                const auto started = std::chrono::steady_clock::now();
                render(std::move(commands));
                const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
                if (sample < 8)
                    continue;
                double total = 0, update = 0, opaque = 0, voxelize = 0, relight = 0, filter = 0;
                for (const auto &event : events)
                    if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence) {
                        const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile);
                        ASSERT_TRUE(profile);
                        for (const auto &interval : profile->intervals) {
                            total = profile->totalMilliseconds;
                            if ((interval.label.starts_with("scene.gi.") && interval.label != "scene.gi.upload" &&
                                 interval.label != "scene.gi.repack") ||
                                interval.label.starts_with("scene.vct."))
                                update += interval.milliseconds;
                            if (interval.label == "scene.vct.voxelize")
                                voxelize += interval.milliseconds;
                            if (interval.label == "scene.vct.relight")
                                relight += interval.milliseconds;
                            if (interval.label == "scene.vct.filter")
                                filter += interval.milliseconds;
                            if (interval.label == "scene.opaque")
                                opaque += interval.milliseconds;
                        }
                    }
                std::printf("SPONZA_VCT method=%s mode=%s sample=%u sequence=%llu total_ms=%.4f update_ms=%.4f opaque_ms=%.4f voxelize_ms=%.4f "
                            "relight_ms=%.4f "
                            "filter_ms=%.4f wall_ms=%.4f\n",
                            prefix.c_str(), modeName, sample - 8, sequence, total, update, opaque, voxelize, relight, filter, wall);
            }
            if (settings.gi.method == SceneGiMethod::VCT && (mode == 1 || mode == 2)) {
                render({}, true);
                ASSERT_TRUE(Pixels(sequence, viewport));
                const auto incremental         = Pixels(sequence, viewport)->bytes;
                settings.gi.vctForceFullUpdate = 1;
                render({}, true);
                ASSERT_TRUE(Pixels(sequence, viewport));
                EXPECT_EQ(incremental, Pixels(sequence, viewport)->bytes) << prefix << " " << modeName;
                settings.gi.vctForceFullUpdate = 0;
            }
        }
        settings.gi.vctForceFullUpdate = 0;
        blocker.world.v[12] = entities[0].world.v[12] = 0;
        light.direction.x                             = .45f;
        render({SetRenderTransform{{scene, {26, 1}}, blocker.world, ++revision}, SetRenderTransform{{scene, {0, 1}}, entities[0].world, ++revision},
                SetRenderLight{{scene, {25, 1}}, light, ++revision}});
        if (settings.gi.method == SceneGiMethod::VCT_PROBES) {
            settings.gi.debug = SceneGiDebug::INDIRECT_ONLY;
            light.intensity   = 0;
            render({SetRenderLight{{scene, {25, 1}}, light, ++revision}});
            save("vct-probes-light-off-frame2");
            const uint32_t sweep =
                (settings.gi.countX * settings.gi.countY * settings.gi.countZ + settings.gi.probesPerFrame - 1) / settings.gi.probesPerFrame;
            for (uint32_t frame = 2; frame < sweep - 1; ++frame)
                render();
            save("vct-probes-light-off-converged");
            ASSERT_TRUE(Pixels(sequence, viewport));
            const auto dark      = Pixels(sequence, viewport)->bytes;
            settings.gi.strength = 0;
            render({}, true);
            ASSERT_TRUE(Pixels(sequence, viewport));
            EXPECT_EQ(dark, Pixels(sequence, viewport)->bytes);
            settings.gi.strength = 1;
            light.intensity      = 2;
            render({SetRenderLight{{scene, {25, 1}}, light, ++revision}});
            for (uint32_t frame = 1; frame < sweep - 1; ++frame)
                render();
            save("vct-probes-light-on-converged");
            ASSERT_TRUE(Pixels(sequence, viewport));
            EXPECT_NE(dark, Pixels(sequence, viewport)->bytes);
            std::printf("SPONZA_CACHE_REFRESH probes=%u budget=%u accepted_frames=%u\n", settings.gi.countX * settings.gi.countY * settings.gi.countZ,
                        settings.gi.probesPerFrame, sweep);
            settings.gi.debug = SceneGiDebug::COMPOSITE;
        }
    }
    settings.gi.enabled = true;
    settings.gi.method  = SceneGiMethod::VCT;
    if (!meshOnly)
        for (uint32_t resolution : {32u, 64u}) {
            settings.gi.vctResolution = resolution;
            for (uint32_t pair = 0; pair < 38; ++pair) {
                for (uint32_t side = 0; side < 2; ++side) {
                    settings.gi.vctConeCount = (pair + side) % 2 ? 7 : 4;
                    render();
                    if (pair < 8)
                        continue;
                    double total = 0, opaque = 0;
                    for (const auto &event : events)
                        if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence) {
                            const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile);
                            ASSERT_TRUE(profile);
                            total = profile->totalMilliseconds;
                            for (const auto &interval : profile->intervals) {
                                if (interval.label == "scene.opaque")
                                    opaque += interval.milliseconds;
                                EXPECT_FALSE(interval.label.starts_with("scene.vct."));
                            }
                        }
                    std::printf("SPONZA_VCT_PAIR resolution=%u pair=%u cones=%u total_ms=%.4f opaque_ms=%.4f\n", resolution, pair - 8,
                                settings.gi.vctConeCount, total, opaque);
                }
            }
        }
    if (meshOnly) {
        settings.gi.vctResolution = 64;
        settings.gi.vctConeCount  = 4;
        render();
        for (uint32_t sample = 0; sample < 4; ++sample) {
            auto mesh         = *revisionMesh;
            mesh.resource     = Key(2000, sample + 2);
            const float shift = sample % 2 ? -.05f : .05f;
            for (size_t offset = 0; offset < mesh.mesh->streams[0].size; offset += sizeof(Vector3)) {
                float x;
                std::memcpy(&x, mesh.bytes.data() + offset, sizeof(float));
                x += shift;
                std::memcpy(mesh.bytes.data() + offset, &x, sizeof(float));
            }
            mesh.metadata.bounds->min.x += shift;
            mesh.metadata.bounds->max.x += shift;
            const auto readyKey = mesh.resource;
            render({ResourceCpuReady{std::move(mesh)}});
            ASSERT_TRUE(Until(
                [&] {
                    return std::ranges::any_of(events, [&](const auto &event) {
                        const auto *ready = std::get_if<ResourceStateChanged>(&event);
                        return ready && ready->resource == readyKey && ready->state == RenderResourceState::RESIDENT;
                    });
                },
                60s));
            entities[0].mesh   = {readyKey, 1};
            const auto started = std::chrono::steady_clock::now();
            render({SetRenderMesh{{scene, {0, 1}}, entities[0].MeshDesc(), ++revision}}, true);
            const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
            ASSERT_TRUE(Pixels(sequence, viewport));
            const auto updated = Pixels(sequence, viewport)->bytes;
            double     upload = 0, repack = 0;
            uint32_t   uploadCopies = 0, repackCopies = 0;
            for (const auto &event : events)
                if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence) {
                    const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile);
                    ASSERT_TRUE(profile);
                    for (const auto &interval : profile->intervals) {
                        if (interval.label == "scene.gi.upload") {
                            upload += interval.milliseconds;
                            ++uploadCopies;
                        }
                        if (interval.label == "scene.gi.repack") {
                            repack += interval.milliseconds;
                            ++repackCopies;
                        }
                    }
                }
            EXPECT_GT(uploadCopies, 0u);
            EXPECT_GT(repackCopies, 0u);
            std::printf("SPONZA_VCT_MESH sample=%u sequence=%llu wall_ms=%.4f upload_ms=%.6f repack_ms=%.6f upload_copies=%u repack_copies=%u\n",
                        sample, sequence, wall, upload, repack, uploadCopies, repackCopies);
            settings.gi.enabled = false;
            render();
            settings.gi.enabled = true;
            render({}, true);
            ASSERT_TRUE(Pixels(sequence, viewport));
            EXPECT_EQ(updated, Pixels(sequence, viewport)->bytes);
        }
    }
    benchmarkPolling = false;
}

TEST_P(RendererRuntimeTest, WorldBridgeProductionAssetsTransformAndRemovalReachPixels)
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
    } compiler;
    WorldPtr world = World::CreateWorld();
    auto    *actor = world->CreateActor();
    actor->AddComponent<StaticMeshComponent>()->SetMeshUuid(ScenePrimitiveId(ScenePrimitive::CUBE));
    auto *transform = actor->GetComponent<TransformComponent>();
    transform->SetLocalTranslation({0, 0, .5f});
    auto files = std::make_shared<ShaderFileSystem>();
    ASSERT_TRUE(LoadTestShaderSources(*files));
    auto source = CreateTestSceneAssetSource(std::move(files));
    ASSERT_NE(source, nullptr);
    RenderSceneBridge bridge(renderer->GetInfo(), source);
    bridge.SetWorld(world.Get());
    auto              packet = Scene();
    struct SceneProbe final : IFrameGraphFeature {
        std::atomic<uint32_t> draws{0}, extracted{0};
        Name                  GetName() const override
        {
            return Name("scene.probe");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
        {
            draws.store(static_cast<uint32_t>(view.draws.size()));
            extracted.store(static_cast<uint32_t>(context.GetInputs().prepared->views.front().draws.size()));
            return FrameOperationComplete{};
        }
    };
    auto probe = std::make_shared<SceneProbe>();
    packet->featureCommands.push_back(RegisterRenderFeature{{62, 1}, probe->GetName(), probe});
    ASSERT_FALSE(bridge.Append(*packet, scene));
    ASSERT_TRUE(bridge.GetIssues().empty()) << bridge.GetIssues().front().message;
    ASSERT_EQ(std::count_if(packet->commands.begin(), packet->commands.end(),
                            [](const auto &command) { return std::holds_alternative<CreateRenderEntity>(command); }),
              1);
    Submit(std::move(packet));
    Complete(1);
    auto visible = Packet();
    visible->readbacks.push_back(viewport);
    ASSERT_FALSE(bridge.Append(*visible, scene));
    Submit(std::move(visible));
    Complete(2);
    EXPECT_EQ(probe->draws.load(), 1u);
    EXPECT_EQ(probe->extracted.load(), 1u);
    for (const auto &event : events) {
        if (const auto *failure = std::get_if<ResourceStateChanged>(&event); failure && failure->state == RenderResourceState::FAILED)
            ADD_FAILURE() << "Scene resource: " << failure->error.message;
        if (const auto *failure = std::get_if<ScenePrepareFailed>(&event))
            ADD_FAILURE() << "Scene prepare: " << failure->error.message;
    }
    Pixel(2, viewport, 4, 4, {166, 184, 209});
    transform->SetLocalTranslation({5, 0, .5f});
    auto moved = Packet();
    moved->readbacks.push_back(viewport);
    ASSERT_FALSE(bridge.Append(*moved, scene));
    Submit(std::move(moved));
    Complete(3);
    Pixel(3, viewport, 4, 4, {0, 0, 0});
    auto detached = world->DetachFromWorld(actor);
    auto removed  = Packet();
    removed->readbacks.push_back(viewport);
    ASSERT_FALSE(bridge.Append(*removed, scene));
    detached.reset();
    world.Reset(nullptr);
    source.reset();
    Submit(std::move(removed));
    Complete(4);
    ASSERT_TRUE(Until([&] { return Find<EntityDestroyed>() != nullptr; }));
    for (const auto &event : events)
        bridge.OnEvent(event);
    Pixel(4, viewport, 4, 4, {0, 0, 0});
}

TEST_P(RendererRuntimeFeatureTest, ExplicitComputeAndFullscreenRunWithoutSceneMaterialOrBatch)
{
    auto       packet  = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    const auto feature = ExplicitPasses(info.backend, false);
    ASSERT_TRUE(feature);
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, feature->GetName(), feature});
    packet->extensions.push_back({feature->GetName(), {}, {viewport}});
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {0, 0, 255});
}

TEST_P(RendererRuntimeProtocolTest, ExplicitComputeRejectsMissingActiveBatch)
{
    auto       packet  = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    const auto feature = ExplicitPasses(info.backend, true);
    ASSERT_TRUE(feature);
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, feature->GetName(), feature});
    packet->extensions.push_back({feature->GetName(), {}, {viewport}});
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, ExplicitFullscreenRejectsMissingActiveBatch)
{
    auto       packet  = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    const auto feature = ExplicitPasses(info.backend, false, true);
    ASSERT_TRUE(feature);
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, feature->GetName(), feature});
    packet->extensions.push_back({feature->GetName(), {}, {viewport}});
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeTest, OpaqueQueueMixesUnlitLitAndCustomPrograms)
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
    auto files  = TestShaderSources();
    auto source = CreateTestSceneAssetSource(files);
    auto unlit  = source->ResolveMesh(ScenePrimitiveId(ScenePrimitive::CUBE), {}, renderer->GetInfo());
    auto lit    = source->ResolveMesh(ScenePrimitiveId(ScenePrimitive::CUBE), SceneLitMaterialId(), renderer->GetInfo());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneMeshResources>>(unlit));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneMeshResources>>(lit));
    const auto first  = std::get<std::shared_ptr<const SceneMeshResources>>(unlit);
    const auto second = std::get<std::shared_ptr<const SceneMeshResources>>(lit);
    ASSERT_TRUE(first && second);
    ASSERT_TRUE(files->AddVirtualFile("custom/Surface.slang", R"(
        #include <aurora/pipeline/GlobalBlock.slangh>
        #include <aurora/pipeline/OpaquePass.slangh>
        #include <aurora/pipeline/SceneBatch.slangh>
        float4 CustomPosition(float3 p : POSITION) : SV_Position { return mul(gOpaquePass.viewProjection, mul(gSceneBatch.world, float4(p, 1))); }
        [AuroraResource(2,1,"custom/Surface")] [[vk::binding(1,2)]] Texture2D<float4> albedo : register(t1, space2);
        [AuroraResource(2,2,"custom/Surface")] [[vk::binding(2,2)]] SamplerState sampling : register(s2, space2);
        float4 CustomSurface() : SV_Target { return albedo.Sample(sampling, float2(.5, .5)); }
    )"));
    ASSERT_TRUE(files->AddVirtualFile("custom/Surface.slang.json", R"({"entries":["CustomPosition","CustomSurface"],"variants":[]})"));
    auto code = CompileShaderTechnique(*files, info.backend, {{"custom/Surface.slang", "CustomPosition"}, {"custom/Surface.slang", "CustomSurface"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(code));
    RenderResourcePayload custom;
    custom.resource = Key(1260);
    custom.format   = Name("runtime-material");
    {
        RenderMaterialTechnique technique;
        technique.tag            = Name("opaque");
        technique.program        = std::get<RenderTechniqueData>(std::move(code));
        technique.parameters.set = 2;
        technique.parameters.images.push_back({Name("albedo"), Key(1261)});
        technique.parameters.samplers.push_back({Name("sampling"), {}});
        custom.material.emplace().techniques.push_back(std::move(technique));
    }
    auto packet                                               = Scene();
    std::get<CreateViewport>(packet->commands[1]).desc.extent = {24, 8};
    for (const auto &payload : first->payloads)
        packet->commands.push_back(ResourceCpuReady{*payload});
    for (const auto &payload : second->payloads)
        if (payload->material)
            packet->commands.push_back(ResourceCpuReady{*payload});
    const auto            customKey = custom.resource;
    RenderResourcePayload texture;
    texture.resource       = Key(1261);
    texture.format         = Name("pass.rgba8");
    texture.bytes          = {0, 0, 255, 255};
    texture.metadata.image = RenderImageLayout{1, 1};
    packet->commands.push_back(ResourceCpuReady{std::move(texture)});
    packet->commands.push_back(ResourceCpuReady{std::move(custom)});
    const std::array<RenderResourceBinding, 3> materials{first->parts.front().material, second->parts.front().material, {customKey, 1}};
    for (uint32_t i = 0; i < 3; ++i) {
        TestEntity entity;
        entity.mesh       = first->parts.front().mesh;
        entity.material   = materials[i];
        entity.world.v[0] = entity.world.v[5] = entity.world.v[10] = .4f;
        entity.world.v[12]                                         = (static_cast<float>(i) - 1) * (2.f / 3);
        entity.world.v[14]                                         = .5f;
        packet->commands.push_back(entity.Create({scene, {i, 1}}));
    }
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {166, 184, 209});
    Pixel(sequence, viewport, 12, 4, {5, 6, 6});
    Pixel(sequence, viewport, 20, 4, {0, 0, 255});
}

TEST_P(RendererRuntimeFeatureTest, SceneQueueUsesTheMatchingTagInsteadOfTheFirstTechnique)
{
    auto packet = Scene();
    AddMesh(*packet);
    auto &techniques = std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques;
    auto  shadow     = techniques.front();
    shadow.tag       = Name("shadow");
    const Vector4 blue{0, 0, 1, 1};
    shadow.parameters.values.front().value = MakeShaderData(blue);
    techniques.insert(techniques.begin(), std::move(shadow));
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeFeatureTest, SceneQueueOmitsMaterialsWithoutItsTag)
{
    auto packet = Scene();
    AddMesh(*packet);
    std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques.front().tag = Name("shadow");
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {0, 0, 0});
}

TEST_P(RendererRuntimeFeatureTest, MissingImageInAnotherTechniqueDoesNotSuppressTheOpaqueQueue)
{
    auto packet = Scene();
    AddMesh(*packet);
    RenderMaterialTechnique shadow;
    shadow.tag     = Name("shadow");
    shadow.program = CompileHostRaster(renderer->GetInfo(), R"(
        #include <aurora/pipeline/SceneBatch.slangh>
        #include <aurora/pipeline/OpaquePass.slangh>
        [AuroraResource(2,0,"fixture/Shadow")] [[vk::binding(0,2)]] Texture2D<float4> opacity : register(t0, space2);
        [AuroraResource(2,1,"fixture/Shadow")] [[vk::binding(1,2)]] SamplerState sampling : register(s1, space2);
        float4 VSMain(float3 position : POSITION) : SV_Position {
            return mul(gOpaquePass.viewProjection, mul(gSceneBatch.world, float4(position, 1)));
        }
        float4 FSMain() : SV_Target { return opacity.Sample(sampling, float2(.5, .5)); }
    )");
    ASSERT_TRUE(shadow.program.vertex && shadow.program.fragment);
    shadow.parameters.set = 2;
    shadow.parameters.images.push_back({Name("opacity"), Key(1269)});
    shadow.parameters.samplers.push_back({Name("sampling"), {}});
    std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques.push_back(std::move(shadow));
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeProtocolTest, DuplicateTechniqueTagsFailBeforeRendering)
{
    auto packet = Scene();
    AddMesh(*packet);
    auto      &techniques = std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques;
    const auto duplicate  = techniques.front();
    techniques.push_back(duplicate);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::INVALID_PACKET);
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeTest, RelocatedProductsRenderSceneWithoutSourcesOrCompiler)
{
    const auto root = std::filesystem::path(SHADER_TEST_PACKAGE_ROOT);
    if (!std::filesystem::is_regular_file(root / "requirements.json"))
        GTEST_SKIP() << "Run run_shader_package_tests.py first";
    struct NoCompiler {
        IShaderCompiler *previous = ShaderCompilerFactory::Get().GetCompiler();
        NoCompiler()
        {
            ShaderCompilerFactory::Get().Register(nullptr);
        }
        ~NoCompiler()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } noCompiler;
    FileSystemPtr products(new NativeFileSystem(FilePath(root.string())));
    auto          sources  = std::make_shared<ShaderFileSystem>();
    auto          source   = CreateTestSceneAssetSource(sources, {}, products);
    const auto    resolved = source->ResolveMesh(ScenePrimitiveId(ScenePrimitive::CUBE), {}, renderer->GetInfo());
    if (const auto *error = std::get_if<RendererError>(&resolved))
        ADD_FAILURE() << static_cast<int>(error->code) << ": " << error->message;
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneMeshResources>>(resolved));
    const auto resources = std::get<std::shared_ptr<const SceneMeshResources>>(resolved);
    ASSERT_TRUE(resources);
    auto     packet = Packet({CreateScene{scene, {}}, CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    ViewDesc camera;
    camera.scene  = scene;
    camera.output = viewport;
    packet->commands.push_back(CreateView{view, camera});
    ASSERT_FALSE(RegisterScenePass(*packet, {63, 1}, sources, products));
    TestEntity entity;
    entity.mesh        = resources->parts.front().mesh;
    entity.material    = resources->parts.front().material;
    entity.world.v[14] = .5f;
    packet->commands.push_back(entity.Create({scene, {0, 1}}));
    for (const auto &payload : resources->payloads)
        packet->commands.push_back(ResourceCpuReady{*payload});
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {166, 184, 209});
    EXPECT_EQ(ShaderCompilerFactory::Get().GetCompiler(), nullptr);
}

TEST(FrameFeatureRegistryTest, DisableStopsBorrowersAndRetirementWaitsForTheFinalLease)
{
    FrameFeatureRegistry              registry;
    auto                              counters = std::make_shared<FeatureCounters>();
    auto                              feature  = std::make_shared<CountingFeature>(counters);
    std::weak_ptr<IFrameGraphFeature> lifetime = feature;
    FramePacket                       packet;
    packet.featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::move(feature)});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    auto borrowers = registry.Snapshot();
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{0, 1}, false});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    EXPECT_FALSE(borrowers.front().CanBuild());
    EXPECT_TRUE(registry.Snapshot().empty());
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{0, 1}, true});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    EXPECT_FALSE(borrowers.front().CanBuild());
    EXPECT_TRUE(registry.Snapshot().front().CanBuild());
    packet.featureCommands.push_back(RetireRenderFeature{{0, 1}});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    EXPECT_TRUE(registry.CollectRetired().empty());
    EXPECT_FALSE(lifetime.expired());
    EXPECT_EQ(counters->retired, 0u);
    borrowers.clear();
    EXPECT_EQ(registry.CollectRetired(), (std::vector<RenderFeatureId>{{0, 1}}));
    EXPECT_TRUE(lifetime.expired());
    EXPECT_EQ(counters->retired, 1u);
    packet.featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    EXPECT_TRUE(registry.Validate(packet));
    std::get<RegisterRenderFeature>(packet.featureCommands.front()).id.generation = 2;
    EXPECT_FALSE(registry.Validate(packet));
}

TEST(FrameFeatureRegistryTest, InvalidSecondCommandDoesNotPartiallyRegisterTheFirst)
{
    FrameFeatureRegistry registry;
    FramePacket          packet;
    auto                 counters = std::make_shared<FeatureCounters>();
    packet.featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{1, 1}, false});
    EXPECT_TRUE(registry.Validate(packet));
    EXPECT_TRUE(registry.Snapshot().empty());
    packet.featureCommands.pop_back();
    EXPECT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    registry.Shutdown();
    EXPECT_EQ(registry.CollectRetired().size(), 1u);
}

TEST_P(RendererRuntimeProtocolTest, FeaturePreparationFailureNeverRecordsAndStillRetires)
{
    auto counters             = std::make_shared<FeatureCounters>();
    counters->failPreparation = true;
    auto packet               = Scene();
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    packet->extensions.push_back({Name("count"), {}, {viewport}});
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<FrameCompleted>());
    EXPECT_EQ(counters->preparations, 1u);
    EXPECT_EQ(counters->builds, 0u);
    events.clear();
    auto next = Packet();
    next->featureCommands.push_back(RetireRenderFeature{{0, 1}});
    next->readbacks = {viewport};
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Until([&] { return Find<RenderFeatureRetired>(); }));
    EXPECT_EQ(counters->retired, 1u);
}

TEST_P(RendererRuntimeProtocolTest, B13FeatureBuildFailureDiscardsTheFrameThenRetires)
{
    auto counters  = std::make_shared<FeatureCounters>();
    counters->fail = true;
    auto packet    = Scene();
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    packet->extensions.push_back({Name("count"), {}, {viewport}});
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<FrameCompleted>());
    events.clear();
    auto next = Packet();
    next->featureCommands.push_back(RetireRenderFeature{{0, 1}});
    next->readbacks = {viewport};
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Until([&] { return Find<RenderFeatureRetired>(); }));
    EXPECT_EQ(counters->retired, 1u);
    EXPECT_EQ(counters->builds, 1u);
}

TEST_P(RendererRuntimeTest, B13OffscreenToUiPixelsAndStaleRevisionSkipsOldContents)
{
    const ViewportId ui{1, 1};
    auto             packet = Scene();
    AddMesh(*packet);
    ViewportDesc target;
    target.extent = {16, 8};
    packet->commands.push_back(CreateViewport{ui, target});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    packet->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    packet->readbacks.push_back(ui);
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {255, 0, 0});
    Pixel(sequence, ui, 0, 0, {0, 0, 0});
    auto stale = Packet({ResizeViewport{viewport, {12, 6}, 1}});
    stale->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    stale->readbacks = {ui};
    Submit(std::move(stale));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {0, 0, 0});
    auto fresh = Packet();
    fresh->extensions.push_back(UiSnapshot(ui, {viewport, 1}));
    fresh->readbacks = {ui};
    Submit(std::move(fresh));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeTest, B13TwoCamerasSecondSceneAndUiLoadUseSeparateConstants)
{
    const ViewportId cameraOutput{1, 1}, secondOutput{2, 1};
    const SceneId    secondScene{1, 1};
    auto             packet = Scene();
    AddMesh(*packet);
    ViewportDesc other;
    other.extent = {16, 12};
    packet->commands.push_back(CreateViewport{cameraOutput, other});
    other.extent = {12, 16};
    packet->commands.push_back(CreateViewport{secondOutput, other});
    ViewDesc camera;
    camera.scene      = scene;
    camera.output     = cameraOutput;
    camera.view.v[12] = 1.f;
    packet->commands.push_back(CreateView{{1, 1}, camera});
    packet->commands.push_back(CreateScene{secondScene, {}});
    camera.scene  = secondScene;
    camera.output = secondOutput;
    camera.view   = RenderIdentityMatrix();
    packet->commands.push_back(CreateView{{2, 1}, camera});
    auto green     = Material();
    green.resource = Key(1203);
    const float tint[]{0, 1, 0, 1};
    green.material->techniques.front().parameters.values.front().value = MakeShaderData(Vector4{tint[0], tint[1], tint[2], tint[3]});
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1203), 1};
    packet->commands.push_back(entity.Create({secondScene, {0, 1}}));
    packet->commands.push_back(ResourceCpuReady{std::move(green)});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    packet->extensions.push_back(UiSnapshot(secondOutput, {viewport, 0}, .5f));
    packet->readbacks = {viewport, cameraOutput, secondOutput};
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
    Pixel(sequence, cameraOutput, 4, 6, {0, 0, 0});
    Pixel(sequence, cameraOutput, 12, 6, {255, 0, 0});
    Pixel(sequence, secondOutput, 6, 8, {128, 127, 0});
    auto next       = Packet({DestroyRenderEntity{{scene, {0, 1}}}});
    next->readbacks = {viewport, secondOutput};
    Submit(std::move(next));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {0, 0, 0});
    Pixel(sequence, secondOutput, 6, 8, {0, 255, 0});
}

TEST_P(RendererRuntimeFeatureTest, B13DisableAndRetireFeatureReleaseInstanceAfterFrames)
{
    const ViewportId                  ui{1, 1};
    auto                              feature  = Ui();
    std::weak_ptr<IFrameGraphFeature> lifetime = feature;
    auto                              packet   = Scene();
    AddMesh(*packet);
    ViewportDesc target;
    target.extent = {8, 8};
    packet->commands.push_back(CreateViewport{ui, target});
    ViewDesc uiScene;
    uiScene.scene    = scene;
    uiScene.output   = ui;
    uiScene.drawTags = 0;
    packet->commands.push_back(CreateView{{1, 1}, uiScene});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), std::move(feature)});
    packet->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    packet->readbacks = {ui};
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, ui, 4, 4, {255, 0, 0});
    EXPECT_FALSE(lifetime.expired());
    auto disable = Packet();
    disable->featureCommands.push_back(SetRenderFeatureEnabled{{0, 1}, false});
    disable->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    disable->readbacks = {ui};
    Submit(std::move(disable));
    Complete(sequence);
    Pixel(sequence, ui, 4, 4, {0, 0, 0});
    auto retire = Packet();
    retire->featureCommands.push_back(RetireRenderFeature{{0, 1}});
    Submit(std::move(retire));
    Complete(sequence);
    EXPECT_TRUE(Until([&] { return Find<RenderFeatureRetired>(); }));
    EXPECT_TRUE(lifetime.expired());
    auto replace = Packet();
    replace->featureCommands.push_back(RegisterRenderFeature{{0, 2}, Name("ui"), Ui()});
    replace->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    replace->readbacks = {ui};
    Submit(std::move(replace));
    Complete(sequence);
    Pixel(sequence, ui, 4, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeProtocolTest, B13MalformedUiPayloadRejectsAtomicallyThenValidFrameContinues)
{
    auto packet = Scene();
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    auto payload = UiSnapshot({1, 1}, {viewport, 0});
    payload.bytes.pop_back();
    packet->extensions.push_back(std::move(payload));
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::INVALID_PACKET);
    EXPECT_FALSE(Find<PacketApplied>());
    events.clear();
    auto valid = Scene();
    Submit(std::move(valid));
    Complete(sequence);
    EXPECT_TRUE(Pixels(sequence, viewport));
}

TEST_P(RendererRuntimeFeatureTest, B13QueuedCompositionFramesKeepTheirOwnRevisionAndSize)
{
    const ViewportId ui{1, 1};
    auto             initial = Scene();
    AddMesh(*initial);
    ViewportDesc desc;
    desc.extent = {8, 8};
    initial->commands.push_back(CreateViewport{ui, desc});
    initial->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    initial->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    initial->readbacks = {ui};
    Submit(std::move(initial));
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) {
                   const auto *state = std::get_if<ResourceStateChanged>(&event);
                   return state && state->state == RenderResourceState::RESIDENT;
               }) == 2;
    }));
    for (uint64_t revision = 1; revision <= 6; ++revision) {
        auto packet = Packet({ResizeViewport{viewport, {static_cast<uint32_t>(8 + revision), 8}, revision},
                              ResizeViewport{ui, {static_cast<uint32_t>(16 + revision), 8}, revision}});
        packet->extensions.push_back(UiSnapshot(ui, {viewport, revision}));
        packet->readbacks = {ui};
        Submit(std::move(packet));
    }
    renderer->RequestShutdown();
    ASSERT_TRUE(Until([&] { return Find<RendererStopped>(); }));
    for (uint64_t seq = 1; seq <= sequence; ++seq) {
        const auto *pixels = Pixels(seq, ui);
        ASSERT_TRUE(pixels) << seq;
        EXPECT_EQ(pixels->extent.width, seq == 1 ? 8u : static_cast<uint32_t>(15 + seq));
        Pixel(seq, ui, pixels->extent.width / 2, 4, {255, 0, 0});
    }
    EXPECT_FALSE(Find<RendererFailure>());
}

TEST_P(RendererRuntimeTest, B13TransparentFragmentsPreserveOrderAndClipAcrossQueuedFrames)
{
    const ViewportId ui{1, 1};
    auto             initial = Scene();
    AddMesh(*initial);
    ViewportDesc desc;
    desc.extent = {16, 8};
    initial->commands.push_back(CreateViewport{ui, desc});
    initial->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    Submit(std::move(initial));
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) {
                   const auto *state = std::get_if<ResourceStateChanged>(&event);
                   return state && state->state == RenderResourceState::RESIDENT;
               }) == 2;
    }));
    RenderUiSnapshot snapshot;
    snapshot.output = ui;
    for (uint32_t i = 0; i < 97; ++i) {
        const auto                 base = static_cast<uint32_t>(snapshot.vertices.size());
        const std::array<float, 4> tint{i % 2 ? 0.f : 1.f, 1, 1, .5f};
        snapshot.vertices.insert(snapshot.vertices.end(), {{0, 0, 0, 0, tint}, {1, 0, 1, 0, tint}, {0, 1, 0, 1, tint}, {1, 1, 1, 1, tint}});
        snapshot.indices.insert(snapshot.indices.end(), {base, base + 1, base + 2, base + 2, base + 1, base + 3});
        snapshot.draws.push_back({{viewport, 0}, i * 6, 6, {0, 0, .5f, 1}});
    }
    for (uint32_t i = 0; i < 3; ++i) {
        auto packet  = Packet();
        auto encoded = EncodeRenderUiSnapshot(Name("ui"), snapshot);
        ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
        packet->extensions.push_back(std::get<FrameExtensionPayload>(std::move(encoded)));
        packet->readbacks = {ui};
        Submit(std::move(packet));
    }
    Complete(sequence);
    for (uint64_t seq = 2; seq <= sequence; ++seq) {
        Pixel(seq, ui, 4, 4, {170, 0, 0});
        Pixel(seq, ui, 12, 4, {0, 0, 0});
    }
}

TEST_P(RendererRuntimeFeatureTest, B13StaleGenerationNeverSamplesAReplacementOutput)
{
    const ViewportId ui{1, 1};
    auto             initial = Scene();
    AddMesh(*initial);
    ViewportDesc desc;
    desc.extent = {8, 8};
    initial->commands.push_back(CreateViewport{ui, desc});
    initial->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    initial->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    initial->readbacks = {ui};
    Submit(std::move(initial));
    Complete(sequence);
    Submit(Packet({DestroyViewport{viewport}}));
    ASSERT_TRUE(Until([&] { return Find<ViewportDestroyed>(); }));
    const ViewportId replacement{0, 2};
    ViewDesc         camera;
    camera.scene  = scene;
    camera.output = replacement;
    auto next     = Packet({CreateViewport{replacement, desc}, UpdateView{view, camera, 1}});
    next->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    next->readbacks = {ui};
    Submit(std::move(next));
    Complete(sequence);
    Pixel(sequence, ui, 4, 4, {0, 0, 0});
    auto fresh = Packet();
    fresh->extensions.push_back(UiSnapshot(ui, {replacement, 0}));
    fresh->readbacks = {ui};
    Submit(std::move(fresh));
    Complete(sequence);
    Pixel(sequence, ui, 4, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeFeatureTest, B13UnavailableNativeUiDoesNotRemoveTheSharedOffscreenProducer)
{
    WNDCLASSW cls{};
    cls.lpfnWndProc   = DefWindowProcW;
    cls.hInstance     = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"AuroraB13Ui";
    RegisterClassW(&cls);
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName, L"Aurora B13", WS_POPUP, 0, 0, 64, 48, nullptr,
                                        nullptr, cls.hInstance, nullptr);
    ASSERT_TRUE(window);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    const ViewportId native{1, 1}, ui{2, 1};
    auto             initial = Scene();
    AddMesh(*initial);
    ViewportDesc desc;
    desc.kind         = ViewportKind::NATIVE_WINDOW;
    desc.extent       = {64, 48};
    desc.format       = PixelFormat::BGRA8_UNORM;
    desc.nativeWindow = reinterpret_cast<uintptr_t>(window);
    initial->commands.push_back(CreateViewport{native, desc});
    desc        = {};
    desc.extent = {16, 8};
    initial->commands.push_back(CreateViewport{ui, desc});
    initial->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    initial->extensions = {UiSnapshot(native, {viewport, 0}), UiSnapshot(ui, {viewport, 0})};
    initial->readbacks  = {ui};
    Submit(std::move(initial));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {255, 0, 0});
    ShowWindow(window, SW_MINIMIZE);
    auto next        = Packet();
    next->extensions = {UiSnapshot(native, {viewport, 0}), UiSnapshot(ui, {viewport, 0})};
    next->readbacks  = {ui};
    Submit(std::move(next));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {255, 0, 0});
    auto close = Packet({DestroyViewport{native}});
    close->featureCommands.push_back(RetireRenderFeature{{0, 1}});
    Submit(std::move(close));
    const bool retired = Until([&] { return Find<ViewportDestroyed>() && Find<RenderFeatureRetired>(); });
    EXPECT_TRUE(retired);
    Stop();
    DestroyWindow(window);
}

TEST_P(RendererRuntimeTest, PublicCreateOwnsOneDeviceAndEpochChangesAfterStop)
{
    const auto epoch     = renderer->GetInfo().deviceEpoch;
    const auto duplicate = provider->Create(info);
    ASSERT_TRUE(std::holds_alternative<RendererError>(duplicate));
    EXPECT_EQ(std::get<RendererError>(duplicate).code, RendererErrorCode::NOT_READY);
    Stop();
    events.clear();
    Create();
    EXPECT_GT(renderer->GetInfo().deviceEpoch, epoch);
}

TEST_P(RendererRuntimeProtocolTest, EmptyFrameCompletesWithoutSubmissionAndQueueBackpressureRetainsOwnership)
{
    std::vector<uint64_t> accepted;
    for (uint32_t i = 0; i < info.maxPendingPackets + 1; ++i) {
        auto       packet   = Packet();
        const auto value    = packet->sequence;
        auto       result   = renderer->TrySubmit(packet);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (result.status == PacketSubmitStatus::BUSY && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
            result = renderer->TrySubmit(packet);
        }
        ASSERT_EQ(result.status, PacketSubmitStatus::ACCEPTED);
        accepted.push_back(value);
    }
    auto blocked = Packet();
    EXPECT_EQ(renderer->PollEvents({}), 0u);
    EXPECT_EQ(renderer->TrySubmit(blocked).status, PacketSubmitStatus::BUSY);
    for (const auto value : accepted)
        Complete(value);
    Submit(std::move(blocked));
    Complete(sequence);
    for (const auto &event : events)
        if (const auto *complete = std::get_if<FrameCompleted>(&event))
            EXPECT_EQ(complete->submissionSerial, 0u);
}

TEST_P(RendererRuntimeTest, OffscreenSceneClearReadbackAndDestroyAcknowledgements)
{
    Submit(Scene());
    Complete(sequence);
    const auto *pixels = Find<ViewportReadback>();
    ASSERT_TRUE(pixels);
    ASSERT_EQ(pixels->bytes.size(), 8 * 8 * 4);
    for (size_t i = 0; i < pixels->bytes.size(); i += 4) {
        EXPECT_EQ(pixels->bytes[i], 0);
        EXPECT_EQ(pixels->bytes[i + 3], 255);
    }
    Submit(Packet({DestroyView{view}, DestroyViewport{viewport}, DestroyScene{scene}}));
    Complete(sequence);
    ASSERT_TRUE(Until([&] { return Find<ViewportDestroyed>() && Find<SceneDestroyed>() && Find<ViewDestroyed>(); }));
}

TEST_P(RendererRuntimeTest, FirstFrameUploadsExactCandidatesAndDrawsPixels)
{
    auto       packet = Scene();
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.emplace_back(entity.Create({scene, {0, 1}}));
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    packet->commands.emplace_back(ResourceCpuReady{Material()});
    Submit(std::move(packet));
    Complete(sequence);
    const auto *pixels = Find<ViewportReadback>();
    ASSERT_TRUE(pixels);
    const auto center = (4 * 8 + 4) * 4;
    ASSERT_GT(pixels->bytes.size(), center + 3);
    EXPECT_EQ(pixels->bytes[center], 255);
    EXPECT_EQ(pixels->bytes[center + 1], 0);
    EXPECT_EQ(pixels->bytes[center + 3], 255);
    EXPECT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) {
                   const auto *resource = std::get_if<ResourceStateChanged>(&event);
                   return resource && resource->state == RenderResourceState::RESIDENT;
               }) == 2;
    }));
}

TEST_P(RendererRuntimeFeatureTest, LateResourcesBecomeResidentWithoutAnotherHostPacket)
{
    auto packet  = Packet();
    auto payload = Mesh();
    packet->commands.emplace_back(ResourceCpuReady{std::move(payload)});
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_TRUE(Until([&] {
        return std::any_of(events.begin(), events.end(), [](const auto &event) {
            const auto *resource = std::get_if<ResourceStateChanged>(&event);
            return resource && resource->state == RenderResourceState::RESIDENT;
        });
    }));
}

TEST_P(RendererRuntimeTest, ResizeAndHandleReuseRespectRetirement)
{
    Submit(Scene());
    Complete(sequence);
    events.clear();
    auto resize = Packet({ResizeViewport{viewport, {12, 10}, 1}});
    resize->readbacks.push_back(viewport);
    Submit(std::move(resize));
    Complete(sequence);
    const auto *pixels = Find<ViewportReadback>();
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels->bytes.size(), 12 * 10 * 4);
    Submit(Packet({DestroyView{view}, DestroyViewport{viewport}}));
    ASSERT_TRUE(Until([&] { return Find<ViewportDestroyed>(); }));
    const ViewportId next{0, 2};
    const ViewId     nextView{0, 2};
    ViewDesc         camera;
    camera.scene  = scene;
    camera.output = next;
    ViewportDesc desc;
    desc.extent    = {4, 4};
    auto recreated = Packet({CreateViewport{next, desc}, CreateView{nextView, camera}, DestroyViewport{viewport}});
    recreated->readbacks.push_back(next);
    events.clear();
    Submit(std::move(recreated));
    Complete(sequence);
    ASSERT_TRUE(Find<ViewportReadback>());
    EXPECT_EQ(Find<ViewportReadback>()->viewport, next);
}

TEST_P(RendererRuntimeFeatureTest, MovingMeshKeepsMaterialWhileViewportIsSuspended)
{
    auto first = Scene();
    AddMesh(*first);
    Submit(std::move(first));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});

    for (uint64_t revision = 2; revision != 5; ++revision) {
        auto mesh              = Mesh();
        mesh.resource.revision = revision;
        TestEntity entity;
        entity.mesh        = {mesh.resource, revision};
        entity.material    = {Key(1202), revision};
        entity.world.v[12] = .1f;
        auto hidden        = Packet({ResizeViewport{viewport, {}, revision * 2},
                                     SetRenderMesh{{scene, {0, 1}}, entity.MeshDesc(), revision * 2},
                                     SetRenderTransform{{scene, {0, 1}}, entity.world, revision * 2 + 1},
                                     ResourceCpuReady{std::move(mesh)}});
        hidden->releasedResources.push_back(Key(1201, revision - 1));
        Submit(std::move(hidden));
        Complete(sequence);

        auto restored       = Packet({ResizeViewport{viewport, {12, 10}, revision * 2 + 1}});
        restored->readbacks = {viewport};
        Submit(std::move(restored));
        Complete(sequence);
        Pixel(sequence, viewport, 6, 5, {255, 0, 0});
    }
}

TEST_P(RendererRuntimeProtocolTest, StaleEpochRejectsWholePacketAndLaterPacketsContinue)
{
    auto bad     = Scene();
    auto payload = Mesh();
    ++payload.resource.deviceEpoch;
    bad->commands.push_back(ResourceCpuReady{std::move(payload)});
    Submit(std::move(bad));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<PacketApplied>());
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    events.clear();
    Submit(Scene());
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, EveryMaterialVariantIsValidatedBeforeApplyingThePacket)
{
    for (int invalid = 0; invalid < 3; ++invalid) {
        SCOPED_TRACE(invalid);
        auto  packet    = Scene();
        auto  material  = Material();
        auto &technique = material.material->techniques.front();
        technique.variants.push_back({.program = technique.program});
        if (invalid == 0)
            technique.variants.front().program.backend = API::DEFAULT;
        else if (invalid == 1)
            technique.variants.front().program.vertex.reset();
        else
            technique.variants.push_back(technique.variants.front());
        packet->commands.push_back(ResourceCpuReady{std::move(material)});
        Submit(std::move(packet));
        ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
        EXPECT_FALSE(Find<PacketApplied>());
        EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::INVALID_PACKET);
        EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
        events.clear();
    }
    Submit(Scene());
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, SceneProjectionFailureIsIsolatedAndViewUpdateResumesIt)
{
    auto packet = Scene();
    packet->readbacks.clear();
    auto &camera           = std::get<CreateView>(packet->commands.back()).desc;
    camera.view.v[0]       = std::numeric_limits<float>::max();
    camera.projection.v[0] = std::numeric_limits<float>::max();
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_TRUE(Find<ScenePrepareFailed>());
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    ViewDesc fixed;
    fixed.scene  = scene;
    fixed.output = viewport;
    auto resume  = Packet({UpdateView{view, fixed, 1}});
    resume->readbacks.push_back(viewport);
    events.clear();
    Submit(std::move(resume));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    EXPECT_FALSE(Find<ScenePrepareFailed>());
}

TEST_P(RendererRuntimeTest, NativeWindowAndOffscreenSubmitTogetherAndCloseSeparately)
{
    WNDCLASSW cls{};
    cls.lpfnWndProc   = DefWindowProcW;
    cls.hInstance     = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"AuroraB12Runtime";
    RegisterClassW(&cls);
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName, L"Aurora B12", WS_POPUP, 0, 0, 64, 64, nullptr,
                                        nullptr, cls.hInstance, nullptr);
    ASSERT_TRUE(window);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    const ViewportId native{1, 1};
    auto             packet = Scene();
    ViewportDesc     desc;
    desc.kind         = ViewportKind::NATIVE_WINDOW;
    desc.extent       = {64, 64};
    desc.format       = PixelFormat::BGRA8_UNORM;
    desc.nativeWindow = reinterpret_cast<uintptr_t>(window);
    ViewDesc camera;
    camera.scene  = scene;
    camera.output = native;
    packet->commands.push_back(CreateViewport{native, desc});
    packet->commands.push_back(CreateView{{1, 1}, camera});
    packet->commands.push_back(ResourceCpuReady{Mesh()});
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    ShowWindow(window, SW_MINIMIZE);
    auto minimized = Packet();
    auto late      = Mesh();
    late.resource  = Key(1203);
    minimized->commands.push_back(ResourceCpuReady{std::move(late)});
    minimized->readbacks.push_back(viewport);
    events.clear();
    Submit(std::move(minimized));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    ShowWindow(window, SW_SHOWNOACTIVATE);
    auto close = Packet({DestroyViewport{native}});
    Submit(std::move(close));
    const bool closed = Until([&] {
        return std::any_of(events.begin(), events.end(), [&](const auto &event) {
            const auto *destroyed = std::get_if<ViewportDestroyed>(&event);
            return destroyed && destroyed->viewport == native;
        });
    });
    EXPECT_TRUE(closed);
    if (!closed)
        Stop();
    DestroyWindow(window);
    if (!closed)
        return;
    events.clear();
    auto next = Packet();
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeTest, EncodingFailureDiscardsOnlyTheFrameAndFollowingFrameCanRender)
{
    {
        EncodeFault fault(*Instance::Get()->GetDevice());
        Submit(Scene());
        ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
        EXPECT_TRUE(fault.triggered);
        EXPECT_FALSE(Find<ViewportReadback>());
        EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    }
    events.clear();
    auto next = Packet();
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeFeatureTest, ChunkBudgetDefersFrozenDrawUntilItsExactResourcesAreResident)
{
    Stop();
    events.clear();
    info.maxUploadBytesPerFrame = 16;
    Create();
    auto       packet = Scene();
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.emplace_back(entity.Create({scene, {0, 1}}));
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    packet->commands.emplace_back(ResourceCpuReady{Material()});
    Submit(std::move(packet));
    Complete(sequence);
    ASSERT_TRUE(Find<ViewportReadback>());
    EXPECT_EQ(Find<ViewportReadback>()->bytes[(4 * 8 + 4) * 4], 0);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) {
                   const auto *resource = std::get_if<ResourceStateChanged>(&event);
                   return resource && resource->state == RenderResourceState::RESIDENT;
               }) == 2;
    }));
    events.clear();
    auto next = Packet();
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    ASSERT_TRUE(Find<ViewportReadback>());
    EXPECT_EQ(Find<ViewportReadback>()->bytes[(4 * 8 + 4) * 4], 255);
}

TEST_P(RendererRuntimeFeatureTest, SharedUploadSurvivesOneSubscriberAndCancelsAfterTheLast)
{
    Stop();
    events.clear();
    info.maxUploadBytesPerFrame = 16;
    Create();
    auto       packet = Scene();
    TestEntity entity;
    entity.mesh = {Key(1201), 1};
    packet->commands.push_back(entity.Create({scene, {0, 1}}));
    packet->commands.push_back(entity.Create({scene, {1, 1}}));
    auto payload = Mesh();
    payload.bytes.resize(65536);
    packet->commands.push_back(ResourceCpuReady{std::move(payload)});
    Submit(std::move(packet));
    Complete(sequence);
    events.clear();
    Submit(Packet({DestroyRenderEntity{{scene, {0, 1}}}}));
    Complete(sequence);
    for (const auto &event : events)
        if (const auto *resource = std::get_if<ResourceStateChanged>(&event))
            EXPECT_NE(resource->state, RenderResourceState::CANCELLED);
    events.clear();
    Submit(Packet({DestroyRenderEntity{{scene, {1, 1}}}}));
    Complete(sequence);
    EXPECT_TRUE(Until([&] {
        return std::any_of(events.begin(), events.end(), [](const auto &event) {
            const auto *resource = std::get_if<ResourceStateChanged>(&event);
            return resource && resource->state == RenderResourceState::CANCELLED;
        });
    }));
}

TEST_P(RendererRuntimeFeatureTest, HotUpdateUsesTheFrozenOldMaterialUntilTheNewVersionIsResident)
{
    auto       packet = Scene();
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.push_back(entity.Create({scene, {0, 1}}));
    packet->commands.push_back(ResourceCpuReady{Mesh()});
    packet->commands.push_back(ResourceCpuReady{Material()});
    Submit(std::move(packet));
    Complete(sequence);
    events.clear();
    auto updated                                                         = Material();
    updated.resource.revision                                            = 2;
    const float green[]                                                  = {0, 1, 0, 1};
    updated.material->techniques.front().parameters.values.front().value = MakeShaderData(Vector4{green[0], green[1], green[2], green[3]});
    entity.material                                                      = {updated.resource, 2};
    auto update                                                          = Packet({SetRenderMesh{{scene, {0, 1}}, entity.MeshDesc(), 1}});
    update->readbacks.push_back(viewport);
    Submit(std::move(update));
    Complete(sequence);
    ASSERT_TRUE(Find<ViewportReadback>());
    EXPECT_EQ(Find<ViewportReadback>()->bytes[(4 * 8 + 4) * 4], 255);
    auto supplied = Packet({ResourceCpuReady{std::move(updated)}});
    Submit(std::move(supplied));
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::any_of(events.begin(), events.end(), [](const auto &event) {
            const auto *resource = std::get_if<ResourceStateChanged>(&event);
            return resource && resource->resource.revision == 2 && resource->state == RenderResourceState::RESIDENT;
        });
    }));
    events.clear();
    auto next = Packet();
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    ASSERT_TRUE(Find<ViewportReadback>());
    EXPECT_EQ(Find<ViewportReadback>()->bytes[(4 * 8 + 4) * 4], 0);
    EXPECT_EQ(Find<ViewportReadback>()->bytes[(4 * 8 + 4) * 4 + 1], 255);
}

TEST(ViewportMappingTest, AllTransformsUseTheSameCornersForClipAndUiCoordinates)
{
    const std::array<Vector2, 8> expected{
        {{0.2f, 0.3f}, {0.7f, 0.2f}, {0.8f, 0.7f}, {0.3f, 0.8f}, {0.8f, 0.3f}, {0.7f, 0.8f}, {0.2f, 0.7f}, {0.3f, 0.2f}}};
    for (uint32_t i = 0; i < expected.size(); ++i) {
        const ViewportMapping mapping{{80, 40}, static_cast<SurfaceTransform>(i)};
        const auto            point = mapping.ToImage({0.2f, 0.3f});
        const auto            clip  = mapping.ClipTransform() * Vector4{-0.6f, -0.4f, 0.2f, 1};
        EXPECT_NEAR(point.x, expected[i].x, 1e-6f);
        EXPECT_NEAR(point.y, expected[i].y, 1e-6f);
        EXPECT_NEAR(clip.x, point.x * 2 - 1, 1e-6f);
        EXPECT_NEAR(clip.y, point.y * 2 - 1, 1e-6f);
        EXPECT_FLOAT_EQ(clip.z, 0.2f);
        EXPECT_EQ(mapping.LogicalExtent().width, i % 2 ? 40u : 80u);
        EXPECT_EQ(mapping.LogicalExtent().height, i % 2 ? 80u : 40u);
    }
}

TEST_P(RendererRuntimeTest, RotatedSurfacePreservesLogicalCameraAndMapsItsOutputOnce)
{
    if (info.backend != API::VULKAN)
        GTEST_SKIP() << "Vulkan surface metadata probe";
    struct WindowGuard {
        HWND handle = nullptr;
        ~WindowGuard()
        {
            if (handle)
                DestroyWindow(handle);
        }
    } window;
    WNDCLASSW cls{};
    cls.lpfnWndProc   = DefWindowProcW;
    cls.hInstance     = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"AuroraRotatedCameraOutput";
    RegisterClassW(&cls);
    window.handle = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName, L"Rotated camera output", WS_POPUP, 0, 0, 80, 40, nullptr,
                                    nullptr, cls.hInstance, nullptr);
    ASSERT_TRUE(window.handle);
    ShowWindow(window.handle, SW_SHOWNOACTIVATE);
    RotatedSurfaceProbe surface(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()), [&] { Stop(); });
    struct MappingProbe final : IFrameGraphFeature {
        Name GetName() const override
        {
            return Name("output.mapping.probe");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
        {
            const auto target = context.GetOutput(view.view.output);
            if (!target)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing rotated output"};
            projection          = view.view.projection;
            mapping             = target->logicalToClip;
            transform           = target->transform;
            auto sceneToLogical = RenderIdentityMatrix();
            sceneToLogical.v[5] = -1;
            clip                = mapping * sceneToLogical * projection * view.view.view * Vector4{-.4f, .2f, .25f, 1};
            FrameRasterPass pass;
            pass.color          = target->color;
            const auto rendered = context.Raster(std::move(pass));
            if (std::holds_alternative<FrameError>(rendered))
                return rendered;
            return context.Export(target->color);
        }
        Matrix4          projection, mapping;
        Vector4          clip;
        SurfaceTransform transform = SurfaceTransform::IDENTITY;
    };
    auto     probe = std::make_shared<MappingProbe>();
    ViewDesc camera;
    camera.scene           = scene;
    camera.output          = viewport;
    camera.projection.v[0] = .5f;
    camera.projection.v[5] = .75f;
    camera.view.v[12]      = .1f;
    camera.view.v[13]      = .05f;
    ViewportDesc output;
    output.kind         = ViewportKind::NATIVE_WINDOW;
    output.extent       = {80, 40};
    output.nativeWindow = reinterpret_cast<uintptr_t>(window.handle);
    auto packet         = Packet({CreateScene{scene, {}}, CreateViewport{viewport, output}, CreateView{view, camera}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, probe->GetName(), probe});
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_EQ(probe->transform, SurfaceTransform::ROTATE_90);
    auto expectedMapping = RenderIdentityMatrix();
    expectedMapping.v[0] = expectedMapping.v[5] = 0;
    expectedMapping.v[1]                        = 1;
    expectedMapping.v[4]                        = -1;
    for (uint32_t i = 0; i < 16; ++i) {
        EXPECT_FLOAT_EQ(probe->projection.v[i], camera.projection.v[i]) << i;
        EXPECT_FLOAT_EQ(probe->mapping.v[i], expectedMapping.v[i]) << i;
    }
    EXPECT_NEAR(probe->clip.x, .1875f, 1e-6f);
    EXPECT_NEAR(probe->clip.y, -.15f, 1e-6f);
    EXPECT_FLOAT_EQ(probe->clip.z, .25f);
    EXPECT_FLOAT_EQ(probe->clip.w, 1);
}

TEST_P(RendererRuntimeFeatureTest, DefaultDescriptorCapacityRejectsOversizedFrame)
{
    if (GetParam() == 2)
        GTEST_SKIP() << "DX12 uses a shared resource descriptor heap rather than Vulkan descriptor set limits";
    auto packet = Scene();
    AddStaticBatches(*packet, 300);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::OUT_OF_MEMORY);
}

TEST_P(RendererRuntimeFeatureTest, ConfiguredDescriptorCapacityRendersLargeFramesAcrossLeaseReuse)
{
    Stop();
    events.clear();
    info.resourceDescriptors = 4096;
    info.samplerDescriptors  = 256;
    info.descriptorSets      = 384;
    Create();
    auto packet = Scene();
    AddStaticBatches(*packet, 300);
    Submit(std::move(packet));
    Complete(sequence);
    for (uint32_t i = 0; i < 4; ++i) {
        auto next = Packet();
        next->readbacks.push_back(viewport);
        Submit(std::move(next));
        Complete(sequence);
        Pixel(sequence, viewport, 4, 4, {255, 0, 0});
    }
}

TEST_P(RendererRuntimeProtocolTest, InvalidWorkerConfigurationAndWrongThreadSubmissionAreRejected)
{
    auto invalid          = info;
    invalid.encodeWorkers = UINT32_MAX;
    auto creation         = provider->Create(invalid);
    ASSERT_TRUE(std::holds_alternative<RendererError>(creation));
    EXPECT_EQ(std::get<RendererError>(creation).code, RendererErrorCode::INVALID_ARGUMENT);
    auto               packet = Packet();
    PacketSubmitResult result;
    std::thread        other([&] { result = renderer->TrySubmit(packet); });
    other.join();
    EXPECT_EQ(result.status, PacketSubmitStatus::REJECTED);
    EXPECT_TRUE(packet);
    EXPECT_EQ(renderer->PollEvents({}), 0u);
    Submit(std::move(packet));
    Complete(sequence);
}

TEST_P(RendererRuntimeTest, QueuedResizeFramesRetainTheirOwnOutputVersions)
{
    Stop();
    events.clear();
    info.inflightFrames    = 1;
    info.maxPendingPackets = 16;
    Create();
    Submit(Scene());
    for (uint32_t size = 9; size <= 16; ++size) {
        auto packet = Packet({ResizeViewport{viewport, {size, size + 1}, size - 8}});
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
    }
    renderer->RequestShutdown();
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) { return std::holds_alternative<ViewportReadback>(event); }) == 9;
    }));
    for (const auto &event : events) {
        if (const auto *readback = std::get_if<ViewportReadback>(&event)) {
            const auto width = static_cast<uint32_t>(readback->sequence + 7);
            EXPECT_EQ(readback->extent.width, width);
            EXPECT_EQ(readback->extent.height, width == 8 ? 8u : width + 1);
            EXPECT_EQ(readback->bytes.size(), uint64_t(readback->extent.width) * readback->extent.height * 4);
        }
    }
    EXPECT_TRUE(Until([&] { return Find<RendererStopped>(); }));
}

TEST_P(RendererRuntimeProtocolTest, PrepareKernelFailurePausesOnlyItsSceneAndCanResume)
{
    auto packet = Scene();
    packet->readbacks.clear();
    Matrix4 invalidWorld = RenderIdentityMatrix();
    invalidWorld.v[12]   = std::numeric_limits<float>::max();
    RenderLightDesc invalidLight{{1, 1, 1}, 1, std::numeric_limits<float>::max()};
    packet->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, invalidWorld, {}, std::nullopt, nullptr, invalidLight});
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<ScenePrepareFailed>() && Find<RendererFailure>(); }));
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    events.clear();
    const SceneId other{1, 1};
    ViewDesc      camera;
    camera.scene  = other;
    camera.output = viewport;
    auto next     = Packet({CreateScene{other, {}}, CreateView{{1, 1}, camera}});
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    EXPECT_FALSE(Find<ScenePrepareFailed>());
    events.clear();
    auto resume = Packet({SetRenderTransform{{scene, {0, 1}}, RenderIdentityMatrix(), 1}, RemoveRenderLight{{scene, {0, 1}}, 2}, DestroyView{{1, 1}}});
    resume->readbacks.push_back(viewport);
    Submit(std::move(resume));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeTest, DeviceLossDrainsAcceptedPacketsAndAllowsAReplacementRenderer)
{
    const auto epoch = renderer->GetInfo().deviceEpoch;
    {
        EncodeFault fault(*Instance::Get()->GetDevice(), true);
        Submit(Scene());
        ASSERT_TRUE(Until([&] { return Find<RendererStopped>(); }));
        ASSERT_TRUE(Find<RendererFailure>());
        EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::DEVICE_LOST);
        EXPECT_EQ(std::count_if(events.begin(), events.end(),
                                [&](const auto &event) {
                                    const auto *failure = std::get_if<RendererFailure>(&event);
                                    return failure && failure->packetSequence == sequence;
                                }),
                  1);
        EXPECT_FALSE(Find<ViewportReadback>());
        Stop();
    }
    events.clear();
    Create();
    EXPECT_GT(renderer->GetInfo().deviceEpoch, epoch);
    Submit(Scene());
    Complete(sequence);
}

TEST_P(RendererRuntimeTest, PersistentImageAndPoseBorrowersOutliveWriterUntilReaderCompletes)
{
    auto      probe = std::make_shared<PersistentLifetimeFeature>(*Instance::Get()->GetDevice());
    ScopeExit release{[&] { probe->ReleaseGpu(); }};
    ASSERT_TRUE(probe->HoldGpu(1));
    auto writer = Packet();
    writer->featureCommands.push_back(RegisterRenderFeature{{0, 1}, probe->GetName(), probe});
    writer->extensions.push_back({probe->GetName()});
    const auto writerSequence = sequence;
    Submit(std::move(writer));
    ASSERT_TRUE(Until([&] { return probe->submitted == writerSequence; }));
    ASSERT_TRUE(probe->image);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(probe->retainedPose.expired());
    EXPECT_FALSE(Find<FrameCompleted>());
    EXPECT_EQ(probe->allocations, 1u);

    ASSERT_TRUE(probe->HoldGpu(2));
    probe->readOnly = true;
    auto reader     = Packet();
    reader->extensions.push_back({probe->GetName()});
    const auto readerSequence = sequence;
    Submit(std::move(reader));
    ASSERT_TRUE(Until([&] { return probe->submitted == readerSequence; }));
    probe->ReleaseGpu(1);
    Complete(writerSequence);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(probe->retainedPose.expired());
    EXPECT_FALSE(std::any_of(events.begin(), events.end(), [&](const auto &event) {
        const auto *completed = std::get_if<FrameCompleted>(&event);
        return completed && completed->sequence == readerSequence;
    }));
    probe->ReleaseGpu(2);
    Complete(readerSequence);
    EXPECT_FALSE(probe->image->HasBorrowers());
    EXPECT_TRUE(probe->retainedPose.expired());

    ASSERT_TRUE(probe->HoldGpu(3));
    probe->readOnly = false;
    auto reuse      = Packet();
    reuse->extensions.push_back({probe->GetName()});
    Submit(std::move(reuse));
    ASSERT_TRUE(Until([&] { return probe->submitted == sequence; }));
    EXPECT_EQ(probe->allocations, 1u);
    renderer->RequestShutdown();
    EXPECT_FALSE(Until([&] { return Find<RendererStopped>() != nullptr; }, 50ms));
    EXPECT_EQ(probe->retired, 0u);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(probe->retainedPose.expired());
    probe->ReleaseGpu(3);
    Complete(sequence);
    ASSERT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }));
    EXPECT_EQ(probe->retired, 1u);
    EXPECT_FALSE(probe->borrowedAtRetirement);
    EXPECT_TRUE(probe->retainedPose.expired());
}

TEST_P(RendererRuntimeTest, TerminalCompletionFailureCancelsEncodingBeforeDiscardAndRetirement)
{
    auto initial = Scene();
    // Provide enough draws to exceed the small-frame inline fast-path threshold and exercise worker encoding.
    AddStaticBatches(*initial, 40);
    Submit(std::move(initial));
    Complete(sequence);
    events.clear();
    auto probe        = std::make_shared<PersistentLifetimeFeature>(*Instance::Get()->GetDevice());
    probe->retainPose = false;
    WorkerEncodingGate gate(*Instance::Get()->GetDevice(), *probe);
    CompletionFault    fault(*Instance::Get()->GetDevice());
    ScopeExit          release{[&] {
        probe->blockEncoding = false;
        probe->ReleaseGpu();
        renderer->RequestShutdown();
        EXPECT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }));
    }};
    ASSERT_TRUE(probe->HoldGpu(1));
    auto accepted = Packet();
    accepted->featureCommands.push_back(RegisterRenderFeature{{0, 1}, probe->GetName(), probe});
    accepted->extensions.push_back({probe->GetName()});
    const auto acceptedSequence = sequence;
    Submit(std::move(accepted));
    ASSERT_TRUE(Until([&] { return probe->submitted == acceptedSequence; }));
    probe->entered       = false;
    probe->exited        = false;
    probe->blockEncoding = true;
    auto cancelled       = Packet();
    cancelled->extensions.push_back({probe->GetName()});
    const auto cancelledSequence = sequence;
    Submit(std::move(cancelled));
    ASSERT_TRUE(Until([&] { return probe->entered.load(); }));
    ASSERT_TRUE(probe->image);
    EXPECT_TRUE(probe->image->HasBorrowers());
    fault.armed = true;
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }));
    EXPECT_EQ(Find<RendererFailure>()->packetSequence, acceptedSequence);
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::DEVICE_LOST);
    EXPECT_EQ(probe->submitted, acceptedSequence);
    EXPECT_EQ(probe->discardCount, 0u);
    EXPECT_EQ(probe->retired, 0u);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(Find<RendererStopped>());
    probe->blockEncoding = false;
    ASSERT_TRUE(Until([&] { return probe->discarded == cancelledSequence; }));
    EXPECT_TRUE(probe->discardedAfterDrain);
    EXPECT_EQ(probe->discardCount, 1u);
    EXPECT_EQ(probe->submitted, acceptedSequence);
    EXPECT_FALSE(probe->image->HasBorrowers());
    EXPECT_EQ(probe->retired, 0u);
    probe->ReleaseGpu();
    ASSERT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }));
    EXPECT_EQ(probe->retired, 1u);
    EXPECT_FALSE(probe->borrowedAtRetirement);
    EXPECT_FALSE(Find<FrameCompleted>());
    for (const auto target : {acceptedSequence, cancelledSequence})
        EXPECT_EQ(std::count_if(events.begin(), events.end(),
                                [&](const auto &event) {
                                    const auto *failure = std::get_if<RendererFailure>(&event);
                                    return failure && failure->packetSequence == target;
                                }),
                  1);
}

INSTANTIATE_TEST_SUITE_P(Windows, RendererRuntimeTest, testing::Values(0u, 1u, 2u));
INSTANTIATE_TEST_SUITE_P(WindowsFeature, RendererRuntimeFeatureTest, testing::Values(0u, 2u));
INSTANTIATE_TEST_SUITE_P(WindowsProtocol, RendererRuntimeProtocolTest, testing::Values(0u));
INSTANTIATE_TEST_SUITE_P(WindowsVulkan, RendererRuntimeVulkanTest, testing::Values(0u, 1u));
INSTANTIATE_TEST_SUITE_P(WindowsBenchmark, RendererRuntimeBenchmarkTest, testing::Values(0u, 1u, 2u));

TEST_P(RendererRuntimeTest, B14OwnedAtlasRevisionsRoundedClippingAndRelease)
{
    editor::UiSnapshotProducer producer(renderer->GetInfo().deviceEpoch);
    ui::UIImageData            red{2, 2, std::vector<uint8_t>(16)};
    for (size_t i = 0; i < 16; i += 4) {
        red.pixels[i]     = 255;
        red.pixels[i + 3] = 255;
    }
    const auto texture = producer.RegisterTexture(red);
    ASSERT_GE(texture, 2u);
    auto packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {32, 32}}}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    ui::UIPaintContext paint;
    const auto         snapshot = [&](FramePacket &target) {
        paint.Begin({0, 0, 32, 32});
        paint.AddTexturedQuad({0, 0, 32, 32}, {0, 0, 1, 1}, texture, 0xFFFFFFFF);
        paint.PushClip({0, 0, 16, 32});
        paint.AddRoundedRect({4, 4, 28, 28}, 0xFF00FF00, 8);
        paint.PopClip();
        auto encoded = producer.Snapshot(Name("ui"), viewport, {32, 32}, paint.GetDrawData(), {});
        EXPECT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
        target.extensions.push_back(std::get<FrameExtensionPayload>(std::move(encoded)));
        target.readbacks.push_back(viewport);
        producer.Flush(target);
    };
    snapshot(*packet);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *first = Pixels(sequence, viewport);
    ASSERT_TRUE(first);
    EXPECT_GT(first->bytes[(16 * 32 + 8) * 4 + 1], 240); // Inside the rounded shape.
    EXPECT_GT(first->bytes[(16 * 32 + 24) * 4], 240);    // Outside the clip.
    EXPECT_GT(first->bytes[(4 * 32 + 4) * 4], 240);      // Rounded corner preserves the image.
    auto blue = red;
    for (size_t i = 0; i < 16; i += 4) {
        blue.pixels[i]     = 0;
        blue.pixels[i + 2] = 255;
    }
    producer.UpdateTexture(texture, blue);
    packet = Packet();
    snapshot(*packet);
    ASSERT_EQ(packet->releasedResources.size(), 1u);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *second = Pixels(sequence, viewport);
    ASSERT_TRUE(second);
    EXPECT_GT(second->bytes[(16 * 32 + 24) * 4 + 2], 240);
    EXPECT_LT(second->bytes[(16 * 32 + 24) * 4], 10);
    producer.ReleaseTexture(texture);
    packet = Packet();
    producer.Flush(*packet);
    ASSERT_EQ(packet->releasedResources.size(), 1u);
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_EQ(producer.CpuBytes(), 4u);
}

TEST(UiSnapshotProducerTest, B14InvalidAtlasUpdateReportsErrorWithoutReplacingOwnedPixels)
{
    editor::UiSnapshotProducer producer(1);
    const auto                 texture = producer.RegisterTexture({1, 1, {255, 0, 0, 255}});
    ASSERT_GE(texture, 2u);
    producer.UpdateTexture(texture, {2, 2, {0, 0, 255, 255}});
    EXPECT_EQ(producer.CpuBytes(), 8u);
    const auto result = producer.Snapshot(Name("ui"), {0, 1}, {32, 32}, {}, {});
    ASSERT_TRUE(std::holds_alternative<RendererError>(result));
    EXPECT_EQ(std::get<RendererError>(result).code, RendererErrorCode::INVALID_ARGUMENT);
}

TEST_P(RendererRuntimeTest, DepthOnlySelectedSubresourceIsSampledAfterParallelDrawsAndLoad)
{
    auto packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    packet->featureCommands.push_back(
        RegisterRenderFeature{{0, 1}, Name("depth.sample"), std::make_shared<DepthSamplingFeature>(renderer->GetInfo())});
    FrameExtensionPayload payload;
    payload.feature = Name("depth.sample");
    payload.outputs = {viewport};
    packet->extensions.push_back(std::move(payload));
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *pixels = Pixels(sequence, viewport);
    ASSERT_TRUE(pixels);
    EXPECT_NEAR(pixels->bytes[(4 * 8 + 2) * 4], 64, 1);
    EXPECT_EQ(pixels->bytes[(4 * 8 + 6) * 4], 255);
}

TEST_P(RendererRuntimeTest, OffCameraCasterAndLightShadowFlagsChangeReceiverPixels)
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
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    ShaderRef reference;
    reference.relativePath = "aurora/materials/Lit.slang";
    const auto compiled    = CompileShaderTechnique(files, info.backend, {{reference.relativePath, "VSMain"}, {reference.relativePath, "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled))
        << (std::get_if<RendererError>(&compiled) ? std::get<RendererError>(compiled).message : "");
    auto mesh = Mesh(), material = Material();
    material.material                                   = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 1, 1, 1});
    material.material->techniques.front().program.depth = {true, true, CompareOp::LESS_OR_EQUAL};
    auto shadowProgram =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Shadow.slang", "VSMain"}, {"aurora/materials/Shadow.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(shadowProgram));
    auto shadowCode  = std::get<RenderTechniqueData>(std::move(shadowProgram));
    shadowCode.depth = {true, true, CompareOp::LESS_OR_EQUAL};
    {
        RenderMaterialTechnique technique;
        technique.tag     = Name("shadow");
        technique.program = std::move(shadowCode);
        material.material->techniques.push_back(std::move(technique));
    }
    TestEntity receiver;
    receiver.mesh          = {mesh.resource, 1};
    receiver.material      = {material.resource, 1};
    receiver.world.v[14]   = .8f;
    receiver.receiveShadow = true;
    auto caster            = receiver;
    caster.world.v[0] = caster.world.v[5] = .35f;
    caster.world.v[12]                    = 1.6f;
    caster.world.v[14]                    = .2f;
    caster.castShadow                     = true;
    RenderLightDesc light;
    light.kind       = RenderLightKind::DIRECTIONAL;
    light.direction  = {-0.936329f, 0, 0.351123f};
    light.intensity  = 2;
    light.castShadow = true;
    auto  initial    = Scene();
    auto &camera     = std::get<CreateView>(initial->commands[2]).desc;
    camera.cameraPosition = {0, 0, -1};
    initial->commands.emplace_back(receiver.Create({scene, {0, 1}}));
    initial->commands.emplace_back(caster.Create({scene, {1, 1}}));
    initial->commands.emplace_back(CreateRenderEntity{{scene, {2, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
    initial->commands.emplace_back(ResourceCpuReady{std::move(mesh)});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(initial));
    Complete(sequence);
    const auto sample = [&](std::vector<RenderCommand> commands) {
        auto packet = Packet(std::move(commands));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence);
        const auto *pixels = Pixels(sequence, viewport);
        EXPECT_NE(pixels, nullptr);
        return pixels ? pixels->bytes[(4 * 8 + 4) * 4] : uint8_t{0};
    };
    const auto shadowed = sample({});
    EXPECT_NEAR(shadowed, 8, 2);
    light.castShadow = false;
    const auto lit   = sample({SetRenderLight{{scene, {2, 1}}, light, 1}});
    EXPECT_GT(lit, 150);
    light.intensity = 0;
    const auto dark = sample({SetRenderLight{{scene, {2, 1}}, light, 2}});
    EXPECT_NEAR(dark, 8, 2);
    light.intensity        = 2;
    light.castShadow       = true;
    receiver.receiveShadow = false;
    EXPECT_NEAR(sample({SetRenderLight{{scene, {2, 1}}, light, 3}, SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), 1}}), lit, 2);
    receiver.receiveShadow = true;
    EXPECT_NEAR(sample({SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), 2}, DestroyRenderEntity{{scene, {1, 1}}}}), lit, 2);
    EXPECT_TRUE(Until([&] { return Find<EntityDestroyed>() != nullptr; }));
    // A sloped receiver must remain lit when it also writes the shadow map.
    uint64_t shadowRevision = 4;
    for (const float slope : {2.5f, 8.f}) {
        light.direction = {-slope, .3f, 1};
        for (const float offset : {.013f, .027f, .041f}) {
            receiver.world.v[12]  = offset;
            receiver.castShadow   = false;
            const auto unshadowed = sample({SetRenderLight{{scene, {2, 1}}, light, ++shadowRevision},
                                            SetRenderTransform{{scene, {0, 1}}, receiver.world, ++shadowRevision},
                                            SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), ++shadowRevision}});
            receiver.castShadow   = true;
            EXPECT_NEAR(sample({SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), ++shadowRevision}}), unshadowed, 2)
                << "slope=" << slope << " offset=" << offset;
        }
    }
    receiver.castShadow  = false;
    receiver.world.v[12] = 0;
    light.direction      = {-0.936329f, 0, 0.351123f};
    sample({SetRenderLight{{scene, {2, 1}}, light, ++shadowRevision},
            SetRenderTransform{{scene, {0, 1}}, receiver.world, ++shadowRevision},
            SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), ++shadowRevision}});
    ASSERT_TRUE(files.AddVirtualFile("custom/Shadow.slang", R"(
        #include <aurora/pipeline/GlobalBlock.slangh>
        #include <aurora/pipeline/ShadowPass.slangh>
        #include <aurora/pipeline/SceneBatch.slangh>
        float4 ProjectCaster(float3 p : POSITION) : SV_Position { return mul(gShadowPass.lightViewProjection, mul(gSceneBatch.world, float4(p, 1))); }
        void DiscardCaster() { if (gGlobal.frameTime.y >= 0) discard; }
    )"));
    ASSERT_TRUE(files.AddVirtualFile("custom/Shadow.slang.json", R"({"entries":["ProjectCaster","DiscardCaster"],"variants":[]})"));
    const auto custom =
        CompileShaderTechnique(files, info.backend, {{"custom/Shadow.slang", "ProjectCaster"}, {"custom/Shadow.slang", "DiscardCaster"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(custom));
    auto transparent     = Material();
    transparent.resource = Key(1490);
    transparent.material = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 1, 1, 1});
    auto alphaShadow     = std::get<RenderTechniqueData>(custom);
    alphaShadow.depth    = {true, true, CompareOp::LESS_OR_EQUAL};
    {
        RenderMaterialTechnique technique;
        technique.tag     = Name("shadow");
        technique.program = std::move(alphaShadow);
        transparent.material->techniques.push_back(std::move(technique));
    }
    caster.material = {transparent.resource, 1};
    EXPECT_NEAR(sample({ResourceCpuReady{std::move(transparent)}, caster.Create({scene, {3, 1}})}), lit, 2);
    Stop();
}

TEST_P(RendererRuntimeTest, ScenePositiveYStaysAboveCenterWithAndWithoutHdr)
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
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    const auto compiled =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Unlit.slang", "VSMain"}, {"aurora/materials/Unlit.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto material            = Material();
    material.material        = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 0, 0, 1});
    auto       initial = Scene();
    TestEntity entity;
    entity.mesh       = {Key(1201), 1};
    entity.material   = {material.resource, 1};
    entity.world.v[0] = entity.world.v[5] = .25f;
    entity.world.v[13]                    = .5f;
    initial->commands.emplace_back(entity.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(initial));
    Complete(sequence);
    for (uint32_t hdr : {0u, 1u}) {
        auto packet = Packet();
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {hdr, 0}));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence);
        ASSERT_TRUE(Until([&] { return Pixels(sequence, viewport) != nullptr; }));
        Pixel(sequence, viewport, 4, 1, {hdr ? 188 : 255, 0, 0});
        Pixel(sequence, viewport, 4, 6, {0, 0, 0});
    }
    Stop();
}

TEST_P(RendererRuntimeTest, HdrExposureAndResizeKeepQueuedSceneValuesIndependent)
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
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    const auto compiled =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Unlit.slang", "VSMain"}, {"aurora/materials/Unlit.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto material            = Material();
    material.material        = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {4, 1, .25f, 1});
    auto       initial = Scene();
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {material.resource, 1};
    initial->commands.emplace_back(entity.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(initial));
    Complete(sequence);
    auto first = Packet();
    first->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {1, 0}));
    first->readbacks.push_back(viewport);
    const auto baseline = first->sequence;
    Submit(std::move(first));
    auto next = Packet({ResizeViewport{viewport, {12, 6}, 1}});
    next->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {1, -2}));
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    ASSERT_TRUE(Until([&] { return Pixels(baseline, viewport) && Pixels(sequence, viewport); }));
    const auto *before = Pixels(baseline, viewport);
    const auto *after  = Pixels(sequence, viewport);
    ASSERT_EQ(before->bytes.size(), 8u * 8u * 4u);
    ASSERT_EQ(after->bytes.size(), 12u * 6u * 4u);
    const auto *a = before->bytes.data() + (4 * 8 + 4) * 4;
    const auto *b = after->bytes.data() + (3 * 12 + 6) * 4;
    EXPECT_NEAR(a[0], 231, 2);
    EXPECT_NEAR(a[1], 188, 2);
    EXPECT_NEAR(a[2], 124, 2);
    EXPECT_NEAR(b[0], 188, 2);
    EXPECT_NEAR(b[1], 124, 2);
    EXPECT_NEAR(b[2], 69, 2);
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, PhysicalSurfaceBrdfBoundsWhiteFurnaceEnergy)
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
    } compiler;
    const std::string source  = R"(
#include <aurora/pipeline/OpaquePass.slangh>
#include <aurora/pipeline/SceneBatch.slangh>
#include <aurora/materials/SurfaceLighting.slang>
float4 VSMain(float3 position : POSITION) : SV_Position {
    return mul(gOpaquePass.viewProjection, mul(gSceneBatch.world, float4(position,1)));
}
float4 FSMain(float4 position : SV_Position) : SV_Target {
    float metallic = position.x < 4.0 ? 0.0 : 1.0;
    float roughness = position.y < 4.0 ? 0.35 : 1.0;
    float NoV = ((uint)position.x & 1u) == 0u ? 1.0 : 0.1;
    float3 eye = float3(sqrt(1.0 - NoV * NoV), 0, NoV);
    float3 energy = 0;
    for (uint y = 0; y < 64; ++y) {
        float NoL = (float(y) + 0.5) / 64.0;
        float radius = sqrt(1.0 - NoL * NoL);
        for (uint x = 0; x < 64; ++x) {
            float phi = (float(x) + 0.5) * (2.0 * SURFACE_PI / 64.0);
            float3 light = float3(radius * cos(phi), radius * sin(phi), NoL);
            energy += SurfaceDirectBrdf(float3(0,0,1), eye, light, float3(1), roughness, metallic) * NoL;
        }
    }
    return float4(energy * (SURFACE_PI / 4096.0), 1);
})";
    auto              program = CompileHostRaster(renderer->GetInfo(), source);
    ASSERT_TRUE(program.vertex && program.fragment);
    RenderResourcePayload material;
    material.resource       = Key(1202);
    material.format         = Name("runtime-material");
    auto &technique         = material.material.emplace().techniques.emplace_back();
    technique.tag           = Name("opaque");
    technique.program       = std::move(program);
    auto       packet = Scene();
    TestEntity entity;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    entity.world.v[14] = .5f;
    packet->commands.emplace_back(entity.Create({scene, {0, 1}}));
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    packet->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(packet));
    Complete(sequence, 60s);
    const auto *pixels = Pixels(sequence, viewport);
    ASSERT_TRUE(pixels);
    for (const uint32_t y : {2u, 5u}) {
        for (const uint32_t x : {2u, 3u, 4u, 5u}) {
            const auto value = pixels->bytes[(y * 8 + x) * 4];
            EXPECT_LE(value, 130) << "furnace x=" << x << " y=" << y;
            EXPECT_GT(value, x < 4 ? 45 : 25) << "furnace x=" << x << " y=" << y;
        }
    }
}

TEST_P(RendererRuntimeFeatureTest, ProductionLitUsesPhysicalUnitsInverseSquareMetalnessAndRoughness)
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
    } compiler;
    const std::string source  = R"(
#define VSMain ProductionVSMain
#define FSMain ProductionFSMain
#include <aurora/materials/Lit.slang>
#undef VSMain
#undef FSMain
SceneVarying VSMain(float3 position : POSITION) { return ProductionVSMain(position); }
float4 FSMain(SceneVarying input) : SV_Target {
    return ShadeLitSurface(float3(0), float3(0,0,-1), gMaterial.tint, gMaterial.surface.x, gMaterial.surface.y);
})";
    auto              program = CompileHostRaster(renderer->GetInfo(), source);
    ASSERT_TRUE(program.vertex && program.fragment);
    auto material                                                    = Material();
    material.material                                                = TestSceneMaterial(std::move(program), {.18f, .18f, .18f, 1});
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{1, 0, 0, 0});
    auto initial                                                     = Scene();
    std::get<CreateView>(initial->commands[2]).desc.cameraPosition   = {0, 0, -1};
    TestEntity entity;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    entity.world.v[14] = .5f;
    RenderLightDesc light;
    light.kind      = RenderLightKind::POINT;
    light.unit      = RenderLightUnit::PHOTOMETRIC;
    light.range     = 1000;
    light.intensity = 80000;
    Matrix4 lightWorld = RenderIdentityMatrix();
    lightWorld.v[14]   = -1;
    initial->commands.emplace_back(entity.Create({scene, {0, 1}}));
    initial->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, lightWorld, {}, std::nullopt, nullptr, light});
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{material});
    initial->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {0, 0, 0}));
    Submit(std::move(initial));
    Complete(sequence, 60s);
    const auto sample = [&]() {
        auto packet = Packet();
        packet->releasedResources.push_back(material.resource);
        material.resource.revision = packet->sequence;
        entity.material            = {material.resource, packet->sequence};
        packet->commands.emplace_back(ResourceCpuReady{material});
        packet->commands.emplace_back(SetRenderMesh{{scene, {0, 1}}, entity.MeshDesc(), packet->sequence});
        packet->commands.emplace_back(SetRenderTransform{{scene, {1, 1}}, lightWorld, packet->sequence * 2});
        packet->commands.emplace_back(SetRenderLight{{scene, {1, 1}}, light, packet->sequence * 2 + 1});
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {0, 0, 0}));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence);
        const auto *pixels = Pixels(sequence, viewport);
        EXPECT_NE(pixels, nullptr);
        std::array<uint8_t, 3> rgb{};
        if (pixels)
            std::copy_n(pixels->bytes.data() + (4 * 8 + 4) * 4, 3, rgb.data());
        return rgb;
    };
    const auto nearLight = sample();
    EXPECT_NEAR(nearLight[0], 114, 2);
    lightWorld.v[14]    = -2;
    const auto farLight = sample();
    EXPECT_NEAR(static_cast<float>(nearLight[0]) / std::max<uint8_t>(farLight[0], 1), 4.f, .2f);
    light.kind      = RenderLightKind::DIRECTIONAL;
    light.direction = {0, 0, 1};
    EXPECT_NEAR(sample()[0], nearLight[0], 2);
    light.kind      = RenderLightKind::POINT;
    light.unit      = RenderLightUnit::LEGACY_RELATIVE;
    light.intensity = 1;
    const auto legacyFar = sample();
    lightWorld.v[14]     = -1;
    EXPECT_NEAR(sample()[0], legacyFar[0], 1);
    light.kind      = RenderLightKind::DIRECTIONAL;
    light.unit      = RenderLightUnit::PHOTOMETRIC;
    light.intensity = 100;
    material.material->techniques.front().parameters.values[0].value = MakeShaderData(Vector4{.8f, .1f, .02f, 1});
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{.25f, 1, 0, 0});
    const auto metal                                                 = sample();
    EXPECT_GT(metal[0], 35);
    EXPECT_LT(metal[1], 8);
    EXPECT_LT(metal[2], 3);
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{1, 1, 0, 0});
    EXPECT_LT(sample()[0], 2);
    light.intensity  = 0;
    const auto unlit = sample();
    EXPECT_EQ(unlit, (std::array<uint8_t, 3>{0, 0, 0}));
}

TEST_P(RendererRuntimeFeatureTest, AuthoredSpecularWithoutWeatherGeneratesBoundedDfgAndHonorsOverride)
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
    } compiler;
    const std::string source  = R"(
#define VSMain ProductionVSMain
#define FSMain ProductionFSMain
#include <aurora/materials/Lit.slang>
#undef VSMain
#undef FSMain
SceneVarying VSMain(float3 position : POSITION) { return ProductionVSMain(position); }
float4 FSMain(SceneVarying input) : SV_Target {
    float4 lit = ShadeLitSurface(float3(0), float3(0,0,-1), gMaterial.tint, gMaterial.surface.x, gMaterial.surface.y);
    return float4(lit.rgb * 0.5, 1);
})";
    auto              program = CompileHostRaster(renderer->GetInfo(), source);
    ASSERT_TRUE(program.vertex && program.fragment);
    auto material                                                    = Material();
    material.material                                                = TestSceneMaterial(std::move(program), {1, 1, 1, 1});
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{1, 1, 0, 0});
    auto initial                                                     = Scene();
    auto camera                                                      = std::get<CreateView>(initial->commands[2]).desc;
    camera.cameraPosition                                            = {0, 0, -1};
    std::get<CreateView>(initial->commands[2]).desc                  = camera;
    TestEntity entity;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    entity.world.v[14] = .5f;
    RenderLightDesc light;
    light.kind      = RenderLightKind::DIRECTIONAL;
    light.unit      = RenderLightUnit::PHOTOMETRIC;
    light.direction = {0, 0, 1};
    light.intensity = 1000;
    const auto image = [&](RenderResourceKey key, std::array<uint16_t, 4> color) {
        RenderResourcePayload payload;
        payload.resource       = key;
        payload.format         = Name("linear-environment");
        payload.metadata.image = RenderImageLayout{1, 1, 1, 1, RenderImageFormat::RGBA16_FLOAT};
        payload.bytes.resize(sizeof(color));
        std::memcpy(payload.bytes.data(), color.data(), sizeof(color));
        return payload;
    };
    SceneEnvironmentInputs inputs;
    inputs[1] = Key(1401);
    initial->commands.emplace_back(entity.Create({scene, {0, 1}}));
    initial->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{material});
    initial->commands.emplace_back(ResourceCpuReady{image(Key(1401), {0x3c00, 0x3c00, 0x3c00, 0x3c00})});
    initial->commands.emplace_back(ResourceCpuReady{image(Key(1402), {0x3800, 0, 0, 0x3c00})});
    initial->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {0, 0, 1}, inputs));
    Submit(std::move(initial));
    Complete(sequence, 60s);
    const auto sample = [&]() {
        auto packet = Packet();
        packet->releasedResources.push_back(material.resource);
        material.resource.revision = packet->sequence;
        entity.material            = {material.resource, packet->sequence};
        packet->commands.emplace_back(ResourceCpuReady{material});
        packet->commands.emplace_back(SetRenderMesh{{scene, {0, 1}}, entity.MeshDesc(), packet->sequence});
        packet->commands.emplace_back(SetRenderLight{{scene, {1, 1}}, light, packet->sequence});
        packet->commands.emplace_back(UpdateView{view, camera, packet->sequence});
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {0, 0, 1}, inputs));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence);
        const auto *pixels = Pixels(sequence, viewport);
        EXPECT_NE(pixels, nullptr);
        return pixels ? pixels->bytes[(4 * 8 + 4) * 4] : uint8_t{0};
    };
    // A rough white conductor reflects about 0.307 of a uniform environment at normal incidence.
    EXPECT_NEAR(sample(), 40, 3);
    light.intensity = 0;
    camera.cameraPosition                                            = {std::sqrt(1.f - .0078125f * .0078125f), 0, -.0078125f};
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{.5546875f, 1, 0, 0});
    const auto grazing                                               = sample();
    EXPECT_LE(grazing, 129);
    EXPECT_GE(grazing, 120);
    inputs[2] = Key(1402);
    EXPECT_NEAR(sample(), 64, 1);
}

TEST_P(RendererRuntimeFeatureTest, EnvironmentInputsUseNeutralDefaultsExactVersionsAndPrefilteredMip)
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
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    ShaderRef reference;
    reference.relativePath = "aurora/materials/Lit.slang";
    const auto compiled    = CompileShaderTechnique(files, info.backend, {{reference.relativePath, "VSMain"}, {reference.relativePath, "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto material                                                  = Material();
    material.material                                              = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 1, 1, 1});
    auto initial                                                   = Scene();
    std::get<CreateView>(initial->commands[2]).desc.cameraPosition = {0, 0, -1};
    TestEntity entity;
    entity.world.v[14] = .5f;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    initial->commands.emplace_back(entity.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    const auto image = [&](RenderResourceKey key, RenderImageLayout layout, std::array<uint16_t, 4> color) {
        RenderResourcePayload payload;
        payload.resource       = key;
        payload.format         = Name("linear-environment");
        payload.metadata.image = layout;
        payload.bytes.resize(*RenderImageByteSize(layout));
        for (size_t offset = 0; offset < payload.bytes.size(); offset += sizeof(color))
            std::memcpy(payload.bytes.data() + offset, color.data(), sizeof(color));
        return payload;
    };
    const auto queue = [&](SceneEnvironmentInputs inputs, std::vector<RenderCommand> commands = {}, float intensity = 1.f) {
        auto packet = Packet(std::move(commands));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {1, 0, intensity}, inputs));
        packet->readbacks.push_back(viewport);
        const auto submitted = packet->sequence;
        Submit(std::move(packet));
        return submitted;
    };
    const auto expect = [&](uint64_t submitted, std::array<uint8_t, 3> expected) {
        ASSERT_TRUE(Until([&] { return Pixels(submitted, viewport) != nullptr; }));
        const auto *pixel = Pixels(submitted, viewport)->bytes.data() + (4 * 8 + 4) * 4;
        for (size_t i = 0; i < expected.size(); ++i)
            EXPECT_NEAR(pixel[i], expected[i], 2);
    };
    SceneEnvironmentInputs inputs{Key(1301), {}, {}};
    const auto             pending = queue(inputs);
    Complete(pending);
    expect(pending, {44, 44, 44});
    const RenderImageLayout imageLayout{2, 1, 2, 1, RenderImageFormat::RGBA16_FLOAT};
    // Half-float constants: 4, 1 and 0.5 preserve radiance above the UNORM range.
    const auto red   = queue(inputs, {ResourceCpuReady{image(Key(1301), imageLayout, {0x4400, 0, 0, 0x3c00})}});
    inputs[0]        = Key(1301, 2);
    const auto green = queue(inputs, {ResourceCpuReady{image(Key(1301, 2), imageLayout, {0, 0x3c00, 0, 0x3c00})}});
    Complete(green);
    expect(red, {228, 0, 0});
    expect(green, {0, 182, 0});
    auto                          specular = image(Key(1303), {4, 2, 3, 1, RenderImageFormat::RGBA16_FLOAT}, {0, 0, 0, 0x3c00});
    const std::array<uint16_t, 4> blue{0, 0, 0x4e40, 0x3c00}; // 25 in mip 1; base and final mip remain black.
    for (size_t texel = 8; texel < 10; ++texel)
        std::memcpy(specular.bytes.data() + texel * 8, blue.data(), 8);
    inputs          = {Key(1302), Key(1303), Key(1304)};
    const auto spec = queue(inputs, {ResourceCpuReady{image(Key(1302), imageLayout, {0, 0, 0, 0x3c00})}, ResourceCpuReady{std::move(specular)},
                                     ResourceCpuReady{image(Key(1304), imageLayout, {0x3800, 0, 0, 0x3c00})}});
    Complete(spec);
    expect(spec, {0, 0, 156});
    const auto disabled = queue(inputs, {}, 0);
    Complete(disabled);
    expect(disabled, {0, 0, 0});
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, DynamicSkyProbesKeepViewsAndQueuedRevisionsIndependentAndHonorAuthoredOverride)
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
    } compiler;
    class MediumInput final : public ISceneRenderExtension {
    public:
        Name GetName() const override
        {
            return Name("test.sky-medium");
        }
        bool RequiresDepth() const override
        {
            return false;
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
        {
            if (payload.outputs.size() != 1 || payload.bytes.size() != sizeof(SceneHeightFog))
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid test medium payload"};
            SceneHeightFog medium;
            std::memcpy(&medium, payload.bytes.data(), sizeof(medium));
            return ValidateSceneHeightFog(medium);
        }
        std::variant<RendererError, std::optional<SceneHeightFog>> DescribeMedium(const FrameExtensionPayload &payload) const override
        {
            if (const auto error = Validate(payload))
                return *error;
            SceneHeightFog medium;
            std::memcpy(&medium, payload.bytes.data(), sizeof(medium));
            return std::optional<SceneHeightFog>{medium};
        }
        FrameOperationResult Build(FrameGraphBuildContext &, const SceneRenderStageContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
    };
    const ViewportId second{1, 1};
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    const auto compiled =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Lit.slang", "VSMain"}, {"aurora/materials/Lit.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto material          = Material();
    material.material      = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 1, 1, 1});
    auto  initial          = Scene();
    auto &camera           = std::get<CreateView>(initial->commands[2]).desc;
    camera.cameraPosition  = {0, 100, -1};
    camera.view.v[13]      = -100;
    camera.view.v[14]      = 1;
    ViewDesc other         = camera;
    other.output           = second;
    other.cameraPosition.y = 5000;
    other.view.v[13]       = -5000;
    initial->commands.emplace_back(CreateViewport{second, {ViewportKind::OFFSCREEN, {8, 8}}});
    initial->commands.emplace_back(CreateView{{1, 1}, other});
    for (uint32_t i = 0; i < 2; ++i) {
        TestEntity entity;
        entity.world.v[13] = i ? 5000.f : 100.f;
        entity.world.v[14] = -.5f;
        entity.mesh        = {Key(1201), 1};
        entity.material    = {material.resource, 1};
        initial->commands.emplace_back(entity.Create({scene, {i, 1}}));
    }
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    initial->featureCommands.emplace_back(RegisterSceneExtension{{10, 1}, {63, 1}, std::make_shared<MediumInput>()});
    Submit(std::move(initial));
    Complete(sequence);
    const auto sky = [](ViewportId output, Vector3 beam) {
        SceneHeightFog medium;
        medium.volume.steps       = 16;
        medium.volume.lightSteps  = 4;
        medium.volume.rayleigh    = {0.00001f, 0.00001f, 0.00001f};
        medium.volume.sunRadiance = beam;
        medium.volume.ambient     = 0;
        FrameExtensionPayload payload;
        payload.feature = Name("test.sky-medium");
        payload.outputs = {output};
        payload.bytes.resize(sizeof(medium));
        std::memcpy(payload.bytes.data(), &medium, sizeof(medium));
        return payload;
    };
    const auto queue = [&](bool swapped, const SceneEnvironmentInputs &authored, std::vector<RenderCommand> commands = {}) {
        auto packet = Packet(std::move(commands));
        packet->extensions.push_back(sky(viewport, swapped ? Vector3{0, 0, 8} : Vector3{8, 0, 0}));
        packet->extensions.push_back(sky(second, swapped ? Vector3{8, 0, 0} : Vector3{0, 0, 8}));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {1, 3, authored[0] ? 1.f : 0.f}, authored));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), second, {1, 3, 0}));
        packet->readbacks    = {viewport, second};
        const auto submitted = packet->sequence;
        Submit(std::move(packet));
        return submitted;
    };
    const auto redBlue = queue(false, {});
    Complete(redBlue, 60s);
    const auto blueRed      = queue(true, {});
    const auto redBlueAgain = queue(false, {});
    Complete(redBlueAgain);
    const auto expectChannel = [&](uint64_t submitted, ViewportId output, uint32_t channel) {
        ASSERT_TRUE(Until([&] { return Pixels(submitted, output) != nullptr; }));
        const auto *pixel = Pixels(submitted, output)->bytes.data() + (4 * 8 + 4) * 4;
        EXPECT_GT(pixel[channel], 30);
        EXPECT_LT(pixel[(channel + 1) % 3], 2);
        EXPECT_LT(pixel[(channel + 2) % 3], 2);
    };
    expectChannel(redBlue, viewport, 0);
    expectChannel(redBlue, second, 2);
    expectChannel(blueRed, viewport, 2);
    expectChannel(blueRed, second, 0);
    expectChannel(redBlueAgain, viewport, 0);
    expectChannel(redBlueAgain, second, 2);
    RenderResourcePayload green;
    green.resource       = Key(1350);
    green.format         = Name("linear-environment");
    green.metadata.image = RenderImageLayout{1, 1, 1, 1, RenderImageFormat::RGBA16_FLOAT};
    const std::array<uint16_t, 4> texel{0, 0x3c00, 0, 0x3c00};
    green.bytes.resize(sizeof(texel));
    std::memcpy(green.bytes.data(), texel.data(), sizeof(texel));
    const auto overrideSky = queue(false, {Key(1350), {}, {}}, {ResourceCpuReady{std::move(green)}});
    Complete(overrideSky);
    expectChannel(overrideSky, viewport, 1);
    expectChannel(overrideSky, second, 2);
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, UiRepeatedBindingsShareDescriptorsAcrossDifferentClips)
{
    editor::UiSnapshotProducer producer(renderer->GetInfo().deviceEpoch);
    auto                       packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {32, 32}}}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    ui::UIPaintContext paint;
    paint.Begin({0, 0, 32, 32});
    for (uint32_t i = 0; i < 300; ++i) {
        paint.PushClip({0, 0, i % 2 ? 31.f : 32.f, 32});
        paint.AddRoundedRect({0, 0, 32, 32}, 0xFF00FF00, 2);
        paint.PopClip();
    }
    ASSERT_GT(paint.GetDrawData().commands.size(), 128u);
    auto encoded = producer.Snapshot(Name("ui"), viewport, {32, 32}, paint.GetDrawData(), {});
    ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
    packet->extensions.push_back(std::get<FrameExtensionPayload>(std::move(encoded)));
    packet->readbacks.push_back(viewport);
    producer.Flush(*packet);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *pixels = Pixels(sequence, viewport);
    ASSERT_TRUE(pixels);
    EXPECT_GT(pixels->bytes[(16 * 32 + 16) * 4 + 1], 240);
}

TEST_P(RendererRuntimeFeatureTest, TransformedRoundedUiUsesLayoutCoordinatesAndSurfaceClip)
{
    editor::UiSnapshotProducer producer(renderer->GetInfo().deviceEpoch);
    auto                       packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {64, 64}}}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    ui::UIPaintContext paint;
    paint.Begin({0, 0, 64, 64});
    paint.AddRect({0, 0, 64, 64}, 0xFF0000FF);
    paint.PushTransform({2, 0, 8, 0, 1.5f, 10});
    paint.PushClip({4, 4, 12, 20});
    paint.AddRoundedRect({4, 4, 20, 20}, 0xFF00FF00, 4);
    paint.PopClip();
    paint.PopTransform();
    auto encoded = producer.Snapshot(Name("ui"), viewport, {64, 64}, paint.GetDrawData(), {});
    ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
    packet->extensions.push_back(std::get<FrameExtensionPayload>(std::move(encoded)));
    packet->readbacks.push_back(viewport);
    producer.Flush(*packet);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *pixels = Pixels(sequence, viewport);
    ASSERT_TRUE(pixels);
    EXPECT_GT(pixels->bytes[(28 * 64 + 24) * 4 + 1], 240);
    EXPECT_LT(pixels->bytes[(28 * 64 + 24) * 4], 10);
    EXPECT_GT(pixels->bytes[(16 * 64 + 16) * 4], 240);
    EXPECT_GT(pixels->bytes[(28 * 64 + 40) * 4], 240);
    EXPECT_GT(pixels->bytes[(28 * 64 + 8) * 4], 240);
}

TEST_P(RendererRuntimeFeatureTest, SharedPassLayoutsKeepViewsAndQueuedFrameDataIndependent)
{
    auto             first = Scene();
    const ViewportId second{1, 1}, colorOutput{2, 1};
    ViewDesc         camera;
    camera.scene           = scene;
    camera.output          = second;
    camera.projection.v[0] = 0.25f;
    first->commands.push_back(CreateViewport{second, {ViewportKind::OFFSCREEN, {8, 8}}});
    first->commands.push_back(CreateViewport{colorOutput, {ViewportKind::OFFSCREEN, {8, 8}}});
    first->commands.push_back(CreateView{{1, 1}, camera});
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    first->commands.push_back(entity.Create({scene, {0, 1}}));
    first->commands.push_back(ResourceCpuReady{Mesh()});
    first->commands.push_back(ResourceCpuReady{HostMaterial(renderer->GetInfo(), true, true, false)});
    first->featureCommands.push_back(RegisterRenderFeature{{2, 1}, Name("header.color"), HeaderColor(renderer->GetInfo())});
    first->extensions.push_back(HeaderColorPayload(colorOutput, {0, 1, 0, 1}));
    first->readbacks = {viewport, second, colorOutput};
    Submit(std::move(first));
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [&](const auto &event) {
                   const auto *resource = std::get_if<ResourceStateChanged>(&event);
                   return resource && resource->state == RenderResourceState::RESIDENT &&
                          (resource->resource == Key(1201) || resource->resource == Key(1202));
               }) == 2;
    }));
    auto baseline = Packet();
    baseline->extensions.push_back(HeaderColorPayload(colorOutput, {0, 1, 0, 1}));
    baseline->readbacks = {viewport, second, colorOutput};
    const auto initial  = baseline->sequence;
    Submit(std::move(baseline));
    entity.world.v[0] = 0.25f;
    auto next         = Packet({SetRenderTransform{{scene, {0, 1}}, entity.world, 1}});
    next->extensions.push_back(HeaderColorPayload(colorOutput, {0, 0, 1, 1}));
    next->readbacks = {viewport, second, colorOutput};
    Submit(std::move(next));
    Complete(sequence);
    ASSERT_TRUE(Until([&] { return Pixels(initial, viewport) && Pixels(sequence, colorOutput); }));
    Pixel(initial, viewport, 1, 4, {255, 0, 0});
    Pixel(initial, second, 1, 4, {0, 0, 0});
    Pixel(initial, second, 4, 4, {255, 0, 0});
    Pixel(initial, colorOutput, 1, 4, {0, 255, 0});
    Pixel(sequence, viewport, 1, 4, {0, 0, 0});
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
    Pixel(sequence, colorOutput, 1, 4, {0, 0, 255});
}

TEST_P(RendererRuntimeFeatureTest, SharedBatchShaderCanOmitViewAndUseStaticBatchBinding)
{
    auto  packet           = Scene();
    auto &camera           = std::get<CreateView>(packet->commands[2]).desc;
    camera.projection.v[0] = 0.25f;
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.push_back(entity.Create({scene, {0, 1}}));
    packet->commands.push_back(ResourceCpuReady{Mesh()});
    auto material = HostMaterial(renderer->GetInfo(), false, false, false);
    ASSERT_EQ(material.material->techniques.front().program.reflection.resources.size(), 2u);
    EXPECT_EQ(material.material->techniques.front().program.reflection.resources.front().set, 3u);
    EXPECT_EQ(material.material->techniques.front().program.reflection.resources.front().type, ShaderResourceType::UNIFORM_BUFFER);
    packet->commands.push_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 1, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeProtocolTest, ScenePassRejectsWrongSharedLayoutAndDiscardsItsFrame)
{
    auto packet = Scene();
    AddMesh(*packet);
    auto &material = std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques.front().program;
    ASSERT_FALSE(material.reflection.blocks.empty());
    ASSERT_FALSE(material.reflection.blocks.front().members.empty());
    material.reflection.resources.front().type = ShaderResourceType::STORAGE_IMAGE;
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<ViewportReadback>());
    events.clear();
    auto recover = Scene();
    recover->commands.push_back(DestroyRenderEntity{{scene, {0, 1}}});
    recover->readbacks = {viewport};
    Submit(std::move(recover));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {0, 0, 0});
}

TEST_P(RendererRuntimeProtocolTest, PassUniformRangeMismatchFailsBeforeGpuExecution)
{
    auto packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("header.color"), HeaderColor(renderer->GetInfo(), true)});
    packet->extensions.push_back(HeaderColorPayload(viewport, {1, 0, 0, 1}));
    packet->readbacks = {viewport};
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, MissingScenePassHasNoImplicitRasterFallback)
{
    auto packet = Scene();
    packet->featureCommands.clear();
    AddMesh(*packet);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_NE(Find<RendererFailure>()->error.message.find("rendered RGBA8"), std::string::npos);
    EXPECT_FALSE(Find<ViewportReadback>());
    ASSERT_TRUE(std::any_of(events.begin(), events.end(), [&](const auto &event) {
        const auto *resource = std::get_if<ResourceStateChanged>(&event);
        return resource && resource->resource == Key(1202) && resource->state == RenderResourceState::RESIDENT;
    }));
    events.clear();
    auto next = Packet();
    ASSERT_FALSE(RegisterScenePass(*next, {63, 1}, TestShaderSources()));
    next->readbacks = {viewport};
    Submit(std::move(next));
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [&](const auto &event) {
                   const auto *resource = std::get_if<ResourceStateChanged>(&event);
                   return resource && resource->state == RenderResourceState::RESIDENT && resource->resource == Key(1201);
               }) == 1;
    }));
    auto resident       = Packet();
    resident->readbacks = {viewport};
    Submit(std::move(resident));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeFeatureTest, SharedTextureBindingsKeepProducerOutputsAndQueuedFramesIndependent)
{
    const ViewportId producer{0, 1}, firstOutput{1, 1}, secondOutput{2, 1};
    auto first = Packet({CreateViewport{producer, {ViewportKind::OFFSCREEN, {8, 8}}}, CreateViewport{firstOutput, {ViewportKind::OFFSCREEN, {8, 8}}},
                         CreateViewport{secondOutput, {ViewportKind::OFFSCREEN, {8, 8}}}});
    first->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("header.color"), HeaderColor(renderer->GetInfo())});
    first->featureCommands.push_back(RegisterRenderFeature{{1, 1}, Name("sampled.color"), SampledColor(renderer->GetInfo())});
    first->extensions  = {HeaderColorPayload(producer, {1, 1, 1, 1}),
                          TextureToScreenInput(Name("sampled.color"), firstOutput, ViewOutputRef{producer, 0}, {1, 0, 0, 1}),
                          TextureToScreenInput(Name("sampled.color"), secondOutput, ViewOutputRef{producer, 0}, {0, 1, 0, 1})};
    first->readbacks   = {producer, firstOutput, secondOutput};
    const auto initial = first->sequence;
    Submit(std::move(first));
    auto next        = Packet();
    next->extensions = {HeaderColorPayload(producer, {0, 1, 1, 1}),
                        TextureToScreenInput(Name("sampled.color"), firstOutput, ViewOutputRef{producer, 0}, {0, 0, 1, 1}),
                        TextureToScreenInput(Name("sampled.color"), secondOutput, ViewOutputRef{producer, 0}, {1, 0, 0, 1})};
    next->readbacks  = {producer, firstOutput, secondOutput};
    Submit(std::move(next));
    Complete(sequence);
    Pixel(initial, producer, 4, 4, {255, 255, 255});
    Pixel(initial, firstOutput, 4, 4, {255, 0, 0});
    Pixel(initial, secondOutput, 4, 4, {0, 255, 0});
    Pixel(sequence, producer, 4, 4, {0, 255, 255});
    Pixel(sequence, firstOutput, 4, 4, {0, 0, 255});
    Pixel(sequence, secondOutput, 4, 4, {0, 0, 0});
}

TEST_P(RendererRuntimeFeatureTest, SharedTextureBindingsRejectStaleOutputThenRecoverAfterDiscard)
{
    const ViewportId sampled{1, 1};
    auto first = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}, CreateViewport{sampled, {ViewportKind::OFFSCREEN, {8, 8}}}});
    first->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("header.color"), HeaderColor(renderer->GetInfo())});
    first->featureCommands.push_back(RegisterRenderFeature{{1, 1}, Name("sampled.color"), SampledColor(renderer->GetInfo())});
    first->extensions = {HeaderColorPayload(viewport, {1, 0, 0, 1}),
                         TextureToScreenInput(Name("sampled.color"), sampled, ViewOutputRef{viewport, 1})};
    first->readbacks  = {sampled};
    Submit(std::move(first));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    EXPECT_FALSE(Find<ViewportReadback>());
    events.clear();
    auto recover        = Packet({ResizeViewport{viewport, {16, 8}, 1}});
    recover->extensions = {HeaderColorPayload(viewport, {0, 1, 0, 1}),
                           TextureToScreenInput(Name("sampled.color"), sampled, ViewOutputRef{viewport, 1})};
    recover->readbacks  = {sampled};
    Submit(std::move(recover));
    Complete(sequence);
    Pixel(sequence, sampled, 4, 4, {0, 255, 0});
}

TEST_P(RendererRuntimeFeatureTest, SharedTextureBindingsPinExactAssetVersionsAcrossUploadAndRelease)
{
    const ViewportId other{1, 1};
    const auto       oldKey = Key(1401), newKey = Key(1401, 2);
    const auto       texture = [](RenderResourceKey key, std::vector<uint8_t> rgba) {
        RenderResourcePayload payload;
        payload.resource       = key;
        payload.format         = Name("pass.rgba8");
        payload.bytes          = std::move(rgba);
        payload.metadata.image = RenderImageLayout{1, 1};
        return ResourceCpuReady{std::move(payload)};
    };
    auto first = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}, CreateViewport{other, {ViewportKind::OFFSCREEN, {8, 8}}},
                         texture(oldKey, {255, 0, 0, 255})});
    first->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("sampled.color"), SampledColor(renderer->GetInfo())});
    first->extensions  = {TextureToScreenInput(Name("sampled.color"), viewport, oldKey)};
    first->readbacks   = {viewport};
    const auto initial = first->sequence;
    Submit(std::move(first));
    Complete(initial);
    ASSERT_TRUE(Until([&] {
        return std::any_of(events.begin(), events.end(), [&](const auto &event) {
            const auto *resource = std::get_if<ResourceStateChanged>(&event);
            return resource && resource->resource == oldKey && resource->state == RenderResourceState::RESIDENT;
        });
    }));
    auto next        = Packet({texture(newKey, {0, 0, 255, 255})});
    next->extensions = {TextureToScreenInput(Name("sampled.color"), viewport, oldKey), TextureToScreenInput(Name("sampled.color"), other, newKey)};
    next->releasedResources = {oldKey};
    next->readbacks         = {viewport, other};
    Submit(std::move(next));
    Complete(sequence);
    Pixel(initial, viewport, 4, 4, {255, 0, 0});
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
    Pixel(sequence, other, 4, 4, {0, 0, 255});
}

TEST_P(RendererRuntimeTest, TsaaAcceptedHistoryCutResizeAndMissingMotion)
{
    Stop();
    events.clear();
    info.inflightFrames    = 8;
    info.gpuProfiling      = true;
    info.maxPendingPackets = 16;
    Create();
    ASSERT_EQ(renderer->GetInfo().inflightFrames, 8u);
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
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    auto opaque =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Unlit.slang", "VSMain"}, {"aurora/materials/Unlit.slang", "FSMain"}});
    auto motion =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Motion.slang", "VSMain"}, {"aurora/materials/Motion.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(opaque));
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(motion));
    auto opaqueProgram                       = std::get<RenderTechniqueData>(opaque);
    opaqueProgram.depth                      = {true, true, CompareOp::LESS_OR_EQUAL};
    auto material                            = Material();
    material.material                        = TestSceneMaterial(opaqueProgram, {1, 1, 1, 1});
    auto motionTechnique                     = material.material->techniques.front();
    motionTechnique.tag                      = Name("motion");
    motionTechnique.program                  = std::get<RenderTechniqueData>(motion);
    motionTechnique.program.parameterAliases = material.material->techniques.front().program.parameterAliases;
    motionTechnique.program.depth            = {true, false, CompareOp::EQUAL};
    material.material->techniques.push_back(std::move(motionTechnique));
    auto initial   = Scene();
    auto lifecycle = std::make_shared<LifecycleFaultFeature>();
    initial->featureCommands.push_back(RegisterRenderFeature{{62, 1}, lifecycle->GetName(), lifecycle});
    TestEntity object;
    object.mesh        = {Key(1201), 1};
    object.material    = {material.resource, 1};
    object.world.v[14] = .5f;
    initial->commands.emplace_back(object.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{material});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr             = 1;
    settings.tsaa.mode       = SceneTsaaMode::TSAA;
    settings.tsaa.debug      = SceneTsaaDebug::HISTORY_WEIGHT;
    settings.tsaa.statistics = true;
    const auto sample        = [&](std::vector<RenderCommand> commands = {}) {
        auto frame = Packet(std::move(commands));
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
        if (Find<RendererFailure>() || !Until([&] { return Pixels(sequence, viewport) != nullptr; })) {
            ADD_FAILURE() << "Missing TSAA readback";
            return -1;
        }
        const auto *read = Pixels(sequence, viewport);
        return int(read->bytes[(read->extent.height / 2 * read->extent.width + read->extent.width / 2) * 4]);
    };
    ASSERT_EQ(sample(), 0);
    ASSERT_GT(sample(), 120);
    ASSERT_GT(sample(), 120);
    events.clear();
    auto disabled      = settings;
    disabled.tsaa.mode = SceneTsaaMode::NONE;
    auto failed        = Packet();
    failed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, disabled));
    const auto expectFailure = [&] {
        ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }, 60s));
        EXPECT_FALSE(Pixels(sequence, viewport));
        EXPECT_FALSE(std::ranges::any_of(events, [&](const auto &event) {
            const auto *completed = std::get_if<FrameCompleted>(&event);
            return completed && completed->sequence == sequence;
        }));
        EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
        EXPECT_EQ(lifecycle->discarded, sequence);
        EXPECT_NE(lifecycle->submitted, sequence);
    };
    if (info.backend == API::VULKAN) {
        SubmitFault fault(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()));
        Submit(std::move(failed));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    } else {
        EncodeFault fault(*Instance::Get()->GetDevice());
        Submit(std::move(failed));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    }
    events.clear();
    ASSERT_GT(sample(), 120);
    for (const auto fault : {LifecycleFault::BUILD, LifecycleFault::COMPILE, LifecycleFault::ENCODE}) {
        events.clear();
        lifecycle->fault = fault;
        auto rejected    = Packet();
        rejected->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, disabled));
        rejected->extensions.push_back({lifecycle->GetName()});
        Submit(std::move(rejected));
        expectFailure();
        if (fault == LifecycleFault::COMPILE)
            EXPECT_NE(Find<RendererFailure>()->error.message.find("frame=" + std::to_string(uint32_t(FrameErrorCode::COMPILE_FAILED))),
                      std::string::npos);
        lifecycle->fault = LifecycleFault::NONE;
        events.clear();
        ASSERT_GT(sample(), 120);
    }
    settings.exposure = 1;
    ASSERT_GT(sample(), 120);
    settings.exposure = 0;
    for (uint32_t queued = 0; queued < 16; ++queued) {
        auto frame = Packet();
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
    }
    Complete(sequence, 60s);
    ASSERT_FALSE(Find<RendererFailure>());
    ASSERT_GT(sample(), 120);
    ViewDesc camera;
    camera.scene         = scene;
    camera.output        = viewport;
    camera.temporalReset = 1;
    ASSERT_EQ(sample({UpdateView{view, camera, 1}}), 0);
    ASSERT_GT(sample(), 120);
    ASSERT_EQ(sample({ResizeViewport{viewport, {12, 10}, 1}}), 0);
    ASSERT_GT(sample(), 120);
    const ViewportId otherOutput{1, 1};
    const ViewId     otherView{1, 1};
    auto             otherCamera = camera;
    otherCamera.output           = otherOutput;
    auto twoViews                = Packet({CreateViewport{otherOutput, {ViewportKind::OFFSCREEN, {12, 10}}}, CreateView{otherView, otherCamera}});
    twoViews->extensions = {SceneViewInput(Name("aurora.scene"), viewport, settings), SceneViewInput(Name("aurora.scene"), otherOutput, settings)};
    twoViews->readbacks  = {viewport, otherOutput};
    Submit(std::move(twoViews));
    Complete(sequence, 60s);
    ASSERT_TRUE(Pixels(sequence, otherOutput));
    Pixel(sequence, otherOutput, 4, 4, {0, 0, 0});
    const auto pair = [&](SceneTsaaDebug debugMode, SceneTsaaMode mode, bool readback) {
        auto first          = settings;
        first.tsaa.mode     = mode;
        first.tsaa.debug    = debugMode;
        auto second         = first;
        second.tsaa.sharpen = 1;
        auto frame          = Packet();
        frame->extensions   = {SceneViewInput(Name("aurora.scene"), viewport, first), SceneViewInput(Name("aurora.scene"), otherOutput, second)};
        if (readback)
            frame->readbacks = {viewport, otherOutput};
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };
    pair(SceneTsaaDebug::COMPOSITE, SceneTsaaMode::NONE, false);
    for (uint32_t frame = 0; frame < 16; ++frame)
        pair(SceneTsaaDebug::COMPOSITE, SceneTsaaMode::TSAA, frame == 15);
    ASSERT_TRUE(Pixels(sequence, viewport));
    ASSERT_TRUE(Pixels(sequence, otherOutput));
    EXPECT_NE(Pixels(sequence, viewport)->bytes, Pixels(sequence, otherOutput)->bytes);
    pair(SceneTsaaDebug::HISTORY_WEIGHT, SceneTsaaMode::TSAA, true);
    ASSERT_TRUE(Pixels(sequence, viewport));
    ASSERT_TRUE(Pixels(sequence, otherOutput));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, otherOutput)->bytes);

    ASSERT_GT(sample(), 120);
    auto remove = Packet({DestroyView{otherView}, DestroyViewport{otherOutput}});
    remove->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(remove));
    Complete(sequence, 60s);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug  = SceneTsaaDebug::MOTION;
    const int stationary = sample();
    for (uint32_t phase = 0; phase < 8; ++phase)
        EXPECT_NEAR(sample(), stationary, 1);
    object.world.v[12] = .125f;
    EXPECT_LT(sample({SetRenderTransform{{scene, {0, 1}}, object.world, 1}}), stationary - 20);
    EXPECT_NEAR(sample(), stationary, 1);
    object.world.v[12] = 0;
    EXPECT_GT(sample({SetRenderTransform{{scene, {0, 1}}, object.world, 2}}), stationary + 10);
    object.world.v[13] = .125f;
    sample({SetRenderTransform{{scene, {0, 1}}, object.world, 3}});
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[(5 * 12 + 6) * 4 + 1], stationary + 10);
    object.world.v[13] = 0;
    sample({SetRenderTransform{{scene, {0, 1}}, object.world, 4}});
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_LT(Pixels(sequence, viewport)->bytes[(5 * 12 + 6) * 4 + 1], stationary - 20);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_GT(sample(), 120);
    camera.view.v[12] = .125f;
    ASSERT_GT(sample({UpdateView{view, camera, 2}}), 120);
    camera.view.v[12]       = 0;
    camera.depthMode        = RenderDepthMode::REVERSE;
    camera.projection.v[10] = -1;
    camera.projection.v[14] = 1;
    ASSERT_EQ(sample({UpdateView{view, camera, 3}}), 0);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug = SceneTsaaDebug::MOTION;
    for (uint32_t phase = 0; phase < 8; ++phase)
        EXPECT_NEAR(sample(), stationary, 1);
    settings.tsaa.debug     = SceneTsaaDebug::HISTORY_WEIGHT;
    camera.depthMode        = RenderDepthMode::FORWARD;
    camera.projection       = RenderIdentityMatrix();
    camera.projection.v[10] = 1.f / .9f;
    camera.projection.v[14] = -.1f / .9f;
    camera.projection.v[11] = 1;
    camera.projection.v[15] = 0;
    ASSERT_EQ(sample({UpdateView{view, camera, 4}}), 0);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
    EXPECT_GT(sample(), 150) << "forward perspective color";
    settings.tsaa.debug     = SceneTsaaDebug::HISTORY_WEIGHT;
    camera.depthMode        = RenderDepthMode::REVERSE;
    camera.projection.v[10] = -.1f / .9f;
    camera.projection.v[14] = .1f / .9f;
    ASSERT_EQ(sample({UpdateView{view, camera, 5}}), 0);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug = SceneTsaaDebug::RESET;
    EXPECT_EQ(sample(), 0);
    camera.temporalReset++;
    sample({UpdateView{view, camera, 6}});
    const auto &resetBytes = Pixels(sequence, viewport)->bytes;
    EXPECT_EQ(resetBytes[(5 * 12 + 6) * 4], 0);
    EXPECT_GT(resetBytes[(5 * 12 + 6) * 4 + 1], 150);
    EXPECT_EQ(resetBytes[(5 * 12 + 6) * 4 + 2], 0);
    EXPECT_EQ(sample(), 0);
    settings.tsaa.debug = SceneTsaaDebug::JITTER_PHASE;
    camera.temporalReset++;
    EXPECT_EQ(sample({UpdateView{view, camera, 7}}), 0);
    const int phaseOne = sample();
    EXPECT_GT(phaseOne, 0);
    auto minimized = Packet({ResizeViewport{viewport, {0, 0}, 2}});
    minimized->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(minimized));
    Complete(sequence, 60s);
    EXPECT_FALSE(Pixels(sequence, viewport));
    events.clear();
    auto duplicate = Packet({ResizeViewport{viewport, {12, 10}, 3}});
    duplicate->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    duplicate->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(duplicate));
    expectFailure();
    EXPECT_NE(Find<RendererFailure>()->error.message.find("Duplicate scene view settings"), std::string::npos);
    events.clear();
    for (const auto fault : {LifecycleFault::BUILD, LifecycleFault::COMPILE, LifecycleFault::ENCODE}) {
        lifecycle->fault = fault;
        auto rejected    = Packet();
        rejected->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        rejected->extensions.push_back({lifecycle->GetName()});
        Submit(std::move(rejected));
        expectFailure();
        lifecycle->fault = LifecycleFault::NONE;
        events.clear();
    }
    events.clear();
    auto failedPhase = Packet();
    failedPhase->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    if (info.backend == API::VULKAN) {
        SubmitFault fault(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()));
        Submit(std::move(failedPhase));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    } else {
        EncodeFault fault(*Instance::Get()->GetDevice());
        Submit(std::move(failedPhase));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    }
    events.clear();
    for (uint32_t phase = 2; phase < 8; ++phase)
        EXPECT_GT(sample(), phaseOne);
    EXPECT_EQ(sample(), 0);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
    EXPECT_GT(sample(), 150);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    for (uint64_t reset = 1; reset <= 8; ++reset) {
        SCOPED_TRACE(reset);
        object.visibility.temporalReset = reset;
        EXPECT_EQ(sample({SetRenderVisibility{{scene, {0, 1}}, object.visibility, reset + 4}}), 0);
        EXPECT_GT(sample(), 120);
        EXPECT_GT(sample(), 120);
    }
    auto missing     = material;
    missing.resource = Key(1202, 2);
    missing.material->techniques.resize(1);
    object.material = {missing.resource, 2};
    ASSERT_EQ(sample({ResourceCpuReady{missing}, SetRenderMesh{{scene, {0, 1}}, object.MeshDesc(), 13}}), 0);
    ASSERT_EQ(sample(), 0);
    settings.tsaa.mode  = SceneTsaaMode::NONE;
    settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_GT(sample(), 150);
    const auto completed = std::ranges::find_if(events, [&](const auto &event) {
        const auto *frame = std::get_if<FrameCompleted>(&event);
        return frame && frame->sequence == sequence;
    });
    ASSERT_NE(completed, events.end());
    const auto *profile = std::get_if<FrameGpuProfile>(&std::get<FrameCompleted>(*completed).gpuProfile);
    ASSERT_TRUE(profile);
    for (const auto &interval : profile->intervals)
        EXPECT_FALSE(interval.label.starts_with("scene.tsaa."));
    events.clear();
    settings.tsaa.mode = SceneTsaaMode::TSAA;
    auto uncertain     = Packet();
    uncertain->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    const auto discardedBefore = lifecycle->discardCount.load();
    {
        IndeterminateFault fault(*Instance::Get()->GetDevice());
        Submit(std::move(uncertain));
        ASSERT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }, 60s));
        EXPECT_TRUE(fault.triggered);
        EXPECT_EQ(lifecycle->discarded, sequence);
        EXPECT_EQ(lifecycle->discardCount, discardedBefore + 1);
        EXPECT_NE(lifecycle->submitted, sequence);
        EXPECT_EQ(lifecycle->retired, 1u);
        EXPECT_FALSE(Find<FrameCompleted>());
        EXPECT_FALSE(Find<ViewportReadback>());
    }
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, TsaaViewReassignmentSurvivesOldSceneRetirementInTheSamePacket)
{
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit         restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    ScopeExit         stopRenderer{[&] { Stop(); }};
    constexpr SceneId replacement{1, 1};
    SceneViewSettings settings;
    settings.hdr             = 1;
    settings.tsaa.mode       = SceneTsaaMode::TSAA;
    settings.tsaa.statistics = true;
    const auto sample        = [&](std::unique_ptr<FramePacket> packet, uint64_t expectedPhase, bool hasHistory) {
        packet->extensions = {SceneViewInput(Name("aurora.scene"), viewport, settings)};
        packet->readbacks.clear();
        Submit(std::move(packet));
        Complete(sequence, 60s);
        ASSERT_FALSE(Find<RendererFailure>());
        const FrameImageStatistics *statistics = nullptr;
        for (const auto &event : events)
            if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence)
                for (const auto &entry : completed->imageStatistics)
                    if (entry.feature == Name("scene.tsaa") && entry.view == view)
                        statistics = &entry;
        ASSERT_TRUE(statistics);
        const auto phase = std::ranges::find_if(statistics->values, [](const auto &value) { return value.name == Name("phase"); });
        ASSERT_NE(phase, statistics->values.end());
        EXPECT_EQ(phase->value, expectedPhase);
        if (hasHistory)
            EXPECT_GT(statistics->channelSums[1], 0u);
        else
            EXPECT_EQ(statistics->channelSums[1], 0u);
    };
    auto initial = Scene();
    initial->commands.emplace_back(CreateScene{replacement, {}});
    ASSERT_NO_FATAL_FAILURE(sample(std::move(initial), 0, false));
    ASSERT_NO_FATAL_FAILURE(sample(Packet(), 1, true));
    ViewDesc camera;
    camera.scene  = replacement;
    camera.output = viewport;
    // The new candidate is built before the old Scene's same-packet retirement callback.
    ASSERT_NO_FATAL_FAILURE(sample(Packet({UpdateView{view, camera, 1}, DestroyScene{scene}}), 0, false));
    ASSERT_TRUE(Until([&] {
        const auto *retired = Find<SceneDestroyed>();
        return retired && retired->scene == scene;
    }));
    ASSERT_NO_FATAL_FAILURE(sample(Packet(), 1, true));
    ASSERT_NO_FATAL_FAILURE(sample(Packet(), 2, true));
}

TEST_P(RendererRuntimeFeatureTest, TsaaHdrConstantAndNonfiniteReferenceCases)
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
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    auto motion =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Motion.slang", "VSMain"}, {"aurora/materials/Motion.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(motion));
    const auto materialFor = [&](uint64_t revision, const std::string &value) {
        const std::string source = R"(
#include <aurora/pipeline/OpaquePass.slangh>
#include <aurora/pipeline/SceneBatch.slangh>
#include <aurora/pipeline/MaterialBlock.slangh>
float4 VSMain(float3 p : POSITION) : SV_Position {
    return mul(gOpaquePass.viewProjection, mul(gSceneBatch.world, float4(p, 1)));
}
float4 FSMain() : SV_Target { return float4(float3()" +
                                   value + R"(), 1); }
)";
        auto program                       = CompileHostRaster(renderer->GetInfo(), source);
        program.depth                      = {true, true, CompareOp::LESS_OR_EQUAL};
        auto payload                       = Material();
        payload.resource                   = Key(1202, revision);
        payload.material                   = TestSceneMaterial(std::move(program), {1, 1, 1, 1});
        auto technique                     = payload.material->techniques.front();
        technique.tag                      = Name("motion");
        technique.program                  = std::get<RenderTechniqueData>(motion);
        technique.program.parameterAliases = payload.material->techniques.front().program.parameterAliases;
        technique.program.depth            = {true, false, CompareOp::EQUAL};
        payload.material->techniques.push_back(std::move(technique));
        return payload;
    };
    TestEntity object;
    object.mesh        = {Key(1201), 1};
    object.material    = {Key(1202), 1};
    object.world.v[14] = .5f;
    auto initial       = Scene();
    initial->commands.emplace_back(object.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{materialFor(1, "3e38")});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr          = 1;
    settings.exposureMode = RenderExposureMode::EV100;
    settings.tsaa.mode    = SceneTsaaMode::TSAA;
    settings.tsaa.debug   = SceneTsaaDebug::HISTORY_WEIGHT;
    const auto sample     = [&](std::vector<RenderCommand> commands = {}) {
        auto packet = Packet(std::move(commands));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence, 60s);
        if (!Until([&] { return Pixels(sequence, viewport) != nullptr; })) {
            ADD_FAILURE() << "Missing numeric TSAA readback";
            return -1;
        }
        return int(Pixels(sequence, viewport)->bytes[(4 * 8 + 4) * 4]);
    };
    EXPECT_EQ(sample(), 0);
    EXPECT_GT(sample(), 120);
    EXPECT_GT(sample(), 120);
    uint64_t revision = 1;
    for (const char *invalid : {"asfloat(0x7fc00000u)", "asfloat(0x7f800000u)", "asfloat(0xff800000u)"}) {
        SCOPED_TRACE(invalid);
        ++revision;
        auto material   = materialFor(revision, invalid);
        object.material = {material.resource, revision};
        EXPECT_EQ(sample({ResourceCpuReady{std::move(material)}, SetRenderMesh{{scene, {0, 1}}, object.MeshDesc(), revision}}), 0);
        EXPECT_EQ(sample(), 0);
        settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
        EXPECT_EQ(sample(), 0);
        settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    }
    for (const char *finite : {"0", ".25", "3e38"}) {
        SCOPED_TRACE(finite);
        ++revision;
        auto material   = materialFor(revision, finite);
        object.material = {material.resource, revision};
        EXPECT_EQ(sample({ResourceCpuReady{std::move(material)}, SetRenderMesh{{scene, {0, 1}}, object.MeshDesc(), revision}}), 0);
        EXPECT_GT(sample(), 120);
        EXPECT_GT(sample(), 120);
    }
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, TsaaSkinnedAcceptedPaletteAndIncompatibleSurfaceCoverage)
{
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    auto      mesh             = TsaaSkinnedMesh(renderer->GetInfo());
    mesh.metadata.lodDistances = {.75f};
    mesh.mesh->lods.push_back(mesh.mesh->lods.front());
    auto material            = TsaaMotionMaterial(renderer->GetInfo(), *mesh.mesh, true);
    auto pose                = std::make_shared<RenderSkinningData>();
    pose->binding            = {mesh.resource.product,      Uuid::CreateWithSeed(7101), Uuid::CreateWithSeed(7102), 1, 1, 1, 123,
                                Uuid::CreateWithSeed(7103), Uuid::CreateWithSeed(7104), Uuid::CreateWithSeed(7105)};
    pose->worldEpoch         = Uuid::CreateWithSeed(7106);
    pose->instanceGeneration = Uuid::CreateWithSeed(7107);
    pose->poseRevision       = 1;
    pose->matrices.assign(4, RenderIdentityMatrix());
    pose->bounds = {{-.8f, -.8f, 0}, {.8f, .8f, 0}};
    TestEntity object;
    object.mesh        = {mesh.resource, 1};
    object.material    = {material.resource, 1};
    object.world.v[14] = .5f;
    object.skinning    = pose;
    uint64_t objectRevision = 0, outputRevision = 1;
    auto     initial = Scene();
    initial->commands.push_back(ResizeViewport{viewport, {64, 48}, outputRevision});
    initial->commands.push_back(ResourceCpuReady{mesh});
    initial->commands.push_back(ResourceCpuReady{material});
    initial->commands.push_back(object.Create({scene, {0, 1}}));
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr             = 1;
    settings.tsaa.mode       = SceneTsaaMode::TSAA;
    settings.tsaa.debug      = SceneTsaaDebug::HISTORY_WEIGHT;
    settings.tsaa.statistics = true;
    const auto statistics    = [&]() -> const FrameImageStatistics    *{
        for (const auto &event : events)
            if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence)
                for (const auto &entry : completed->imageStatistics)
                    if (entry.feature == Name("scene.tsaa") && entry.view == view)
                        return &entry;
        return nullptr;
    };
    const auto makeResident = [&](const RenderResourcePayload &payload) {
        const auto firstEvent = events.size();
        auto       packet     = Packet({ResourceCpuReady{payload}});
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        Submit(std::move(packet));
        Complete(sequence, 60s);
        return Until([&] {
            return std::ranges::any_of(std::span(events).subspan(firstEvent), [&](const auto &event) {
                const auto *state = std::get_if<ResourceStateChanged>(&event);
                return state && state->resource == payload.resource && state->state == RenderResourceState::RESIDENT;
            });
        });
    };
    const auto sample = [&](std::vector<RenderCommand> commands = {}) {
        auto frame = Packet(std::move(commands));
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
        if (!Until([&] { return Pixels(sequence, viewport) != nullptr; })) {
            ADD_FAILURE() << "Missing skinned TSAA readback";
            return std::array<int, 3>{-1, -1, -1};
        }
        const auto &bytes = Pixels(sequence, viewport)->bytes;
        const auto  at    = (24 * 64 + 32) * 4;
        return std::array<int, 3>{bytes[at], bytes[at + 1], bytes[at + 2]};
    };
    const auto updateSkin     = [&] { return SetRenderSkinning{{scene, {0, 1}}, object.skinning, ++objectRevision}; };
    const auto translatedPose = [&](float leftX, float rightX, float y = 0.f) {
        pose = std::make_shared<RenderSkinningData>(*pose);
        ++pose->poseRevision;
        pose->matrices[0].v[12] = leftX;
        pose->matrices[2].v[12] = rightX;
        pose->matrices[0].v[13] = pose->matrices[2].v[13] = y;
        object.skinning                                   = pose;
    };
    EXPECT_EQ(sample()[0], 0);
    EXPECT_GT(sample()[0], 120);
    settings.tsaa.debug   = SceneTsaaDebug::MOTION;
    const auto stationary = sample();
    EXPECT_NEAR(stationary[0], 156, 2);
    EXPECT_NEAR(stationary[1], 156, 2);
    for (uint32_t phase = 0; phase < 8; ++phase) {
        const auto still = sample();
        EXPECT_NEAR(still[0], stationary[0], 1);
        EXPECT_NEAR(still[1], stationary[1], 1);
    }
    translatedPose(.125f, .125f);
    const auto right = sample({updateSkin()});
    EXPECT_LT(right[0], stationary[0] - 50);
    EXPECT_NEAR(right[1], stationary[1], 1);
    EXPECT_NEAR(sample()[0], stationary[0], 1);
    translatedPose(.125f, .25f);
    const auto  deformed           = sample({updateSkin()});
    const auto *deformedStatistics = statistics();
    ASSERT_TRUE(deformedStatistics);
    const auto phaseValue = std::ranges::find_if(deformedStatistics->values, [](const auto &value) { return value.name == Name("phase"); });
    ASSERT_NE(phaseValue, deformedStatistics->values.end());
    constexpr std::array<float, 8> jitterX{0, -.25f, .25f, -.375f, .125f, -.125f, .375f, -.4375f};
    ASSERT_LT(phaseValue->value, jitterX.size());
    const float jitter = jitterX[phaseValue->value];
    // Equal-depth ties select the upper-left tap; interpolate the right bone's .125 displacement there.
    const float surfaceX      = std::floor(32.5f + jitter) - 1.f;
    const float worldX        = 2.f * (surfaceX + .5f - jitter) / 64.f - 1.f;
    const float rightWeight   = (worldX + .375f) / 1.125f;
    const float debugLinear   = .5f - .125f * rightWeight * .5f * 8.f;
    const float displayLinear = debugLinear / (1.f + debugLinear);
    const float expected      = 255.f * (1.055f * std::pow(displayLinear, 1.f / 2.4f) - .055f);
    EXPECT_NEAR(deformed[0], expected, 1.f);
    EXPECT_NEAR(deformed[1], stationary[1], 1);
    translatedPose(.125f, .25f, .125f);
    EXPECT_GT(sample({updateSkin()})[1], stationary[1] + 20);
    EXPECT_NEAR(sample()[1], stationary[1], 1);

    auto omitted = Packet({ResizeViewport{viewport, {0, 0}, ++outputRevision}});
    translatedPose(-.125f, 0, .125f);
    omitted->commands.push_back(updateSkin());
    Submit(std::move(omitted));
    Complete(sequence);
    translatedPose(0, .125f, .125f);
    const auto restored = sample({ResizeViewport{viewport, {64, 48}, ++outputRevision}, updateSkin()});
    // The accepted pose was at +.125/+ .25; the unrendered intermediate moved the opposite way.
    EXPECT_GT(restored[0], stationary[0] + 20);

    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    EXPECT_GT(sample()[0], 120);
    ++object.visibility.temporalReset;
    EXPECT_EQ(sample({SetRenderVisibility{{scene, {0, 1}}, object.visibility, ++objectRevision}})[0], 0);
    EXPECT_GT(sample()[0], 120);
    pose                     = std::make_shared<RenderSkinningData>(*pose);
    pose->instanceGeneration = Uuid::CreateWithSeed(7108);
    object.skinning          = pose;
    EXPECT_EQ(sample({updateSkin()})[0], 0);
    EXPECT_GT(sample()[0], 120);
    pose = std::make_shared<RenderSkinningData>(*pose);
    ++pose->binding.skinRevision;
    object.skinning = pose;
    EXPECT_EQ(sample({updateSkin()})[0], 0);
    EXPECT_GT(sample()[0], 120);

    auto revisedMaterial              = material;
    revisedMaterial.resource.revision = 2;
    ASSERT_TRUE(makeResident(revisedMaterial));
    object.material = {revisedMaterial.resource, 2};
    EXPECT_EQ(sample({SetRenderMesh{{scene, {0, 1}}, object.MeshDesc(), ++objectRevision}})[0], 0);
    EXPECT_GT(sample()[0], 120);
    auto revisedMesh              = mesh;
    revisedMesh.resource.revision = 2;
    ASSERT_TRUE(makeResident(revisedMesh));
    object.mesh                = {revisedMesh.resource, 2};
    pose                       = std::make_shared<RenderSkinningData>(*pose);
    pose->binding.meshRevision = 2;
    object.skinning            = pose;
    EXPECT_EQ(sample({SetRenderMesh{{scene, {0, 1}}, object.MeshDesc(), ++objectRevision}, updateSkin()})[0], 0);
    EXPECT_GT(sample()[0], 120);

    ViewDesc camera;
    camera.scene            = scene;
    camera.output           = viewport;
    camera.cameraPosition.z = -1;
    EXPECT_EQ(sample({UpdateView{view, camera, 1}})[0], 0);
    EXPECT_GT(sample()[0], 120);
    camera.cameraPosition.z = 0;
    EXPECT_EQ(sample({UpdateView{view, camera, 2}})[0], 0);
    EXPECT_GT(sample()[0], 120);

    settings.tsaa.debug = SceneTsaaDebug::VALIDITY;
    sample({DestroyRenderEntity{{scene, {0, 1}}}});
    ASSERT_TRUE(Until([&] {
        return std::ranges::any_of(events, [&](const auto &event) {
            const auto *destroyed = std::get_if<EntityDestroyed>(&event);
            return destroyed && destroyed->entity == (RenderEntityRef{scene, {0, 1}});
        });
    }));
    // Destroying the last subscriber permits resource pruning; recreate owns fresh exact resident versions.
    ASSERT_TRUE(makeResident(revisedMesh));
    ASSERT_TRUE(makeResident(revisedMaterial));
    EXPECT_EQ(sample({object.Create({scene, {0, 2}})})[0], 0);
    ASSERT_TRUE(statistics());
    EXPECT_GT(statistics()->bins[static_cast<uint32_t>(SceneTsaaRejectReason::INVALID_MOTION)], 0u);
    EXPECT_GT(sample()[0], 180);
    settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
    EXPECT_GT(sample()[0], 180);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;

    ASSERT_EQ(pose->matrices.size(), 4u);
    auto unsupported              = revisedMaterial;
    unsupported.resource.revision = 3;
    unsupported.material->techniques.resize(1);
    object.material = {unsupported.resource, 3};
    EXPECT_EQ(sample({ResourceCpuReady{unsupported}, SetRenderMesh{{scene, {0, 2}}, object.MeshDesc(), 1}})[0], 0);
    ASSERT_TRUE(statistics());
    EXPECT_EQ(statistics()->bins[static_cast<uint32_t>(SceneTsaaRejectReason::UNKNOWN_RESPONSE)], 64u * 48u);
    EXPECT_EQ(sample()[0], 0);
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, TsaaDisocclusionPreviousDepthNearPlaneAndHistoryFootprint)
{
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit        restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    auto             mesh     = Mesh();
    auto             material = TsaaMotionMaterial(renderer->GetInfo(), *mesh.mesh, false);
    TestEntity background;
    background.mesh       = {mesh.resource, 1};
    background.material   = {material.resource, 1};
    background.world.v[0] = background.world.v[5] = 4;
    background.world.v[14]                        = .75f;
    auto foreground                               = background;
    foreground.world.v[0] = foreground.world.v[5] = .5f;
    foreground.world.v[14]                        = .25f;
    auto initial                                  = Scene();
    initial->commands.push_back(ResizeViewport{viewport, {64, 48}, 1});
    initial->commands.push_back(ResourceCpuReady{mesh});
    initial->commands.push_back(ResourceCpuReady{material});
    initial->commands.push_back(background.Create({scene, {0, 1}}));
    initial->commands.push_back(foreground.Create({scene, {1, 1}}));
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr        = 1;
    settings.tsaa.mode  = SceneTsaaMode::TSAA;
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    const auto pixel    = [&](uint32_t x, uint32_t y) {
        const auto *readback = Pixels(sequence, viewport);
        return readback ? int(readback->bytes[(y * 64 + x) * 4]) : -1;
    };
    const auto render = [&](std::vector<RenderCommand> commands = {}) {
        auto packet = Packet(std::move(commands));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence, 60s);
        EXPECT_TRUE(Until([&] { return Pixels(sequence, viewport) != nullptr; }));
        return pixel(32, 24);
    };
    uint64_t   objectRevision = 0, viewRevision = 0;
    const auto move = [&] { return SetRenderTransform{{scene, {1, 1}}, foreground.world, ++objectRevision}; };
    EXPECT_EQ(render(), 0);
    EXPECT_GT(render(), 120);
    foreground.world.v[12] = 1.5f;
    EXPECT_EQ(render({move()}), 0);
    EXPECT_GT(render(), 120);
    foreground.world.v[12] = 0;
    EXPECT_EQ(render({move()}), 0);
    EXPECT_GT(render(), 120);
    ViewDesc camera;
    camera.scene            = scene;
    camera.output           = viewport;
    camera.view.v[14]       = .1f;
    camera.cameraPosition.z = -.1f;
    EXPECT_GT(render({UpdateView{view, camera, ++viewRevision}}), 120);

    camera.view.v[14] = camera.cameraPosition.z = 0;
    foreground.world.v[14]                      = -.02f;
    EXPECT_EQ(render({UpdateView{view, camera, ++viewRevision}, move()}), 0);
    EXPECT_GT(render(), 120);
    foreground.world.v[14] = .02f;
    settings.tsaa.debug    = SceneTsaaDebug::VALIDITY;
    EXPECT_EQ(render({move()}), 0);
    EXPECT_GT(render(), 180);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    EXPECT_GT(render(), 120);

    camera.view.v[12]       = 1.5f;
    camera.cameraPosition.x = -1.5f;
    EXPECT_EQ(render({UpdateView{view, camera, ++viewRevision}}), 0);
    EXPECT_GT(render(), 120);
    for (uint32_t phase = 0; phase < 8; ++phase) {
        EXPECT_GT(render(), 120);
        EXPECT_GT(pixel(63, 24), 120);
        EXPECT_GT(pixel(61, 24), 120);
    }
    // Pan right slightly so the rightmost column genuinely reprojects past the previous image border.
    camera.view.v[12]       = 1.4f;
    camera.cameraPosition.x = -1.4f;
    EXPECT_GT(render({UpdateView{view, camera, ++viewRevision}}), 120);
    EXPECT_EQ(pixel(63, 24), 0);
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, TsaaMotionInterpolatesSignedPreviousDepthAcrossCameraPlane)
{
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit          restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    constexpr Extent2D extent{128, 128};
    constexpr uint32_t sampleX = 64, sampleY = 89;
    auto               mesh = Mesh();
    const float        vertices[]{0, .8f, -.05f, -.8f, -.8f, .15f, .8f, -.8f, .15f};
    const uint16_t     indices[]{0, 2, 1};
    mesh.bytes.resize((sizeof(vertices) + sizeof(indices) + 3u) & ~size_t{3});
    std::memcpy(mesh.bytes.data(), vertices, sizeof(vertices));
    std::memcpy(mesh.bytes.data() + sizeof(vertices), indices, sizeof(indices));
    mesh.metadata.bounds      = {{-.8f, -.8f, -.05f}, {.8f, .8f, .15f}};
    mesh.mesh                 = RenderMeshData{{{0, sizeof(vertices), 3 * sizeof(float)}},
                                               {{0, 0, 0, Format::F_RGB32, "POSITION", 0}},
                                               {{sizeof(vertices), sizeof(indices), sky::aurora::IndexType::U16, {3}}}};
    auto             material = TsaaMotionMaterial(renderer->GetInfo(), *mesh.mesh, false);
    TestEntity object;
    object.mesh     = {mesh.resource, 1};
    object.material = {material.resource, 1};
    const ViewportId diagnostic{1, 1};
    ViewDesc         camera;
    camera.scene  = scene;
    camera.output = diagnostic;
    auto initial  = Scene();
    initial->commands.push_back(ResizeViewport{viewport, extent, 1});
    initial->commands.push_back(CreateViewport{diagnostic, {ViewportKind::OFFSCREEN, extent}});
    initial->commands.push_back(CreateView{{1, 1}, camera});
    initial->commands.push_back(ResourceCpuReady{mesh});
    initial->commands.push_back(ResourceCpuReady{material});
    initial->commands.push_back(object.Create({scene, {0, 1}}));
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings{.hdr = 1};
    settings.tsaa.mode       = SceneTsaaMode::TSAA;
    settings.tsaa.statistics = true;
    const auto render        = [&](std::vector<RenderCommand> commands = {}) {
        auto packet         = Packet(std::move(commands));
        settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        settings.tsaa.debug = SceneTsaaDebug::REJECTION_REASON;
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), diagnostic, settings));
        packet->readbacks = {viewport, diagnostic};
        Submit(std::move(packet));
        Complete(sequence, 60s);
        return Until([&] { return Pixels(sequence, viewport) && Pixels(sequence, diagnostic); });
    };
    const auto at = (sampleY * extent.width + sampleX) * 4;
    ASSERT_TRUE(render());
    EXPECT_EQ(Pixels(sequence, viewport)->bytes[at], 0);
    ASSERT_TRUE(render());
    EXPECT_GT(Pixels(sequence, viewport)->bytes[at], 120);

    const float worldY                = 1.f - 2.f * (float(sampleY) + .5f) / float(extent.height);
    const float topWeight             = (worldY + .8f) / 1.6f;
    const float signedPreviousZ       = -.05f * topWeight + .15f * (1.f - topWeight);
    const float interpolatedAbsoluteZ = .05f * topWeight + .15f * (1.f - topWeight);
    ASSERT_GT(signedPreviousZ, 0.f);
    ASSERT_GT(interpolatedAbsoluteZ - signedPreviousZ, .02f);
    // The selected visible fragment was in front of the old camera although one old vertex was behind it.
    object.world.v[14] = .2f;
    ASSERT_TRUE(render({SetRenderTransform{{scene, {0, 1}}, object.world, 1}}));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[at], 120);
    const auto &reason = Pixels(sequence, diagnostic)->bytes;
    EXPECT_EQ(reason[at], 0);
    EXPECT_NEAR(reason[at + 1], 156, 2);
    EXPECT_EQ(reason[at + 2], 0);
    const FrameImageStatistics *statistics = nullptr;
    for (const auto &event : events)
        if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence)
            for (const auto &entry : completed->imageStatistics)
                if (entry.feature == Name("scene.tsaa") && entry.view == view)
                    statistics = &entry;
    ASSERT_TRUE(statistics);
    EXPECT_GT(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::ACCEPTED)], 0u);
    EXPECT_GT(statistics->bins[static_cast<uint32_t>(SceneTsaaRejectReason::INVALID_MOTION)], 0u);
    Stop();
}

TEST_P(RendererRuntimeFeatureTest, TsaaMotionUsesAllSurfaceRotationsAndMirrorsAtAcquiredExtent)
{
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit                           restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    auto                                mesh     = Mesh();
    auto                                material = TsaaMotionMaterial(renderer->GetInfo(), *mesh.mesh, false);
    auto                                initial  = Scene();
    std::shared_ptr<MappedSceneFeature> mapped;
    for (auto &command : initial->featureCommands)
        if (auto *registration = std::get_if<RegisterRenderFeature>(&command)) {
            mapped                = std::make_shared<MappedSceneFeature>(registration->feature, info.backend);
            registration->feature = mapped;
        }
    ASSERT_TRUE(mapped);
    TestEntity object;
    object.mesh        = {mesh.resource, 1};
    object.material    = {material.resource, 1};
    object.world.v[14] = .5f;
    initial->commands.push_back(ResourceCpuReady{mesh});
    initial->commands.push_back(ResourceCpuReady{material});
    initial->commands.push_back(object.Create({scene, {0, 1}}));
    initial->commands.push_back(ResizeViewport{viewport, {48, 32}, 1});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr        = 1;
    settings.tsaa.mode  = SceneTsaaMode::TSAA;
    settings.tsaa.debug = SceneTsaaDebug::MOTION;
    Extent2D   extent{48, 32};
    const auto render = [&](std::vector<RenderCommand> commands = {}) {
        auto frame = Packet(std::move(commands));
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
        if (!Until([&] { return Pixels(sequence, viewport) != nullptr; })) {
            ADD_FAILURE() << "Missing mapped TSAA readback";
            return std::array<int, 2>{-1, -1};
        }
        const auto *pixels = Pixels(sequence, viewport);
        EXPECT_EQ(pixels->extent.width, extent.width);
        EXPECT_EQ(pixels->extent.height, extent.height);
        const auto at = (extent.height / 2 * extent.width + extent.width / 2) * 4;
        return std::array<int, 2>{pixels->bytes[at], pixels->bytes[at + 1]};
    };
    struct MappingCase {
        SurfaceTransform transform;
        Vector2          previousForRight, previousForUp;
    };
    constexpr float   displacement = .0625f;
    const MappingCase mappings[]{{SurfaceTransform::IDENTITY, {-displacement, 0}, {0, displacement}},
                                 {SurfaceTransform::ROTATE_90, {0, -displacement}, {-displacement, 0}},
                                 {SurfaceTransform::ROTATE_180, {displacement, 0}, {0, -displacement}},
                                 {SurfaceTransform::ROTATE_270, {0, displacement}, {displacement, 0}},
                                 {SurfaceTransform::MIRROR, {displacement, 0}, {0, displacement}},
                                 {SurfaceTransform::MIRROR_ROTATE_90, {0, displacement}, {-displacement, 0}},
                                 {SurfaceTransform::MIRROR_ROTATE_180, {-displacement, 0}, {0, -displacement}},
                                 {SurfaceTransform::MIRROR_ROTATE_270, {0, -displacement}, {displacement, 0}}};
    uint64_t          revision = 0;
    for (const auto &mapping : mappings) {
        SCOPED_TRACE(static_cast<uint32_t>(mapping.transform));
        mapped->transform  = mapping.transform;
        object.world.v[12] = object.world.v[13] = 0;
        render({SetRenderTransform{{scene, {0, 1}}, object.world, ++revision}});
        const auto baseline = render();
        EXPECT_NEAR(baseline[0], 156, 2);
        EXPECT_NEAR(baseline[1], 156, 2);
        for (const bool vertical : {false, true}) {
            object.world.v[vertical ? 13 : 12] += .125f;
            const auto moved    = render({SetRenderTransform{{scene, {0, 1}}, object.world, ++revision}});
            const auto expected = vertical ? mapping.previousForUp : mapping.previousForRight;
            for (uint32_t axis = 0; axis < 2; ++axis) {
                const float component = axis ? expected.y : expected.x;
                const int   encoded   = component < 0 ? 0 : component > 0 ? 188 : 156;
                EXPECT_NEAR(moved[axis], encoded, 2);
            }
            const auto stopped = render();
            EXPECT_NEAR(stopped[0], baseline[0], 1);
            EXPECT_NEAR(stopped[1], baseline[1], 1);
        }
    }
    settings.tsaa.debug = SceneTsaaDebug::JITTER_PHASE;
    extent              = {70, 38};
    EXPECT_EQ(render({ResizeViewport{viewport, extent, 2}})[0], 0);
    EXPECT_GT(render()[0], 0);
    settings.tsaa.debug = SceneTsaaDebug::MOTION;
    for (uint32_t phase = 0; phase < 8; ++phase) {
        const auto still = render();
        EXPECT_NEAR(still[0], 156, 2);
        EXPECT_NEAR(still[1], 156, 2);
    }
    Stop();
}

TEST_P(RendererRuntimeTest, TsaaOccludedOutlineAndUiRemainOutsideAcceptedHistory)
{
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit        restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    auto             mesh     = Mesh();
    auto             material = TsaaMotionMaterial(renderer->GetInfo(), *mesh.mesh, false, {.1f, .1f, .1f, 1});
    TestEntity selected;
    selected.mesh       = {mesh.resource, 1};
    selected.material   = {material.resource, 1};
    selected.world.v[0] = selected.world.v[5] = .625f;
    selected.world.v[14]                      = .6f;
    auto blocker                              = selected;
    blocker.world.v[12]                       = -.5f;
    blocker.world.v[14]                       = .3f;
    const ViewportId reference{1, 1}, ui{2, 1};
    ViewDesc         camera;
    camera.scene  = scene;
    camera.output = reference;
    auto initial  = Scene();
    initial->commands.push_back(ResizeViewport{viewport, {64, 48}, 1});
    initial->commands.push_back(CreateViewport{reference, {ViewportKind::OFFSCREEN, {64, 48}}});
    initial->commands.push_back(CreateViewport{ui, {ViewportKind::OFFSCREEN, {16, 8}}});
    initial->commands.push_back(CreateView{{1, 1}, camera});
    initial->commands.push_back(selected.Create({scene, {0, 1}}));
    initial->commands.push_back(blocker.Create({scene, {1, 1}}));
    initial->commands.push_back(ResourceCpuReady{mesh});
    initial->commands.push_back(ResourceCpuReady{material});
    initial->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr       = 1;
    settings.tsaa.mode = SceneTsaaMode::TSAA;
    const RenderEntityRef entity{scene, {0, 1}};
    const auto            render = [&](bool highlight, float uiAlpha) {
        auto packet = Packet();
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), reference, settings));
        if (highlight)
            packet->extensions.push_back(SceneHighlightInput(Name("aurora.scene"), viewport, std::span{&entity, 1}));
        packet->extensions.push_back(UiSnapshot(ui, {viewport, 1}, uiAlpha));
        packet->readbacks = {viewport, reference, ui};
        Submit(std::move(packet));
        Complete(sequence, 60s);
        return Until([&] { return Pixels(sequence, viewport) && Pixels(sequence, reference) && Pixels(sequence, ui); });
    };
    for (uint32_t frame = 0; frame < 4; ++frame)
        ASSERT_TRUE(render(false, 1));
    ASSERT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, reference)->bytes);
    std::vector<uint8_t> firstUi;
    for (uint32_t phase = 0; phase < 8; ++phase) {
        ASSERT_TRUE(render(true, phase % 2 ? .25f : .75f));
        const auto &display = Pixels(sequence, viewport)->bytes;
        const auto &clean   = Pixels(sequence, reference)->bytes;
        uint32_t    visible = 0, occluded = 0, interiorChanges = 0;
        for (uint32_t y = 0; y < 48; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                const auto at         = (y * 64 + x) * 4;
                const int  difference = int(display[at]) - int(clean[at]);
                visible += x > 34 && difference > 100;
                occluded += x < 30 && difference > 20 && difference < 100;
                interiorChanges += x > 36 && x < 44 && y > 18 && y < 30 && difference != 0;
            }
        EXPECT_GT(visible, 40u);
        EXPECT_GT(occluded, 20u);
        EXPECT_EQ(interiorChanges, 0u);
        if (!phase)
            firstUi = Pixels(sequence, ui)->bytes;
        if (phase == 1)
            EXPECT_NE(firstUi, Pixels(sequence, ui)->bytes);
    }
    ASSERT_TRUE(render(false, 1));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, reference)->bytes);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_TRUE(render(false, .5f));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, reference)->bytes);
    EXPECT_GT(Pixels(sequence, viewport)->bytes[(24 * 64 + 40) * 4], 120);
    Stop();
}

TEST_P(RendererRuntimeVulkanTest, TsaaNativeAcquireExtentChangeSkipsFrozenFrameAndSeedsNewMapping)
{
    if (info.backend != API::VULKAN)
        GTEST_SKIP() << "Native Vulkan surface transform/acquire probe";
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    struct WindowGuard {
        HWND handle = nullptr;
        ~WindowGuard()
        {
            if (handle)
                DestroyWindow(handle);
        }
    } window;
    WNDCLASSW cls{};
    cls.lpfnWndProc   = DefWindowProcW;
    cls.hInstance     = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"AuroraTsaaAcquireExtent";
    RegisterClassW(&cls);
    window.handle = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName, L"TSAA acquire extent", WS_POPUP, 0, 0, 80, 40, nullptr,
                                    nullptr, cls.hInstance, nullptr);
    ASSERT_TRUE(window.handle);
    ShowWindow(window.handle, SW_SHOWNOACTIVATE);
    RotatedSurfaceProbe surface(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()), [&] { Stop(); });
    struct PrepareGate  final : IFrameGraphFeature {
        Name GetName() const override
        {
            return Name("tsaa.acquire.gate");
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &) override
        {
            if (hold.load()) {
                entered = true;
                while (hold.load())
                    std::this_thread::sleep_for(1ms);
            }
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
        void OnFrameDiscarded(uint64_t sequence) override
        {
            discarded = sequence;
        }
        std::atomic_bool     hold = false, entered = false;
        std::atomic_uint64_t discarded = 0;
    };
    auto         gate = std::make_shared<PrepareGate>();
    ScopeExit    releaseGate{[&] { gate->hold = false; }};
    ViewportDesc output;
    output.kind         = ViewportKind::NATIVE_WINDOW;
    output.extent       = {80, 40};
    output.nativeWindow = reinterpret_cast<uintptr_t>(window.handle);
    ViewDesc camera;
    camera.scene  = scene;
    camera.output = viewport;
    auto initial  = Packet({CreateScene{scene, {}}, CreateViewport{viewport, output}, CreateView{view, camera}});
    ASSERT_FALSE(RegisterScenePass(*initial, {63, 1}, TestShaderSources()));
    initial->featureCommands.push_back(RegisterRenderFeature{{62, 1}, gate->GetName(), gate});
    SceneViewSettings settings;
    settings.hdr             = 1;
    settings.tsaa.mode       = SceneTsaaMode::TSAA;
    settings.tsaa.statistics = true;
    initial->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(initial));
    Complete(sequence, 60s);
    const auto statistics = [&]() -> const FrameImageStatistics * {
        for (const auto &event : events)
            if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence)
                for (const auto &value : completed->imageStatistics)
                    if (value.feature == Name("scene.tsaa") && value.view == view)
                        return &value;
        return nullptr;
    };
    const auto render = [&] {
        auto packet = Packet();
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        Submit(std::move(packet));
        Complete(sequence, 60s);
    };
    for (uint32_t retry = 0; retry < 8 && !statistics(); ++retry)
        render();
    ASSERT_TRUE(statistics());
    render();
    ASSERT_TRUE(statistics());
    gate->hold  = true;
    auto frozen = Packet();
    frozen->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(frozen));
    ASSERT_TRUE(Until([&] { return gate->entered.load(); }));
    ASSERT_TRUE(SetWindowPos(window.handle, nullptr, 0, 0, 96, 56, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    gate->hold = false;
    Complete(sequence, 60s);
    EXPECT_EQ(gate->discarded, sequence);
    EXPECT_FALSE(statistics());
    for (uint32_t retry = 0; retry < 8 && !statistics(); ++retry)
        render();
    ASSERT_TRUE(statistics());
    EXPECT_EQ(statistics()->extent.width, 96u);
    EXPECT_EQ(statistics()->extent.height, 56u);
    const auto phase = [&] {
        for (const auto &value : statistics()->values)
            if (value.name == Name("phase"))
                return value.value;
        return UINT64_MAX;
    };
    EXPECT_EQ(phase(), 0u);
    render();
    ASSERT_TRUE(statistics());
    EXPECT_EQ(phase(), 1u);
    surface.forcedTransform = VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR;
    render();
    for (uint32_t retry = 0; retry < 8 && !statistics(); ++retry)
        render();
    ASSERT_TRUE(statistics());
    EXPECT_EQ(phase(), 0u);
    Stop();
}

TEST_P(RendererRuntimeBenchmarkTest, TsaaNativeConservativeXyPerformance)
{
    const char *enabled = std::getenv("SKY_TSAA_NATIVE_XY_PERFORMANCE");
    if (!enabled || std::string_view(enabled) != "1")
        GTEST_SKIP() << "Set SKY_TSAA_NATIVE_XY_PERFORMANCE=1 for native-window ABBA GPU measurements";
    Stop();
    events.clear();
    info.gpuProfiling        = true;
    info.enableValidation    = false;
    info.resourceDescriptors = 32768;
    info.descriptorSets      = 8192;
    info.samplerDescriptors  = 1024;
    info.transientPoolBytes  = 512ull * 1024 * 1024;
    Create();
    ASSERT_TRUE(renderer);
    benchmarkPolling = true;
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    struct WindowGuard {
        HWND handle = nullptr;
        ~WindowGuard()
        {
            if (handle)
                DestroyWindow(handle);
        }
    } window;
    ScopeExit stopBeforeWindow{[&] { Stop(); }};
    WNDCLASSW cls{};
    cls.lpfnWndProc   = DefWindowProcW;
    cls.hInstance     = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"AuroraTsaaNativeXyPerformance";
    RegisterClassW(&cls);
    constexpr Extent2D extent{1920, 1080};
    constexpr uint32_t outsideCount = 1024, warmCount = 32, sampleCount = 120;
    window.handle = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName, L"TSAA native XY benchmark", WS_POPUP, 0, 0, extent.width,
                                    extent.height, nullptr, nullptr, cls.hInstance, nullptr);
    ASSERT_TRUE(window.handle);
    ShowWindow(window.handle, SW_SHOWNOACTIVATE);
    auto *device = Instance::Get()->GetDevice();
    ASSERT_TRUE(device);
    ASSERT_EQ(device->GetAPI(), renderer->GetInfo().backend);
    HRESULT debugQueueStatus = E_NOINTERFACE;
    if (info.backend == API::DX12) {
        ComPtr<ID3D12InfoQueue> validationQueue;
        auto                   *native = static_cast<D3D12Device *>(device)->GetNativeHandle();
        ASSERT_TRUE(native);
        debugQueueStatus = native->QueryInterface(IID_PPV_ARGS(&validationQueue));
        ASSERT_EQ(debugQueueStatus, E_NOINTERFACE) << "Native XY requires a fresh process with the DX12 debug layer disabled";
        ASSERT_FALSE(validationQueue);
    }
    auto source = CreateSceneRenderFeature(Name("aurora.scene"), TestShaderSources());
    ASSERT_TRUE(source);
    auto            feature             = std::make_shared<NativeTsaaMeasureFeature>(std::move(source), *device);
    const char     *backend             = GetParam() == 2 ? "dx12" : GetParam() == 1 ? "vk_renderpass" : "vk_dynamic";
    const char     *configuredDirectory = std::getenv("SKY_TSAA_ACCEPTANCE_DIR");
    auto            root                = configuredDirectory
                                              ? std::filesystem::path(configuredDirectory)
                                              : std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path().parent_path().parent_path() /
                          "cmake-build-debug/tsaa-verification";
    const auto      directory           = root / backend / "native-xy";
    std::error_code fileError;
    std::filesystem::create_directories(directory, fileError);
    ASSERT_FALSE(fileError) << fileError.message();
    std::ofstream samples(directory / "samples.csv"), summary(directory / "summary.csv"), metadata(directory / "configuration.txt");
    ASSERT_TRUE(samples && summary && metadata);
    samples
        << "segment,conservative_xy,sample,sequence,width,height,prepared_draws,opaque_commands,opaque_instances,motion_commands,motion_instances,"
           "opaque_ms,motion_ms,total_ms,transient_bytes,query_bytes\n";
    summary << "group,metric,count,median_ms,p95_ms\n";
    metadata
        << "backend=" << backend << "\ndevice=" << device->GetDeviceInfo()
        << "\nprotocol=native-fixed-extent-conservative-xy-abba-v1\nwidth=1920\nheight=1080\nwarm=32\nmeasured_per_segment=120\norder=off,on,on,off"
        << "\nvisible_objects=1\nxy_outside_depth_valid_objects=" << outsideCount
        << "\npolicy_override=test payload conservativeRasterVisibility; test wrapper normalizes scene consumer copies after CPU preparation"
        << "\nvalidation=disabled\ntimed_statistics=disabled"
        << "\ntimed_readback=disabled\nprobe=same native tonemap draw mirrored to RGBA8 outside timed samples"
        << "\ncommand_counts=actual scene.opaque/scene.tsaa.motion direct RasterDraw commands and instance counts; not covered pixels"
        << "\ntransient_budget_bytes=" << info.transientPoolBytes << "\ndescriptor_sets=" << info.descriptorSets
        << "\nresource_descriptors=" << info.resourceDescriptors << "\ninflight_limit=" << info.inflightFrames
        << "\nsubmission=one completed GPU frame before next packet; not throughput or present latency\n";
    if (info.backend == API::VULKAN) {
        auto                      &vk = *static_cast<VulkanDevice *>(device);
        VkPhysicalDeviceProperties properties{};
        vk.GetVulkanInstance().GetInstanceFn().vkGetPhysicalDeviceProperties(vk.GetGpuHandle(), &properties);
        metadata << "driver_version_raw=" << properties.driverVersion << "\nvendor_id=" << properties.vendorID
                 << "\ndevice_id=" << properties.deviceID << '\n';
    } else {
        auto         &dx = *static_cast<D3D12Device *>(device);
        LARGE_INTEGER version{};
        const auto    queried = dx.GetAdapter()->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version);
        metadata << "driver_query_hresult=" << static_cast<int64_t>(queried) << "\ndriver_version_raw=" << version.QuadPart << '\n';
        metadata << "validation_probe=ID3D12InfoQueue\nvalidation_probe_hresult=" << static_cast<int64_t>(debugQueueStatus) << '\n';
    }
    auto         mesh     = Mesh();
    auto         material = TsaaMotionMaterial(renderer->GetInfo(), *mesh.mesh, false, {.75f, .25f, .1f, 1});
    ViewportDesc output{ViewportKind::NATIVE_WINDOW, extent, PixelFormat::BGRA8_UNORM, reinterpret_cast<uintptr_t>(window.handle)};
    ViewDesc     camera;
    camera.scene  = scene;
    camera.output = viewport;
    auto initial  = Packet(
        {CreateScene{scene, {}}, CreateViewport{viewport, output}, CreateView{view, camera}, ResourceCpuReady{mesh}, ResourceCpuReady{material}});
    initial->featureCommands.push_back(RegisterRenderFeature{{63, 1}, feature->GetName(), feature});
    for (uint32_t i = 0; i <= outsideCount; ++i) {
        TestEntity object;
        object.mesh        = {mesh.resource, 1};
        object.material    = {material.resource, 1};
        object.world.v[14] = .5f;
        if (i) {
            object.world.v[0] = object.world.v[5] = .02f;
            object.world.v[12]                    = 4.f + float(i % 32) * .05f;
            object.world.v[13]                    = -.75f + float(i / 32) * .04f;
        }
        initial->commands.push_back(object.Create({scene, {i, 1}}));
    }
    const auto initialSequence = initial->sequence;
    bool       initialAccepted = false;
    ASSERT_TRUE(Until(
        [&] {
            const auto result = renderer->TrySubmit(initial);
            if (result.status == PacketSubmitStatus::BUSY)
                return false;
            initialAccepted = result.status == PacketSubmitStatus::ACCEPTED;
            if (!initialAccepted)
                ADD_FAILURE() << result.error.message;
            return true;
        },
        60s));
    ASSERT_TRUE(initialAccepted);
    ASSERT_TRUE(Until(
        [&] {
            return Find<RendererFailure>() || std::ranges::any_of(events, [&](const auto &event) {
                       const auto *completed = std::get_if<FrameCompleted>(&event);
                       return completed && completed->sequence == initialSequence;
                   });
        },
        120s));
    ASSERT_FALSE(Find<RendererFailure>());
    ASSERT_TRUE(Until(
        [&] {
            return std::ranges::any_of(events, [&](const auto &event) {
                const auto *state = std::get_if<ResourceStateChanged>(&event);
                return state && state->resource == mesh.resource && state->state == RenderResourceState::RESIDENT;
            });
        },
        60s));
    struct Result {
        FrameGpuProfile                       profile;
        NativeTsaaMeasureFeature::Observation observation;
        std::vector<FrameImageStatistics>     statistics;
    };
    SceneViewSettings settings{.hdr = 1};
    settings.tsaa.mode = SceneTsaaMode::TSAA;
    const auto run     = [&](bool conservative, uint64_t reset, bool capture, Result &result) {
        events.clear();
        feature->capture = capture;
        auto packet      = Packet();
        if (reset) {
            camera.temporalReset = reset;
            packet->commands.push_back(UpdateView{view, camera, packet->sequence});
        }
        settings.tsaa.statistics = capture;
        auto payload             = SceneViewInput(Name("aurora.scene"), viewport, settings);
        // Only this fixed-extent benchmark overrides the producer's conservative preparation request.
        payload.conservativeRasterVisibility = conservative;
        packet->extensions.push_back(std::move(payload));
        const auto targetSequence = packet->sequence;
        bool       accepted       = false;
        if (!Until(
                [&] {
                    const auto submitted = renderer->TrySubmit(packet);
                    if (submitted.status == PacketSubmitStatus::BUSY)
                        return false;
                    accepted = submitted.status == PacketSubmitStatus::ACCEPTED;
                    if (!accepted)
                        ADD_FAILURE() << submitted.error.message;
                    return true;
                },
                60s) ||
            !accepted)
            return false;
        if (!Until(
                [&] {
                    return Find<RendererFailure>() || std::ranges::any_of(events, [&](const auto &event) {
                               const auto *completed = std::get_if<FrameCompleted>(&event);
                               return completed && completed->sequence == targetSequence;
                           });
                },
                120s))
            return false;
        if (const auto *failure = Find<RendererFailure>()) {
            ADD_FAILURE() << failure->error.message;
            return false;
        }
        for (const auto &event : events) {
            const auto *completed = std::get_if<FrameCompleted>(&event);
            if (!completed || completed->sequence != targetSequence)
                continue;
            const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile);
            if (!completed->submissionSerial || !profile || profile->intervals.empty() || !std::isfinite(profile->totalMilliseconds) ||
                profile->totalMilliseconds <= 0) {
                ADD_FAILURE() << "Native benchmark did not publish a finite, nonempty GPU profile for " << targetSequence;
                return false;
            }
            result.profile           = *profile;
            result.statistics        = completed->imageStatistics;
            result.observation       = feature->Read();
            const auto expectedDraws = conservative ? outsideCount + 1u : 1u;
            const bool valid         = result.observation.sequence == targetSequence && result.observation.extent.width == extent.width &&
                               result.observation.extent.height == extent.height && result.observation.preparedDraws == expectedDraws &&
                               result.observation.opaque.commands == expectedDraws && result.observation.opaque.instances == expectedDraws &&
                               result.observation.motion.commands == expectedDraws && result.observation.motion.instances == expectedDraws &&
                               bool(result.observation.capture) == capture && !Find<ViewportReadback>();
            if (!valid)
                ADD_FAILURE() << "Native benchmark observation: sequence=" << result.observation.sequence
                              << " extent=" << result.observation.extent.width << 'x' << result.observation.extent.height
                              << " prepared draws=" << result.observation.preparedDraws
                              << " opaque commands/instances=" << result.observation.opaque.commands << '/' << result.observation.opaque.instances
                              << " motion commands/instances=" << result.observation.motion.commands << '/' << result.observation.motion.instances
                              << " capture=" << bool(result.observation.capture);
            return valid;
        }
        return false;
    };
    std::array<std::map<std::string, std::vector<double>>, 2> byMode;
    std::vector<uint8_t>                                      reference;
    uint64_t                                                  referencePhase = UINT64_MAX;
    constexpr std::array<bool, 4>                             order{false, true, true, false};
    const auto                                                percentile = [](std::vector<double> values, double fraction) {
        std::sort(values.begin(), values.end());
        return values[static_cast<size_t>(std::ceil(fraction * values.size())) - 1];
    };
    for (uint32_t segment = 0; segment < order.size(); ++segment) {
        const bool conservative = order[segment];
        SCOPED_TRACE("segment " + std::to_string(segment));
        for (uint32_t frame = 0; frame < warmCount; ++frame) {
            Result warm;
            ASSERT_TRUE(run(conservative, frame == 0 ? segment + 1 : 0, false, warm));
            ASSERT_TRUE(warm.statistics.empty());
        }
        std::map<std::string, std::vector<double>> segmentValues;
        for (uint32_t frame = 0; frame < sampleCount; ++frame) {
            Result measured;
            ASSERT_TRUE(run(conservative, 0, false, measured));
            ASSERT_TRUE(measured.statistics.empty());
            std::map<std::string, double> passTimes;
            for (const auto &interval : measured.profile.intervals) {
                ASSERT_TRUE(std::isfinite(interval.milliseconds));
                ASSERT_GE(interval.milliseconds, 0);
                ASSERT_NE(interval.label, "test.tsaa.native.output.capture");
                ASSERT_NE(interval.label, "scene.tsaa.statistics");
                passTimes[interval.label] += interval.milliseconds;
            }
            ASSERT_TRUE(passTimes.contains("scene.opaque"));
            ASSERT_TRUE(passTimes.contains("scene.tsaa.motion"));
            ASSERT_GT(passTimes.at("scene.opaque"), 0);
            ASSERT_GT(passTimes.at("scene.tsaa.motion"), 0);
            for (const auto &[label, value] : std::array<std::pair<std::string, double>, 3>{{{"opaque", passTimes.at("scene.opaque")},
                                                                                             {"motion", passTimes.at("scene.tsaa.motion")},
                                                                                             {"total", measured.profile.totalMilliseconds}}}) {
                segmentValues[label].push_back(value);
                byMode[conservative ? 1 : 0][label].push_back(value);
            }
            samples << segment << ',' << conservative << ',' << frame << ',' << measured.observation.sequence << ','
                    << measured.observation.extent.width << ',' << measured.observation.extent.height << ',' << measured.observation.preparedDraws
                    << ',' << measured.observation.opaque.commands << ',' << measured.observation.opaque.instances << ','
                    << measured.observation.motion.commands << ',' << measured.observation.motion.instances << ',' << passTimes.at("scene.opaque")
                    << ',' << passTimes.at("scene.tsaa.motion") << ',' << measured.profile.totalMilliseconds << ','
                    << measured.profile.transientPoolBytes << ',' << measured.profile.queryBytes << '\n';
        }
        for (const auto &[label, values] : segmentValues) {
            ASSERT_EQ(values.size(), sampleCount);
            summary << "segment" << segment << ',' << label << ',' << values.size() << ',' << percentile(values, .5) << ',' << percentile(values, .95)
                    << '\n';
        }
        Result probe;
        ASSERT_TRUE(run(conservative, 0, true, probe));
        ASSERT_EQ(probe.statistics.size(), 1u);
        const auto &statistics = probe.statistics.front();
        ASSERT_EQ(statistics.feature, Name("scene.tsaa"));
        ASSERT_EQ(statistics.view, view);
        const auto phase = std::ranges::find_if(statistics.values, [](const auto &value) { return value.name == Name("phase"); });
        ASSERT_NE(phase, statistics.values.end());
        ASSERT_EQ(phase->value, 0u);
        ASSERT_EQ(probe.observation.capture->GetSize(), uint64_t(extent.width) * extent.height * 4);
        const auto *mapped = probe.observation.capture->Map();
        ASSERT_TRUE(mapped);
        std::vector<uint8_t> pixels(mapped, mapped + probe.observation.capture->GetSize());
        probe.observation.capture->UnMap();
        ASSERT_FALSE(pixels.empty());
        const auto center = (extent.height / 2 * extent.width + extent.width / 2) * 4;
        ASSERT_GT(pixels[center], 100u);
        ASSERT_EQ(pixels[0], 0u);
        if (reference.empty()) {
            reference      = pixels;
            referencePhase = phase->value;
        } else {
            ASSERT_EQ(phase->value, referencePhase);
            ASSERT_EQ(pixels, reference);
        }
        std::ofstream captured(directory / ("segment" + std::to_string(segment) + "-phase0.rgba"), std::ios::binary);
        ASSERT_TRUE(captured);
        captured.write(reinterpret_cast<const char *>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
        ASSERT_TRUE(captured);
        metadata << "probe_segment" << segment << "_phase=" << phase->value << "\nprobe_segment" << segment
                 << "_prepared_draws=" << probe.observation.preparedDraws << "\nprobe_segment" << segment
                 << "_acquired_extent=" << probe.observation.extent.width << 'x' << probe.observation.extent.height << "\nprobe_segment" << segment
                 << "_opaque_commands=" << probe.observation.opaque.commands << "\nprobe_segment" << segment
                 << "_opaque_instances=" << probe.observation.opaque.instances << "\nprobe_segment" << segment
                 << "_motion_commands=" << probe.observation.motion.commands << "\nprobe_segment" << segment
                 << "_motion_instances=" << probe.observation.motion.instances << '\n';
    }
    for (size_t mode = 0; mode < byMode.size(); ++mode)
        for (const auto &[label, values] : byMode[mode]) {
            ASSERT_EQ(values.size(), 2u * sampleCount);
            summary << (mode ? "on" : "off") << ',' << label << ',' << values.size() << ',' << percentile(values, .5) << ','
                    << percentile(values, .95) << '\n';
        }
    for (const char *label : {"opaque", "motion", "total"}) {
        ASSERT_TRUE(byMode[0].contains(label) && byMode[1].contains(label));
        summary << "on_minus_off," << label << ",240," << percentile(byMode[1].at(label), .5) - percentile(byMode[0].at(label), .5) << ','
                << percentile(byMode[1].at(label), .95) - percentile(byMode[0].at(label), .95) << '\n';
    }
    samples.flush();
    summary.flush();
    metadata.flush();
    ASSERT_TRUE(samples && summary && metadata);
    RecordProperty("native_xy_samples_per_mode", 2u * sampleCount);
    RecordProperty("native_xy_extra_prepared_draws", outsideCount);
    RecordProperty("native_xy_capture_phase", referencePhase);
    RecordProperty("native_xy_output", directory.string());
    Stop();
}

TEST_P(RendererRuntimeTest, MultiWorkerTelemetryAdaptivePrepareAndDynamicToggles)
{
    const auto rendererInfo = renderer->GetInfo();
    EXPECT_EQ(rendererInfo.prepareWorkers, 3u);
    EXPECT_EQ(rendererInfo.encodeWorkers, 3u);
    EXPECT_EQ(rendererInfo.transientAliasingMode, TransientAliasingMode::HEAP);
    EXPECT_FALSE(renderer->IsGpuProfilingEnabled());

    // Submit scene + 200 light entities so adaptive rowsPerChunk (clamp(200/6, 64, 512) = 64) splits PrepareLights into > 1 parallel chunks!
    auto setup = Scene();
    for (uint32_t i = 0; i < 200; ++i) {
        RenderEntityId eid{i + 1, 1};
        setup->commands.push_back(CreateRenderEntity{{scene, eid}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, RenderLightDesc{}});
    }
    const uint64_t seq1 = setup->sequence;
    Submit(std::move(setup));
    ASSERT_TRUE(Until([&] {
        return std::ranges::any_of(events, [&](const auto &e) {
            const auto *c = std::get_if<FrameCompleted>(&e);
            return c && c->sequence == seq1;
        });
    }));

    const auto findCompleted = [&](uint64_t targetSeq) -> const FrameCompleted * {
        for (const auto &e : events) {
            if (const auto *c = std::get_if<FrameCompleted>(&e); c && c->sequence == targetSeq)
                return c;
        }
        return nullptr;
    };

    const auto *c1 = findCompleted(seq1);
    ASSERT_NE(c1, nullptr);
    EXPECT_NE(c1->submissionSerial, 0u);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(c1->gpuProfile));
    EXPECT_EQ(c1->telemetry.prepareWorkers, 3u);
    EXPECT_EQ(c1->telemetry.encodeWorkers, 3u);
    EXPECT_GT(c1->telemetry.prepareChunks, 1u);
    EXPECT_FALSE(c1->telemetry.prepareSerialFallback);
    EXPECT_EQ(c1->telemetry.aliasingMode, TransientAliasingMode::HEAP);
    EXPECT_GT(c1->telemetry.livePasses, 0u);
    EXPECT_GE(c1->telemetry.totalCpuMs, 0.0);

    // Dynamically enable GPU profiling and switch transient aliasing to OBJECT without restarting the renderer.
    ASSERT_TRUE(renderer->SetGpuProfilingEnabled(true));
    EXPECT_TRUE(renderer->IsGpuProfilingEnabled());
    ASSERT_TRUE(renderer->SetTransientAliasingMode(TransientAliasingMode::OBJECT));
    EXPECT_EQ(renderer->GetTransientAliasingMode(), TransientAliasingMode::OBJECT);
    EXPECT_FALSE(renderer->SetTransientAliasingMode(TransientAliasingMode::END));

    auto           frame2 = Packet();
    const uint64_t seq2   = frame2->sequence;
    Submit(std::move(frame2));
    ASSERT_TRUE(Until([&] { return findCompleted(seq2) != nullptr; }));

    const auto *c2 = findCompleted(seq2);
    ASSERT_NE(c2, nullptr);
    EXPECT_EQ(c2->telemetry.aliasingMode, TransientAliasingMode::OBJECT);
    EXPECT_EQ(renderer->GetInfo().transientAliasingMode, TransientAliasingMode::OBJECT);
    const auto *profile2 = std::get_if<FrameGpuProfile>(&c2->gpuProfile);
    ASSERT_NE(profile2, nullptr);
    EXPECT_TRUE(std::isfinite(profile2->totalMilliseconds));
    EXPECT_GE(profile2->totalMilliseconds, 0.0);
    EXPECT_FALSE(profile2->intervals.empty());

    // Dynamically disable GPU profiling and switch back to HEAP mode.
    ASSERT_TRUE(renderer->SetGpuProfilingEnabled(false));
    ASSERT_TRUE(renderer->SetTransientAliasingMode(TransientAliasingMode::HEAP));
    auto           frame3 = Packet();
    const uint64_t seq3   = frame3->sequence;
    Submit(std::move(frame3));
    ASSERT_TRUE(Until([&] { return findCompleted(seq3) != nullptr; }));

    const auto *c3 = findCompleted(seq3);
    ASSERT_NE(c3, nullptr);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(c3->gpuProfile));
    EXPECT_EQ(c3->telemetry.aliasingMode, TransientAliasingMode::HEAP);
    EXPECT_EQ(renderer->GetInfo().transientAliasingMode, TransientAliasingMode::HEAP);
    Stop();
}
