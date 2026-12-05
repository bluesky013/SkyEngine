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
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/pipeline/TextureToScreenFeature.h>
#include <aurora/renderer/ISceneGeometryResolver.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Instance.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderTechnique.h>
#include <chrono>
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
#include <thread>
#include <ui/UIPaintContext.h>
#include <windows.h>

using namespace sky;
using namespace sky::aurora;
using namespace std::chrono_literals;

namespace {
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
                    caps->supportedTransforms |= VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
                    caps->currentTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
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
        static inline RotatedSurfaceProbe            *active          = nullptr;
    };
    constexpr SceneId    scene{0, 1};
    constexpr ViewportId viewport{0, 1};
    constexpr ViewId     view{0, 1};
    class RendererRuntimeTest : public testing::TestWithParam<uint32_t> {
    protected:
        void SetUp() override
        {
            info.backend                 = GetParam() == 2 ? API::DX12 : API::VULKAN;
            info.vulkan.dynamicRendering = GetParam() != 1;
            info.prepareWorkers          = 3;
            info.encodeWorkers           = 3;
            info.enableValidation        = true;
            provider                     = CreateRendererProvider();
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
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            do {
                Pump();
                if (predicate())
                    return true;
                if (benchmarkPolling)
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
            RenderEntityDesc entity;
            entity.mesh     = {Key(1201), 1};
            entity.material = {Key(1202), 1};
            packet.commands.push_back(CreateRenderEntity{{scene, {0, 1}}, entity});
            packet.commands.push_back(ResourceCpuReady{Mesh()});
            packet.commands.push_back(ResourceCpuReady{Material()});
        }
        void AddStaticBatches(FramePacket &packet, uint32_t count)
        {
            for (uint32_t i = 0; i < count; ++i) {
                RenderEntityDesc entity;
                entity.mesh       = {Key(1201), 1};
                entity.material   = {Key(1202), 1};
                entity.world[3].x = static_cast<float>(i) * .0001f;
                packet.commands.push_back(CreateRenderEntity{{scene, {i, 1}}, entity});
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
    };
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
    std::array<RenderEntityDesc, 3> entities;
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
    RenderEntityDesc light;
    light.properties.light = {{1, 1, 1}, 1, 0, RenderLightKind::DIRECTIONAL, {0, 0, -1}};
    for (const auto target : {scene, scaledScene}) {
        for (uint32_t i = 0; i < entities.size(); ++i)
            packet->commands.emplace_back(CreateRenderEntity{{target, {i, 1}}, entities[i]});
        packet->commands.emplace_back(CreateRenderEntity{{target, {3, 1}}, light});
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
    const std::array scales{Vector3{1, 1, 1},
                            Vector3{1.f / 4096, 1.f / 4096, 1.f / 4096},
                            Vector3{1.f / 32768, 1.f / 32768, 1.f / 32768},
                            Vector3{0x1p-30f, 0x1p-30f, 0x1p-30f},
                            Vector3{65536, 65536, 65536},
                            Vector3{1.f / 32768, 512, 1.f / 4096},
                            Vector3{.001f, .01f, 1000}};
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
            entities[2].world.v[12]          = state == 1 ? 0.f : 10.f;
            light.properties.light.intensity = state == 2 ? 0.f : 1.f;
            std::vector<RenderCommand> commands;
            for (uint32_t i = 0; i < entities.size(); ++i) {
                auto scaled = entities[i];
                scaled.mesh = {key, 1};
                for (uint32_t column = 0; column < 3; ++column)
                    for (uint32_t row = 0; row < 3; ++row)
                        scaled.world.v[column * 4 + row] /= scale.v[column];
                commands.emplace_back(UpdateRenderEntity{{scene, {i, 1}}, entities[i], revision});
                commands.emplace_back(UpdateRenderEntity{{scaledScene, {i, 1}}, scaled, revision});
            }
            for (const auto target : {scene, scaledScene})
                commands.emplace_back(UpdateRenderEntity{{target, {3, 1}}, light, revision});
            ++revision;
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

TEST_P(RendererRuntimeTest, ProbeEquivalentWorldGeometryAcrossLocalScales)
{
    CheckGiLocalScale(SceneGiMethod::PROBES);
}

TEST_P(RendererRuntimeTest, VctEquivalentWorldGeometryAcrossLocalScales)
{
    CheckGiLocalScale(SceneGiMethod::VCT);
}

TEST_P(RendererRuntimeTest, VctProbeCacheEquivalentWorldGeometryAcrossLocalScales)
{
    CheckGiLocalScale(SceneGiMethod::VCT_PROBES);
}

TEST_P(RendererRuntimeTest, DynamicGiOffscreenBounceLightAndOccluderChanges)
{
    constexpr uint32_t size = 64;
    Stop();
    events.clear();
    info.gpuProfiling = true;
    Create();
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
    RenderEntityDesc receiver;
    receiver.mesh            = {Key(1201), 1};
    receiver.material        = {Key(1301), 1};
    receiver.world.v[14]     = .5f;
    RenderEntityDesc bounce  = receiver;
    bounce.material          = {Key(1302), 1};
    bounce.world.v[0]        = -4;
    bounce.world.v[5]        = -4;
    bounce.world.v[10]       = -1;
    bounce.world.v[14]       = -1;
    RenderEntityDesc blocker = receiver;
    blocker.material         = {Key(1303), 1};
    blocker.world.v[0] = blocker.world.v[5] = 4;
    blocker.world.v[12]                     = 10;
    blocker.world.v[14]                     = -.25f;
    RenderEntityDesc light;
    light.properties.light = {{1, 1, 1}, 1, 0, RenderLightKind::DIRECTIONAL, {0, 0, -1}};
    packet->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, receiver});
    packet->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, bounce});
    packet->commands.emplace_back(CreateRenderEntity{{scene, {2, 1}}, blocker});
    packet->commands.emplace_back(CreateRenderEntity{{scene, {3, 1}}, light});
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
    auto changed        = Packet({UpdateRenderEntity{{scene, {2, 1}}, blocker, 1}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_LT(Pixels(sequence, viewport)->bytes[center], std::max(3, red / 3));
    RecordProperty("occluded_red", int(Pixels(sequence, viewport)->bytes[center]));
    capture("occluded_rgba8", sequence);
    light.properties.light.intensity = 0;
    blocker.world.v[12]              = 10;
    changed                          = Packet({UpdateRenderEntity{{scene, {3, 1}}, light, 1}, UpdateRenderEntity{{scene, {2, 1}}, blocker, 2}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});

    light.properties.light.intensity = 1;
    const SceneId    otherScene{1, 1};
    const ViewId     otherView{1, 1};
    const ViewportId otherOutput{1, 1};
    changed =
        Packet({UpdateRenderEntity{{scene, {3, 1}}, light, 2}, CreateScene{otherScene, {}}, CreateViewport{otherOutput, {.extent = {size, size}}},
                CreateView{otherView, {.scene = otherScene, .output = otherOutput}}, CreateRenderEntity{{otherScene, {0, 1}}, receiver}});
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
    settings.gi.enabled              = true;
    settings.gi.historyWeight        = .99f;
    light.properties.light.intensity = 0;
    changed                          = Packet({UpdateRenderEntity{{scene, {3, 1}}, light, 3}});
    changed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    changed->readbacks.push_back(viewport);
    Submit(std::move(changed));
    Complete(sequence, 60s);
    Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});

    light.properties.light.intensity = 1;
    settings.gi.origin.x             = 100;
    changed                          = Packet({UpdateRenderEntity{{scene, {3, 1}}, light, 4}});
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
    changed              = Packet({ResourceCpuReady{std::move(unsupported)}, UpdateRenderEntity{{scene, {1, 1}}, bounce, 1}});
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
    changed                   = Packet({ResourceCpuReady{material(1302, {1, .02f, .02f, 1})}, UpdateRenderEntity{{scene, {1, 1}}, bounce, 2}});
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
        changed = Packet({ResourceCpuReady{std::move(mesh)}, UpdateRenderEntity{{scene, {0, 1}}, receiver, ++transformRevision},
                          UpdateRenderEntity{{scene, {1, 1}}, bounce, ++transformRevision},
                          UpdateRenderEntity{{scene, {2, 1}}, blocker, ++transformRevision}});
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
                    frame->commands.emplace_back(UpdateRenderEntity{{scene, {1, 1}}, bounce, ++transformRevision});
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
                            if (interval.label == "scene.gi.trace" || interval.label == "scene.gi.irradiance" ||
                                interval.label == "scene.gi.visibility") {
                                total += interval.milliseconds;
                                ++intervals;
                            }
                    }
                ASSERT_EQ(intervals, 3u);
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

TEST_P(RendererRuntimeTest, VctIncrementalMatchesFullRebuildAndRecoversAfterRejectedFrames)
{
    constexpr uint32_t size = 64;
    Stop();
    events.clear();
    info.gpuProfiling = true;
    Create();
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
    RenderEntityDesc receiver;
    receiver.mesh            = {Key(1201), 1};
    receiver.material        = {Key(1301), 1};
    receiver.world.v[14]     = .5f;
    RenderEntityDesc bounce  = receiver;
    bounce.material          = {Key(1302), 1};
    bounce.world.v[0]        = -4;
    bounce.world.v[5]        = -4;
    bounce.world.v[10]       = -1;
    bounce.world.v[14]       = -1;
    RenderEntityDesc blocker = receiver;
    blocker.material         = {Key(1303), 1};
    blocker.world.v[0] = blocker.world.v[5] = 4;
    blocker.world.v[12]                     = 10;
    blocker.world.v[14]                     = -.25f;
    RenderEntityDesc light;
    light.properties.light = {{1, 1, 1}, 1, 0, RenderLightKind::DIRECTIONAL, {0, 0, -1}};
    packet->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, receiver});
    packet->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, bounce});
    packet->commands.emplace_back(CreateRenderEntity{{scene, {2, 1}}, blocker});
    packet->commands.emplace_back(CreateRenderEntity{{scene, {3, 1}}, light});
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
        auto changed        = Packet({UpdateRenderEntity{{scene, {2, 1}}, blocker, revision++}});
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
        light.properties.light.intensity = 0;
        auto rejected                    = Packet({UpdateRenderEntity{{scene, {3, 1}}, light, revision++}});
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
        light.properties.light.intensity = 1;
        auto restored                    = Packet({UpdateRenderEntity{{scene, {3, 1}}, light, revision++}});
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
    auto recolored  = Packet({ResourceCpuReady{std::move(green)}, UpdateRenderEntity{{scene, {1, 1}}, bounce, revision++}});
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
    auto added             = Packet({ResourceCpuReady{std::move(redMaterial)}, CreateRenderEntity{{scene, {4, 1}}, overlap}});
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
        bounce.world.v[12] = scenario % 2 ? -.75f : .75f;
        auto rejected      = Packet({UpdateRenderEntity{{scene, {1, 1}}, bounce, revision++}});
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
        auto frame         = Packet({UpdateRenderEntity{{scene, {1, 1}}, bounce, revision++}});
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

TEST_P(RendererRuntimeTest, SceneGeometrySameVersionCpuRetryAfterBudgetRelease)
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
    RenderEntityDesc entity;
    entity.mesh     = {filler.resource, 1};
    entity.material = {Key(1202), 1};
    initial->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, entity});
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
    render(Packet({ResourceCpuReady{mesh}, CreateRenderEntity{{scene, {0, 1}}, entity}}));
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

TEST_P(RendererRuntimeTest, VctLargeOriginIncrementalMatchesFullRebuild)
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
            RenderEntityDesc receiver;
            receiver.mesh       = {Key(1201), 1};
            receiver.material   = {Key(1301), 1};
            receiver.world.v[0] = receiver.world.v[5] = .025f;
            receiver.world.v[14]                      = origin + .046875f;
            auto bounce                               = receiver;
            bounce.material                           = {Key(1302), 1};
            bounce.world.v[0] = bounce.world.v[5] = -.025f;
            bounce.world.v[10]                    = -1;
            bounce.world.v[14]                    = origin + .0234375f;
            RenderEntityDesc light;
            light.properties.light    = {{1, 1, 1}, 4, 0, RenderLightKind::DIRECTIONAL, {-1, 0, -.25f}};
            const uint32_t generation = nextGeneration++;
            render({ResourceCpuReady{Mesh()}, ResourceCpuReady{materials[0]}, ResourceCpuReady{materials[1]}, UpdateView{view, camera, revision++},
                    CreateRenderEntity{{scene, {0, generation}}, receiver}, CreateRenderEntity{{scene, {1, generation}}, bounce},
                    CreateRenderEntity{{scene, {2, generation}}, light}});
            render();
            ASSERT_TRUE(Pixels(sequence, viewport));
            const size_t center = ((size / 2) * size + size / 2) * 4;
            RecordProperty("large_origin_case_" + std::to_string(generation) + "_red", int(Pixels(sequence, viewport)->bytes[center]));
            EXPECT_GT(Pixels(sequence, viewport)->bytes[center], 8);
            compare();
            bounce.world.v[14] += .0078125f;
            render({UpdateRenderEntity{{scene, {1, generation}}, bounce, revision++}});
            compare();
            render({DestroyRenderEntity{{scene, {1, generation}}}});
            compare();
            Pixel(sequence, viewport, size / 2, size / 2, {0, 0, 0});
            render({DestroyRenderEntity{{scene, {0, generation}}}, DestroyRenderEntity{{scene, {2, generation}}}});
        }
    }
}

TEST_P(RendererRuntimeTest, ProbeHistoryRejectedFrameMatchesSkippedSubmission)
{
    CheckGiRejectedHistory(SceneGiMethod::PROBES);
}

TEST_P(RendererRuntimeTest, VctProbeCacheRejectedFrameAndRefreshRecovery)
{
    CheckGiRejectedHistory(SceneGiMethod::VCT_PROBES);
}

TEST_P(RendererRuntimeTest, ProbeRejectedSettingsRollbackPreservesAcceptedHistory)
{
    for (const auto change : {GiHistoryChange::DISABLE, GiHistoryChange::LAYOUT})
        CheckGiRejectedHistory(SceneGiMethod::PROBES, change);
}

TEST_P(RendererRuntimeTest, VctProbeCacheRejectedSettingsRollbackPreservesAcceptedHistory)
{
    for (const auto change : {GiHistoryChange::DISABLE, GiHistoryChange::LAYOUT, GiHistoryChange::RESOLUTION})
        CheckGiRejectedHistory(SceneGiMethod::VCT_PROBES, change);
}

TEST_P(RendererRuntimeTest, VctRejectedSettingsRollbackPreservesAcceptedHistory)
{
    for (const auto change : {GiHistoryChange::DISABLE, GiHistoryChange::LAYOUT, GiHistoryChange::RESOLUTION})
        CheckGiRejectedHistory(SceneGiMethod::VCT, change);
}

void RendererRuntimeTest::CheckGiRejectedHistory(SceneGiMethod method, GiHistoryChange change)
{
    SCOPED_TRACE(int(change));
    std::vector<std::vector<uint8_t>> expected;
    for (uint32_t rejected = 0; rejected < 2; ++rejected) {

        constexpr uint32_t size = 64;
        Stop();
        sequence = 0;
        events.clear();
        info.gpuProfiling = true;
        Create();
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
        RenderEntityDesc receiver;
        receiver.mesh            = {Key(1201), 1};
        receiver.material        = {Key(1301), 1};
        receiver.world.v[14]     = .5f;
        RenderEntityDesc bounce  = receiver;
        bounce.material          = {Key(1302), 1};
        bounce.world.v[0]        = -4;
        bounce.world.v[5]        = -4;
        bounce.world.v[10]       = -1;
        bounce.world.v[14]       = -1;
        RenderEntityDesc blocker = receiver;
        blocker.material         = {Key(1303), 1};
        blocker.world.v[0] = blocker.world.v[5] = 4;
        blocker.world.v[12]                     = 10;
        blocker.world.v[14]                     = -.25f;
        RenderEntityDesc light;
        light.properties.light = {{1, 1, 1}, 1, 0, RenderLightKind::DIRECTIONAL, {0, 0, -1}};
        packet->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, receiver});
        packet->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, bounce});
        packet->commands.emplace_back(CreateRenderEntity{{scene, {2, 1}}, blocker});
        packet->commands.emplace_back(CreateRenderEntity{{scene, {3, 1}}, light});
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
        settings.gi.method                      = method;
        if (method != SceneGiMethod::PROBES) {
            settings.gi.origin  = {-4, -4, -2};
            settings.gi.spacing = 1;
            settings.gi.countX = settings.gi.countY = 9;
            settings.gi.countZ                      = 5;
            settings.gi.vctResolution               = 32;
        }
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        Submit(std::move(packet));
        Complete(sequence, 60s);
        const auto render = [&](std::vector<RenderCommand> commands = {}) {
            auto frame = Packet(std::move(commands));
            frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
            frame->readbacks.push_back(viewport);
            Submit(std::move(frame));
            Complete(sequence, 60s);
        };

        settings.gi.enabled       = true;
        settings.gi.debug         = SceneGiDebug::INDIRECT_ONLY;
        settings.gi.historyWeight = .7f;
        if (method == SceneGiMethod::VCT_PROBES) {
            settings.gi.probesPerFrame = 4096;
            render();
            ASSERT_TRUE(Pixels(sequence, viewport));
            EXPECT_GT(Pixels(sequence, viewport)->bytes[((size / 2) * size + size / 2) * 4], 8);
        }
        settings.gi.probesPerFrame = 7;
        for (uint32_t frame = 0; frame < 18; ++frame)
            render();
        std::vector<RenderCommand> changes;
        if (change == GiHistoryChange::LIGHTING && method == SceneGiMethod::VCT_PROBES) {
            light.properties.light.intensity = .5f;
            blocker.world.v[12]              = .5f;
            changes                          = {UpdateRenderEntity{{scene, {3, 1}}, light, 2}, UpdateRenderEntity{{scene, {2, 1}}, blocker, 2}};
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
            failed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
            const auto failure = [&] {
                ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }, 60s));
                EXPECT_FALSE(Pixels(sequence, viewport));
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
        const uint32_t comparisonFrames = change == GiHistoryChange::LIGHTING && method == SceneGiMethod::VCT_PROBES ? 60 : 8;
        for (uint32_t frame = 0; frame < comparisonFrames; ++frame) {
            render(frame == 0 && !rejected ? changes : std::vector<RenderCommand>{});
            ASSERT_TRUE(Pixels(sequence, viewport));
            if (!rejected)
                expected.push_back(Pixels(sequence, viewport)->bytes);
            else {
                const auto &actual = Pixels(sequence, viewport)->bytes;
                ASSERT_EQ(actual.size(), expected[frame].size());
                uint32_t maximum = 0;
                for (size_t i = 0; i < actual.size(); ++i)
                    maximum = std::max(maximum, uint32_t(std::abs(int(actual[i]) - int(expected[frame][i]))));
                EXPECT_EQ(maximum, 0u) << "frame=" << frame;
            }
        }
        if (change != GiHistoryChange::LIGHTING)
            continue;
        if (method == SceneGiMethod::VCT_PROBES) {
            light.properties.light.intensity = 0;
            render({UpdateRenderEntity{{scene, {3, 1}}, light, 3}});
            const uint32_t sweep =
                (settings.gi.countX * settings.gi.countY * settings.gi.countZ + settings.gi.probesPerFrame - 1) / settings.gi.probesPerFrame;
            for (uint32_t frame = 1; frame < sweep; ++frame)
                render();
            ASSERT_TRUE(Pixels(sequence, viewport));
            const size_t center = ((size / 2) * size + size / 2) * 4;
            EXPECT_LT(Pixels(sequence, viewport)->bytes[center], 4);
            settings.gi.enabled = 0;
            render();
            for (const auto &event : events)
                if (const auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence == sequence)
                    if (const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile))
                        for (const auto &interval : profile->intervals) {
                            EXPECT_FALSE(interval.label.starts_with("scene.gi."));
                            EXPECT_FALSE(interval.label.starts_with("scene.vct."));
                        }
            light.properties.light.intensity = 1;
            blocker.world.v[12]              = 10;
            settings.gi.enabled              = 1;
            render({UpdateRenderEntity{{scene, {3, 1}}, light, 4}, UpdateRenderEntity{{scene, {2, 1}}, blocker, 3}});
            for (uint32_t frame = 1; frame < sweep; ++frame)
                render();
            ASSERT_TRUE(Pixels(sequence, viewport));
            EXPECT_GT(Pixels(sequence, viewport)->bytes[center], 8);
        }
    }
}

TEST_P(RendererRuntimeTest, SponzaVctComparisonBenchmark)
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
    std::vector<RenderEntityDesc>        entities;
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
        RenderEntityDesc entity;
        entity.mesh                  = {mesh.resource, 1};
        entity.material              = {material.resource, 1};
        entity.properties.castShadow = entity.properties.receiveShadow = true;
        entities.push_back(entity);
        packet->commands.emplace_back(CreateRenderEntity{{scene, {i, 1}}, entity});
        packet->commands.emplace_back(ResourceCpuReady{std::move(mesh)});
        packet->commands.emplace_back(ResourceCpuReady{std::move(material)});
        triangles += indices / 3;
    }
    ASSERT_EQ(triangles, 262241u);
    RenderEntityDesc light;
    light.properties.light = {{1, .94f, .84f}, 2, 0, RenderLightKind::DIRECTIONAL, {.45f, -1, .3f}, 0, .785398f, true};
    packet->commands.emplace_back(CreateRenderEntity{{scene, {25, 1}}, light});
    auto movingMesh     = Mesh();
    movingMesh.resource = Key(2200);
    RenderEntityDesc blocker;
    blocker.mesh        = {movingMesh.resource, 1};
    blocker.material    = {Key(2105), 1};
    blocker.world.v[13] = 2;
    packet->commands.emplace_back(ResourceCpuReady{std::move(movingMesh)});
    packet->commands.emplace_back(CreateRenderEntity{{scene, {26, 1}}, blocker});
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
                        if (interval.label == "scene.gi.irradiance")
                            result.irradiance += interval.milliseconds;
                        if (interval.label == "scene.gi.visibility")
                            result.visibility += interval.milliseconds;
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
            blocker.world.v[12]                = mode == 1 && target ? .3f : 0;
            entities[0].world.v[12]            = mode == 2 && target ? .05f : 0;
            light.properties.light.direction.x = mode == 3 && target ? .5f : .45f;
            return std::vector<RenderCommand>{UpdateRenderEntity{{scene, {26, 1}}, blocker, ++revision},
                                              UpdateRenderEntity{{scene, {0, 1}}, entities[0], ++revision},
                                              UpdateRenderEntity{{scene, {25, 1}}, light, ++revision}};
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
                    commands.emplace_back(UpdateRenderEntity{{scene, {26, 1}}, blocker, ++revision});
                }
                if (mode == 2) {
                    entities[0].world.v[12] = sample % 2 ? .05f : 0;
                    commands.emplace_back(UpdateRenderEntity{{scene, {0, 1}}, entities[0], ++revision});
                }
                if (mode == 3) {
                    light.properties.light.direction.x = sample % 2 ? .5f : .45f;
                    commands.emplace_back(UpdateRenderEntity{{scene, {25, 1}}, light, ++revision});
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
        light.properties.light.direction.x            = .45f;
        render({UpdateRenderEntity{{scene, {26, 1}}, blocker, ++revision}, UpdateRenderEntity{{scene, {0, 1}}, entities[0], ++revision},
                UpdateRenderEntity{{scene, {25, 1}}, light, ++revision}});
        if (settings.gi.method == SceneGiMethod::VCT_PROBES) {
            settings.gi.debug                = SceneGiDebug::INDIRECT_ONLY;
            light.properties.light.intensity = 0;
            render({UpdateRenderEntity{{scene, {25, 1}}, light, ++revision}});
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
            settings.gi.strength             = 1;
            light.properties.light.intensity = 2;
            render({UpdateRenderEntity{{scene, {25, 1}}, light, ++revision}});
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
            render({UpdateRenderEntity{{scene, {0, 1}}, entities[0], ++revision}}, true);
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

TEST_P(RendererRuntimeTest, ExplicitComputeAndFullscreenRunWithoutSceneMaterialOrBatch)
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

TEST_P(RendererRuntimeTest, ExplicitComputeRejectsMissingActiveBatch)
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

TEST_P(RendererRuntimeTest, ExplicitFullscreenRejectsMissingActiveBatch)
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
        RenderEntityDesc entity;
        entity.mesh       = first->parts.front().mesh;
        entity.material   = materials[i];
        entity.world.v[0] = entity.world.v[5] = entity.world.v[10] = .4f;
        entity.world.v[12]                                         = (static_cast<float>(i) - 1) * (2.f / 3);
        entity.world.v[14]                                         = .5f;
        packet->commands.push_back(CreateRenderEntity{{scene, {i, 1}}, entity});
    }
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {166, 184, 209});
    Pixel(sequence, viewport, 12, 4, {5, 6, 6});
    Pixel(sequence, viewport, 20, 4, {0, 0, 255});
}

TEST_P(RendererRuntimeTest, SceneQueueUsesTheMatchingTagInsteadOfTheFirstTechnique)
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

TEST_P(RendererRuntimeTest, SceneQueueOmitsMaterialsWithoutItsTag)
{
    auto packet = Scene();
    AddMesh(*packet);
    std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques.front().tag = Name("shadow");
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {0, 0, 0});
}

TEST_P(RendererRuntimeTest, MissingImageInAnotherTechniqueDoesNotSuppressTheOpaqueQueue)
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

TEST_P(RendererRuntimeTest, DuplicateTechniqueTagsFailBeforeRendering)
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
    RenderEntityDesc entity;
    entity.mesh        = resources->parts.front().mesh;
    entity.material    = resources->parts.front().material;
    entity.world.v[14] = .5f;
    packet->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, FeaturePreparationFailureNeverRecordsAndStillRetires)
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

TEST_P(RendererRuntimeTest, B13FeatureBuildFailureDiscardsTheFrameThenRetires)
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
    RenderEntityDesc entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1203), 1};
    packet->commands.push_back(CreateRenderEntity{{secondScene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, B13DisableAndRetireFeatureReleaseInstanceAfterFrames)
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

TEST_P(RendererRuntimeTest, B13MalformedUiPayloadRejectsAtomicallyThenValidFrameContinues)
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

TEST_P(RendererRuntimeTest, B13QueuedCompositionFramesKeepTheirOwnRevisionAndSize)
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

TEST_P(RendererRuntimeTest, B13StaleGenerationNeverSamplesAReplacementOutput)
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

TEST_P(RendererRuntimeTest, B13UnavailableNativeUiDoesNotRemoveTheSharedOffscreenProducer)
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

TEST_P(RendererRuntimeTest, EmptyFrameCompletesWithoutSubmissionAndQueueBackpressureRetainsOwnership)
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
    auto             packet = Scene();
    RenderEntityDesc entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, LateResourcesBecomeResidentWithoutAnotherHostPacket)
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

TEST_P(RendererRuntimeTest, MovingMeshKeepsMaterialWhileViewportIsSuspended)
{
    auto first = Scene();
    AddMesh(*first);
    Submit(std::move(first));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});

    for (uint64_t revision = 2; revision != 5; ++revision) {
        auto mesh              = Mesh();
        mesh.resource.revision = revision;
        RenderEntityDesc entity;
        entity.mesh        = {mesh.resource, revision};
        entity.material    = {Key(1202), revision};
        entity.world.v[12] = .1f;
        auto hidden        = Packet(
            {ResizeViewport{viewport, {}, revision * 2}, UpdateRenderEntity{{scene, {0, 1}}, entity, revision}, ResourceCpuReady{std::move(mesh)}});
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

TEST_P(RendererRuntimeTest, StaleEpochRejectsWholePacketAndLaterPacketsContinue)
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

TEST_P(RendererRuntimeTest, EveryMaterialVariantIsValidatedBeforeApplyingThePacket)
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

TEST_P(RendererRuntimeTest, SceneProjectionFailureIsIsolatedAndViewUpdateResumesIt)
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

TEST_P(RendererRuntimeTest, ChunkBudgetDefersFrozenDrawUntilItsExactResourcesAreResident)
{
    Stop();
    events.clear();
    info.maxUploadBytesPerFrame = 16;
    Create();
    auto             packet = Scene();
    RenderEntityDesc entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, SharedUploadSurvivesOneSubscriberAndCancelsAfterTheLast)
{
    Stop();
    events.clear();
    info.maxUploadBytesPerFrame = 16;
    Create();
    auto             packet = Scene();
    RenderEntityDesc entity;
    entity.mesh = {Key(1201), 1};
    packet->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, entity});
    packet->commands.push_back(CreateRenderEntity{{scene, {1, 1}}, entity});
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

TEST_P(RendererRuntimeTest, HotUpdateUsesTheFrozenOldMaterialUntilTheNewVersionIsResident)
{
    auto             packet = Scene();
    RenderEntityDesc entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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
    auto update                                                          = Packet({UpdateRenderEntity{{scene, {0, 1}}, entity, 1}});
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

TEST_P(RendererRuntimeTest, DefaultDescriptorCapacityRejectsOversizedFrame)
{
    if (GetParam() == 2)
        GTEST_SKIP() << "DX12 uses a shared resource descriptor heap rather than Vulkan descriptor set limits";
    auto packet = Scene();
    AddStaticBatches(*packet, 300);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::OUT_OF_MEMORY);
}

TEST_P(RendererRuntimeTest, ConfiguredDescriptorCapacityRendersLargeFramesAcrossLeaseReuse)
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

TEST_P(RendererRuntimeTest, InvalidWorkerConfigurationAndWrongThreadSubmissionAreRejected)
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

TEST_P(RendererRuntimeTest, PrepareKernelFailurePausesOnlyItsSceneAndCanResume)
{
    auto packet = Scene();
    packet->readbacks.clear();
    RenderEntityDesc invalid;
    invalid.world.v[12]      = std::numeric_limits<float>::max();
    invalid.properties.light = {{1, 1, 1}, 1, std::numeric_limits<float>::max()};
    packet->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, invalid});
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
    auto resume = Packet({UpdateRenderEntity{{scene, {0, 1}}, {}, 1}, DestroyView{{1, 1}}});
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

INSTANTIATE_TEST_SUITE_P(Windows, RendererRuntimeTest, testing::Values(0u, 1u, 2u));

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
    RenderEntityDesc receiver;
    receiver.mesh                     = {mesh.resource, 1};
    receiver.material                 = {material.resource, 1};
    receiver.world.v[14]              = .8f;
    receiver.properties.receiveShadow = true;
    auto caster                       = receiver;
    caster.world.v[0] = caster.world.v[5] = .35f;
    caster.world.v[12]                    = 1.6f;
    caster.world.v[14]                    = .2f;
    caster.properties.castShadow          = true;
    RenderEntityDesc light;
    light.properties.light.kind       = RenderLightKind::DIRECTIONAL;
    light.properties.light.direction  = {-0.936329f, 0, 0.351123f};
    light.properties.light.intensity  = 2;
    light.properties.light.castShadow = true;
    auto  initial                     = Scene();
    auto &camera                      = std::get<CreateView>(initial->commands[2]).desc;
    camera.cameraPosition             = {0, 0, -1};
    initial->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, receiver});
    initial->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, caster});
    initial->commands.emplace_back(CreateRenderEntity{{scene, {2, 1}}, light});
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
    light.properties.light.castShadow = false;
    const auto lit                    = sample({UpdateRenderEntity{{scene, {2, 1}}, light, 1}});
    EXPECT_GT(lit, 150);
    light.properties.light.intensity = 0;
    const auto dark                  = sample({UpdateRenderEntity{{scene, {2, 1}}, light, 2}});
    EXPECT_NEAR(dark, 8, 2);
    light.properties.light.intensity  = 2;
    light.properties.light.castShadow = true;
    receiver.properties.receiveShadow = false;
    EXPECT_NEAR(sample({UpdateRenderEntity{{scene, {2, 1}}, light, 3}, UpdateRenderEntity{{scene, {0, 1}}, receiver, 1}}), lit, 2);
    receiver.properties.receiveShadow = true;
    EXPECT_NEAR(sample({UpdateRenderEntity{{scene, {0, 1}}, receiver, 2}, DestroyRenderEntity{{scene, {1, 1}}}}), lit, 2);
    EXPECT_TRUE(Until([&] { return Find<EntityDestroyed>() != nullptr; }));
    // A sloped receiver must remain lit when it also writes the shadow map.
    uint64_t shadowRevision = 4;
    for (const float slope : {2.5f, 8.f}) {
        light.properties.light.direction = {-slope, .3f, 1};
        for (const float offset : {.013f, .027f, .041f}) {
            receiver.world.v[12]           = offset;
            receiver.properties.castShadow = false;
            const auto unshadowed          = sample(
                {UpdateRenderEntity{{scene, {2, 1}}, light, ++shadowRevision}, UpdateRenderEntity{{scene, {0, 1}}, receiver, ++shadowRevision}});
            receiver.properties.castShadow = true;
            EXPECT_NEAR(sample({UpdateRenderEntity{{scene, {0, 1}}, receiver, ++shadowRevision}}), unshadowed, 2)
                << "slope=" << slope << " offset=" << offset;
        }
    }
    receiver.properties.castShadow   = false;
    receiver.world.v[12]             = 0;
    light.properties.light.direction = {-0.936329f, 0, 0.351123f};
    sample({UpdateRenderEntity{{scene, {2, 1}}, light, ++shadowRevision}, UpdateRenderEntity{{scene, {0, 1}}, receiver, ++shadowRevision}});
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
    EXPECT_NEAR(sample({ResourceCpuReady{std::move(transparent)}, CreateRenderEntity{{scene, {3, 1}}, caster}}), lit, 2);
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
    auto             initial = Scene();
    RenderEntityDesc entity;
    entity.mesh       = {Key(1201), 1};
    entity.material   = {material.resource, 1};
    entity.world.v[0] = entity.world.v[5] = .25f;
    entity.world.v[13]                    = .5f;
    initial->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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
    auto             initial = Scene();
    RenderEntityDesc entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {material.resource, 1};
    initial->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, PhysicalSurfaceBrdfBoundsWhiteFurnaceEnergy)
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
    auto             packet = Scene();
    RenderEntityDesc entity;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    entity.world.v[14] = .5f;
    packet->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, ProductionLitUsesPhysicalUnitsInverseSquareMetalnessAndRoughness)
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
    RenderEntityDesc entity;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    entity.world.v[14] = .5f;
    RenderEntityDesc light;
    light.properties.light.kind      = RenderLightKind::POINT;
    light.properties.light.unit      = RenderLightUnit::PHOTOMETRIC;
    light.properties.light.range     = 1000;
    light.properties.light.intensity = 80000;
    light.world.v[14]                = -1;
    initial->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
    initial->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, light});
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
        packet->commands.emplace_back(UpdateRenderEntity{{scene, {0, 1}}, entity, packet->sequence});
        packet->commands.emplace_back(UpdateRenderEntity{{scene, {1, 1}}, light, packet->sequence});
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
    light.world.v[14]   = -2;
    const auto farLight = sample();
    EXPECT_NEAR(static_cast<float>(nearLight[0]) / std::max<uint8_t>(farLight[0], 1), 4.f, .2f);
    light.properties.light.kind      = RenderLightKind::DIRECTIONAL;
    light.properties.light.direction = {0, 0, 1};
    EXPECT_NEAR(sample()[0], nearLight[0], 2);
    light.properties.light.kind      = RenderLightKind::POINT;
    light.properties.light.unit      = RenderLightUnit::LEGACY_RELATIVE;
    light.properties.light.intensity = 1;
    const auto legacyFar             = sample();
    light.world.v[14]                = -1;
    EXPECT_NEAR(sample()[0], legacyFar[0], 1);
    light.properties.light.kind                                      = RenderLightKind::DIRECTIONAL;
    light.properties.light.unit                                      = RenderLightUnit::PHOTOMETRIC;
    light.properties.light.intensity                                 = 100;
    material.material->techniques.front().parameters.values[0].value = MakeShaderData(Vector4{.8f, .1f, .02f, 1});
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{.25f, 1, 0, 0});
    const auto metal                                                 = sample();
    EXPECT_GT(metal[0], 35);
    EXPECT_LT(metal[1], 8);
    EXPECT_LT(metal[2], 3);
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{1, 1, 0, 0});
    EXPECT_LT(sample()[0], 2);
    light.properties.light.intensity = 0;
    const auto unlit                 = sample();
    EXPECT_EQ(unlit, (std::array<uint8_t, 3>{0, 0, 0}));
}

TEST_P(RendererRuntimeTest, AuthoredSpecularWithoutWeatherGeneratesBoundedDfgAndHonorsOverride)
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
    RenderEntityDesc entity;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    entity.world.v[14] = .5f;
    RenderEntityDesc light;
    light.properties.light.kind      = RenderLightKind::DIRECTIONAL;
    light.properties.light.unit      = RenderLightUnit::PHOTOMETRIC;
    light.properties.light.direction = {0, 0, 1};
    light.properties.light.intensity = 1000;
    const auto image                 = [&](RenderResourceKey key, std::array<uint16_t, 4> color) {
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
    initial->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
    initial->commands.emplace_back(CreateRenderEntity{{scene, {1, 1}}, light});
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
        packet->commands.emplace_back(UpdateRenderEntity{{scene, {0, 1}}, entity, packet->sequence});
        packet->commands.emplace_back(UpdateRenderEntity{{scene, {1, 1}}, light, packet->sequence});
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
    light.properties.light.intensity                                 = 0;
    camera.cameraPosition                                            = {std::sqrt(1.f - .0078125f * .0078125f), 0, -.0078125f};
    material.material->techniques.front().parameters.values[1].value = MakeShaderData(Vector4{.5546875f, 1, 0, 0});
    const auto grazing                                               = sample();
    EXPECT_LE(grazing, 129);
    EXPECT_GE(grazing, 120);
    inputs[2] = Key(1402);
    EXPECT_NEAR(sample(), 64, 1);
}

TEST_P(RendererRuntimeTest, EnvironmentInputsUseNeutralDefaultsExactVersionsAndPrefilteredMip)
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
    RenderEntityDesc entity;
    entity.world.v[14] = .5f;
    entity.mesh        = {Key(1201), 1};
    entity.material    = {material.resource, 1};
    initial->commands.emplace_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, DynamicSkyProbesKeepViewsAndQueuedRevisionsIndependentAndHonorAuthoredOverride)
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
        RenderEntityDesc entity;
        entity.world.v[13] = i ? 5000.f : 100.f;
        entity.world.v[14] = -.5f;
        entity.mesh        = {Key(1201), 1};
        entity.material    = {material.resource, 1};
        initial->commands.emplace_back(CreateRenderEntity{{scene, {i, 1}}, entity});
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

TEST_P(RendererRuntimeTest, UiRepeatedBindingsShareDescriptorsAcrossDifferentClips)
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

TEST_P(RendererRuntimeTest, TransformedRoundedUiUsesLayoutCoordinatesAndSurfaceClip)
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

TEST_P(RendererRuntimeTest, SharedPassLayoutsKeepViewsAndQueuedFrameDataIndependent)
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
    RenderEntityDesc entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    first->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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
    auto next         = Packet({UpdateRenderEntity{{scene, {0, 1}}, entity, 1}});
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

TEST_P(RendererRuntimeTest, SharedBatchShaderCanOmitViewAndUseStaticBatchBinding)
{
    auto  packet           = Scene();
    auto &camera           = std::get<CreateView>(packet->commands[2]).desc;
    camera.projection.v[0] = 0.25f;
    RenderEntityDesc entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, entity});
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

TEST_P(RendererRuntimeTest, ScenePassRejectsWrongSharedLayoutAndDiscardsItsFrame)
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

TEST_P(RendererRuntimeTest, PassUniformRangeMismatchFailsBeforeGpuExecution)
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

TEST_P(RendererRuntimeTest, MissingScenePassHasNoImplicitRasterFallback)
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

TEST_P(RendererRuntimeTest, SharedTextureBindingsKeepProducerOutputsAndQueuedFramesIndependent)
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

TEST_P(RendererRuntimeTest, SharedTextureBindingsRejectStaleOutputThenRecoverAfterDiscard)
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

TEST_P(RendererRuntimeTest, SharedTextureBindingsPinExactAssetVersionsAcrossUploadAndRelease)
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
