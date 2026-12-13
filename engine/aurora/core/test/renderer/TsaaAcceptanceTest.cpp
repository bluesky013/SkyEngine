//
// Created on 2026/12/06.
//

#include "HostSceneFixture.h"
#include "ShaderSourcesFixture.h"
#include "TextureToScreenPass.h"
#include "ToneMapPass.h"
#include "graph/FrameGraphBuilder.h"
#include <D3D12Device.h>
#include <VulkanDevice.h>
#include <VulkanInstance.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <aurora/pipeline/SceneHighlight.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Instance.h>
#include <aurora/rhi/VertexSemantic.h>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <psapi.h>
#include <set>
#include <span>
#include <string_view>
#include <thread>
#include <windows.h>
#include <wrl/client.h>

using namespace sky;
using namespace sky::aurora;
using namespace std::chrono_literals;

namespace {
    constexpr SceneId                      acceptanceScene{0, 1};
    constexpr uint32_t                     qualityWidth = 320, qualityHeight = 180, referenceScale = 4;
    constexpr uint32_t                     warmFrames = 16, measuredFrames = 32;
    constexpr ViewportId                   referenceViewport{3, 1};
    constexpr std::array<const char *, 6>  scenarios{"static", "camera_pan", "rigid", "skinned", "disocclusion", "cut"};
    constexpr std::array<const char *, 10> statisticNames{
        "historyBytes",          "historySlots",          "snapshotBytes",       "phase",
        "resetReason",           "historyBudgetBytes",    "snapshotBudgetBytes", "historyBytesHighWater",
        "historySlotsHighWater", "snapshotBytesHighWater"};

    bool PreservesValidationDiagnostics(const D3D12_INFO_QUEUE_FILTER &filter)
    {
        // Category/ID restrictions cannot prove that every diagnostic severity remains visible.
        if (filter.AllowList.NumCategories || filter.AllowList.NumIDs || filter.DenyList.NumCategories || filter.DenyList.NumIDs)
            return false;
        const std::span allowed(filter.AllowList.pSeverityList, filter.AllowList.NumSeverities);
        for (const auto severity : {D3D12_MESSAGE_SEVERITY_CORRUPTION, D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_SEVERITY_WARNING})
            if (!allowed.empty() && std::ranges::find(allowed, severity) == allowed.end())
                return false;
        for (const auto severity : std::span(filter.DenyList.pSeverityList, filter.DenyList.NumSeverities))
            if (severity != D3D12_MESSAGE_SEVERITY_INFO && severity != D3D12_MESSAGE_SEVERITY_MESSAGE)
                return false;
        return true;
    }

    struct D3D12ValidationCapture {
        struct Sample {
            D3D12_MESSAGE_ID       id{};
            std::array<char, 2048> description{};
        };
        void Record(D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, const char *description)
        {
            size_t group = 0;
            if (severity == D3D12_MESSAGE_SEVERITY_ERROR || severity == D3D12_MESSAGE_SEVERITY_CORRUPTION)
                errors.fetch_add(1, std::memory_order_relaxed);
            else if (severity == D3D12_MESSAGE_SEVERITY_WARNING) {
                warnings.fetch_add(1, std::memory_order_relaxed);
                group = 1;
            } else
                return;
            std::lock_guard lock(mutex);
            auto           &count = sampleCounts[group];
            for (size_t index = 0; index < count; ++index)
                if (samples[group][index].id == id)
                    return;
            if (count == samples[group].size())
                return;
            auto &sample = samples[group][count++];
            sample.id    = id;
            const std::string_view text(description ? description : "");
            std::copy_n(text.data(), std::min(text.size(), sample.description.size() - 1), sample.description.data());
        }
        static void __stdcall Callback(
            D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, LPCSTR description, void *context)
        {
            static_cast<D3D12ValidationCapture *>(context)->Record(severity, id, description);
        }
        void ReportSamples()
        {
            std::lock_guard lock(mutex);
            for (size_t group = 0; group < samples.size(); ++group)
                while (reported[group] < sampleCounts[group]) {
                    const auto &sample = samples[group][reported[group]++];
                    std::cout << "[ TSAA VALIDATION ] D3D12 " << (group ? "warning" : "error") << " id=" << uint32_t(sample.id) << ": "
                              << sample.description.data() << '\n';
                }
        }
        std::atomic<uint64_t>                 errors{0}, warnings{0};
        std::mutex                            mutex;
        std::array<std::array<Sample, 16>, 2> samples{};
        std::array<size_t, 2>                 sampleCounts{}, reported{};
    };

    class ReferenceOutput final : public IFrameGraphFeature {
    public:
        Name GetName() const override
        {
            return Name("test.tsaa.reference-output");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &context, const FrameExtensionPayload &) override
        {
            const auto target = context.GetOutput(referenceViewport);
            if (!target)
                return FrameError{FrameErrorCode::INVALID_STATE, "Reference output was not acquired"};
            // Export declares consumption; graph compilation validates the actual producer and contents.
            return context.Export(target->color);
        }
    };

    class HdrReference final : public ISceneRenderExtension {
    public:
        Name GetName() const override
        {
            return Name("test.tsaa.hdr-reference");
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
            if (!payload.bytes.empty() || payload.outputs != std::vector<ViewportId>{{2, 1}})
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "HDR reference requires only source viewport 2"};
            return {};
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            if (reduce && toneMap)
                return FrameOperationComplete{};
            const std::string                                        source = R"(
#include <aurora/pipeline/TextureToScreenPass.slangh>
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
float4 FSMain(float4 p : SV_Position) : SV_Target {
    int scale = int(gTextureToScreen.Misc.x);
    int2 origin = int2(p.xy) * scale;
    float3 sum = 0;
    for (int y = 0; y < scale; ++y)
        for (int x = 0; x < scale; ++x)
            sum += gSourceTexture.Load(int3(origin + int2(x,y),0)).rgb;
    return float4(sum / float(scale * scale), 1);
}
)";
            const std::array<std::pair<ShaderPtr *, std::string>, 2> programs{
                {{&reduce, source}, {&toneMap, "#include <aurora/pipeline/ToneMap.slang>\n"}}};
            for (const auto &[destination, text] : programs) {
                const auto program = CompileHostRaster(context.GetRendererInfo(), text);
                if (!program.vertex || !program.fragment)
                    return FrameError{FrameErrorCode::COMPILE_FAILED, "HDR reference shader compilation failed"};
                const auto created = context.CreateShader(program);
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                *destination = std::get<ShaderPtr>(created);
            }
            return FrameOperationComplete{};
        }
        FrameOperationResult Build(FrameGraphBuildContext &, const SceneRenderStageContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult
        MeasureSceneColor(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &) override
        {
            const auto target = context.GetOutput(referenceViewport);
            if (stage.view.id != ViewId{2, 1} || stage.extent.width != qualityWidth * referenceScale ||
                stage.extent.height != qualityHeight * referenceScale || !target || target->output.format != PixelFormat::RGBA8_UNORM ||
                target->output.extent.width != qualityWidth || target->output.extent.height != qualityHeight)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "HDR reference requires exact 4x source and RGBA8 destination extents"};
            Image::Descriptor descriptor;
            descriptor.format  = PixelFormat::RGBA32_SFLOAT;
            descriptor.extent  = {qualityWidth, qualityHeight, 1};
            descriptor.usage   = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
            const auto created = context.CreateImage(descriptor);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            const auto reduced = std::get<GraphImageHandle>(created);
            if (!sampler) {
                Sampler::Descriptor desc;
                desc.minFilter = desc.magFilter = Filter::NEAREST;
                desc.addressModeU = desc.addressModeV = desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
                const auto value                                          = context.CreateSampler(desc);
                if (const auto *error = std::get_if<FrameError>(&value))
                    return *error;
                sampler = std::get<SamplerPtr>(value);
            }
            const auto execute = [&](ShaderPtr shader, GraphImageHandle output, const PassResourceBindings &bindings, const char *label) {
                RasterDraw draw;
                draw.shader         = shader;
                draw.command        = {3, 1, 0, 0};
                draw.scissor.extent = {qualityWidth, qualityHeight};
                const PassResourceBindings *groups[]{&bindings};
                auto                        result = PassResourceBindings::Apply(context, draw, groups);
                if (std::holds_alternative<FrameError>(result))
                    return result;
                FrameRasterPass pass;
                pass.color        = output;
                pass.profileLabel = label;
                pass.draws.push_back(std::move(draw));
                return context.Fullscreen(std::move(pass));
            };
            PassResourceBindings reduction(shared::GetTextureToScreenPassReflection());
            for (const auto &result : {reduction.UniformData(shared::TextureToScreenPassBindings::gTextureToScreen,
                                                             shared::TextureToScreenParams{{float(referenceScale), 0, 0, 0}}),
                                       reduction.Image(shared::TextureToScreenPassBindings::gSourceTexture, stage.color)})
                if (std::holds_alternative<FrameError>(result))
                    return result;
            auto result = execute(reduce, reduced, reduction, "test.tsaa.reference.hdr-box");
            if (std::holds_alternative<FrameError>(result))
                return result;
            PassResourceBindings display(shared::GetToneMapPassReflection());
            for (const auto &binding :
                 {display.UniformData(shared::ToneMapPassBindings::gToneMap,
                                      shared::ToneMapParams{uint32_t(RenderToneMapMode::REINHARD), {1.f / qualityWidth, 1.f / qualityHeight, 0, 1}}),
                  display.Image(shared::ToneMapPassBindings::gHdrColor, reduced), display.Sampler(shared::ToneMapPassBindings::gHdrSampler, sampler)})
                if (std::holds_alternative<FrameError>(binding))
                    return binding;
            return execute(toneMap, target->color, display, "test.tsaa.reference.tonemap");
        }

    private:
        ShaderPtr  reduce, toneMap;
        SamplerPtr sampler;
    };
    std::optional<uint64_t> Statistic(const FrameImageStatistics &entry, const char *name)
    {
        const auto found = std::ranges::find_if(entry.values, [&](const auto &value) { return value.name == Name(name); });
        return found == entry.values.end() ? std::nullopt : std::optional(found->value);
    }

    void StatisticsHeader(std::ostream &output)
    {
        output << "scenario,frame,sequence,view,width,height,weight_sum,motion_sum";
        for (const auto *name : statisticNames)
            output << ',' << name;
        for (uint32_t reason = 0; reason < uint32_t(SceneTsaaRejectReason::END); ++reason)
            output << ",reason_" << reason;
        output << '\n';
    }
    bool WriteStatistics(
        std::ostream &output, const char *scenario, uint64_t frame, uint64_t sequence, const std::vector<FrameImageStatistics> &statistics)
    {
        for (const auto &entry : statistics) {
            if (entry.feature != Name("scene.tsaa"))
                return false;
            const uint64_t pixels = uint64_t(entry.extent.width) * entry.extent.height;
            if (!pixels || std::accumulate(entry.bins.begin(), entry.bins.end(), uint64_t{0}) != pixels || entry.channelSums[3] != pixels * 255 ||
                std::accumulate(entry.bins.begin() + uint32_t(SceneTsaaRejectReason::END), entry.bins.end(), uint64_t{0}) != 0)
                return false;
            output << scenario << ',' << frame << ',' << sequence << ',' << entry.view.index << ',' << entry.extent.width << ','
                   << entry.extent.height << ',' << entry.channelSums[1] << ',' << entry.channelSums[2];
            std::array<uint64_t, statisticNames.size()> values{};
            for (size_t i = 0; i < statisticNames.size(); ++i) {
                const auto found = std::ranges::find_if(entry.values, [&](const auto &value) { return value.name == Name(statisticNames[i]); });
                if (found == entry.values.end())
                    return false;
                values[i] = found->value;
                output << ',' << found->value;
            }
            if (values[0] > values[7] || values[1] > values[8] || values[2] > values[9] || values[7] > values[5] || values[9] > values[6])
                return false;
            for (uint32_t reason = 0; reason < uint32_t(SceneTsaaRejectReason::END); ++reason)
                output << ',' << entry.bins[reason];
            output << '\n';
        }
        return bool(output);
    }

    Matrix4 Transform(float x, float y, float z, float sx, float sy, float angle = 0)
    {
        auto result  = RenderIdentityMatrix();
        result.v[0]  = std::cos(angle) * sx;
        result.v[1]  = std::sin(angle) * sx;
        result.v[4]  = -std::sin(angle) * sy;
        result.v[5]  = std::cos(angle) * sy;
        result.v[12] = x;
        result.v[13] = y;
        result.v[14] = z;
        return result;
    }
    uint64_t PrivateBytes()
    {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        return K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters))
                   ? counters.PrivateUsage
                   : 0;
    }
    double Percentile(std::vector<double> values, double fraction)
    {
        if (values.empty())
            return 0;
        std::sort(values.begin(), values.end());
        return values[std::min(values.size() - 1, size_t(std::ceil(fraction * double(values.size()))) - 1)];
    }
    bool WritePpm(const std::filesystem::path &path, const ViewportReadback &read)
    {
        if (read.format != PixelFormat::RGBA8_UNORM || !read.extent.width || !read.extent.height ||
            read.bytes.size() != uint64_t(read.extent.width) * read.extent.height * 4)
            return false;
        std::ofstream output(path, std::ios::binary);
        if (!output)
            return false;
        const uint32_t width = read.extent.width, height = read.extent.height;
        output << "P6\n" << width << ' ' << height << "\n255\n";
        std::vector<char> rgb(read.bytes.size() / 4 * 3);
        for (size_t source = 0, destination = 0; source < read.bytes.size(); source += 4, destination += 3) {
            rgb[destination]     = char(read.bytes[source]);
            rgb[destination + 1] = char(read.bytes[source + 1]);
            rgb[destination + 2] = char(read.bytes[source + 2]);
        }
        output.write(rgb.data(), static_cast<std::streamsize>(rgb.size()));
        output.close();
        return bool(output);
    }
    struct AcceptanceFrame {
        std::vector<ViewportReadback>     images;
        std::vector<FrameImageStatistics> statistics;
        FrameGpuProfile                   profile;
        bool                              complete = false;
    };
    struct ProcessMemory {
        uint64_t local = 0, nonlocal = 0, privateBytes = 0;
    };
    class TsaaAcceptance : public testing::TestWithParam<uint32_t> {
    protected:
        void SetUp() override
        {
            const std::string_view testName = testing::UnitTest::GetInstance()->current_test_info()->name();
            if (testName.starts_with("Performance/")) {
                const char *perf = std::getenv("SKY_TSAA_PERFORMANCE");
                if (!perf || std::string_view(perf) != "1")
                    GTEST_SKIP() << "Set SKY_TSAA_PERFORMANCE=1 for the explicit native benchmark";
            } else if (testName.starts_with("LongStress/")) {
                const char *durationText = std::getenv("SKY_TSAA_STRESS_SECONDS");
                if (!durationText || std::strtoull(durationText, nullptr, 10) == 0)
                    GTEST_SKIP() << "Set SKY_TSAA_STRESS_SECONDS; >=1800 seconds is required for long-stress acceptance";
            }
            previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
            ShaderCompilerFactory::Get().Register(&compiler);
            compilerRegistered           = true;
            info.backend                 = GetParam() == 2 ? API::DX12 : API::VULKAN;
            info.vulkan.dynamicRendering = GetParam() != 1;
            info.encodeWorkers           = 3;
            info.prepareWorkers          = 3;
            info.inflightFrames          = 2;
            info.maxPendingPackets       = 8;
            info.resourceDescriptors     = 8192;
            info.samplerDescriptors      = 1024;
            info.descriptorSets          = 4096;
            info.gpuProfiling            = true;
            // Validation stays enabled for quality/stress; timestamp benchmarks opt out before creation.
            info.enableValidation = !testName.starts_with("Performance/");
            if (!info.enableValidation)
                info.transientPoolBytes = 512ull * 1024 * 1024;
            provider     = CreateRendererProvider();
            auto created = provider->Create(info);
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<IRenderer>>(created));
            renderer = std::move(std::get<std::unique_ptr<IRenderer>>(created));
            ASSERT_TRUE(renderer);
            files = TestShaderSources();
            ASSERT_TRUE(files);
            backend                       = GetParam() == 2 ? "dx12" : GetParam() == 1 ? "vk_renderpass" : "vk_dynamic";
            const char *overrideDirectory = std::getenv("SKY_TSAA_ACCEPTANCE_DIR");
            root                          = overrideDirectory
                                                ? std::filesystem::path(overrideDirectory)
                                                : std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path().parent_path().parent_path() /
                             "cmake-build-debug/tsaa-verification/acceptance-hdr-baseline";
            root /= backend;
        }
        void TearDown() override
        {
            if (renderer) {
                renderer->RequestShutdown();
                EXPECT_TRUE(Wait([&] { return stopped; }, 60s));
                renderer.reset();
            }
            provider.reset();
            StopValidation();
            validationQueue.Reset();
            memoryAdapter.Reset();
            if (compilerRegistered) {
                ShaderCompilerFactory::Get().Register(previousCompiler);
                compilerRegistered = false;
            }
            Instance::Destroy();
        }
        bool Directory(const char *name)
        {
            directory = root / name;
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            if (error) {
                ADD_FAILURE() << error.message();
                return false;
            }
            return true;
        }
        void Pump()
        {
            std::array<RendererEvent, 32> events;
            const auto                    count = renderer->PollEvents(events);
            for (auto &event : std::span(events).first(count)) {
                if (const auto *failure = std::get_if<RendererFailure>(&event)) {
                    ++failures;
                    ADD_FAILURE() << failure->packetSequence << ": " << failure->error.message;
                } else if (const auto *failure = std::get_if<ScenePrepareFailed>(&event)) {
                    ++failures;
                    ADD_FAILURE() << failure->sequence << ": " << failure->error.message;
                } else if (const auto *failure = std::get_if<ViewportFailed>(&event)) {
                    ++failures;
                    ADD_FAILURE() << failure->error.message;
                } else if (auto *read = std::get_if<ViewportReadback>(&event))
                    frames[read->sequence].images.push_back(std::move(*read));
                else if (auto *completed = std::get_if<FrameCompleted>(&event); completed && completed->sequence) {
                    auto &frame = frames[completed->sequence];
                    if (frame.complete || completed->sequence <= lastCompletedSequence) {
                        ++failures;
                        ADD_FAILURE() << "Duplicate completion " << completed->sequence;
                    }
                    lastCompletedSequence = completed->sequence;
                    frame.complete        = true;
                    frame.statistics      = std::move(completed->imageStatistics);
                    ++completedCount;
                    if (const auto *profile = std::get_if<FrameGpuProfile>(&completed->gpuProfile))
                        frame.profile = *profile;
                    else {
                        ++failures;
                        ADD_FAILURE() << "GPU profiling did not produce timestamps";
                    }
                } else if (const auto *resource = std::get_if<ResourceStateChanged>(&event)) {
                    if (resource->state == RenderResourceState::RESIDENT)
                        resident.insert(resource->resource.product);
                    else if (resource->state == RenderResourceState::FAILED || resource->state == RenderResourceState::CANCELLED) {
                        ++failures;
                        ADD_FAILURE() << "Resource failed or cancelled: " << resource->error.message;
                    }
                } else if (std::holds_alternative<RendererStopped>(event))
                    stopped = true;
            }
            PollValidation();
        }
        bool InspectValidationFilters()
        {
            bool valid = true;
            for (const bool storage : {true, false}) {
                const auto *name = storage ? "storage" : "retrieval";
                const auto  read = [&](D3D12_INFO_QUEUE_FILTER *filter, SIZE_T *size) {
                    return storage ? validationQueue->GetStorageFilter(filter, size) : validationQueue->GetRetrievalFilter(filter, size);
                };
                SIZE_T size = 0;
                if (FAILED(read(nullptr, &size)) || size < sizeof(D3D12_INFO_QUEUE_FILTER)) {
                    ADD_FAILURE() << "Could not query D3D12 " << name << " filter";
                    valid = false;
                    continue;
                }
                std::vector<std::byte> bytes(size);
                auto                  *filter = reinterpret_cast<D3D12_INFO_QUEUE_FILTER *>(bytes.data());
                if (FAILED(read(filter, &size))) {
                    ADD_FAILURE() << "Could not read D3D12 " << name << " filter";
                    valid = false;
                    continue;
                }
                std::cout << "[ TSAA VALIDATION ] DX12 " << name << " filter";
                const auto append = [&](const char *label, const auto *values, UINT count) {
                    std::cout << ' ' << label << "=[";
                    for (UINT item = 0; item < count; ++item)
                        std::cout << (item ? "," : "") << uint32_t(values[item]);
                    std::cout << ']';
                };
                append("allow_categories", filter->AllowList.pCategoryList, filter->AllowList.NumCategories);
                append("allow_severities", filter->AllowList.pSeverityList, filter->AllowList.NumSeverities);
                append("allow_ids", filter->AllowList.pIDList, filter->AllowList.NumIDs);
                append("deny_categories", filter->DenyList.pCategoryList, filter->DenyList.NumCategories);
                append("deny_severities", filter->DenyList.pSeverityList, filter->DenyList.NumSeverities);
                append("deny_ids", filter->DenyList.pIDList, filter->DenyList.NumIDs);
                std::cout << '\n';
                if (!PreservesValidationDiagnostics(*filter)) {
                    ADD_FAILURE() << "D3D12 " << name << " filter can hide a validation diagnostic";
                    valid = false;
                }
            }
            return valid;
        }
        void ReadInitialValidationMessages()
        {
            if (!InspectValidationFilters())
                ++validationCaptureFailures;
            const auto discardedBefore = validationQueue->GetNumMessagesDiscardedByMessageCountLimit();
            if (discardedBefore) {
                validationCaptureFailures += discardedBefore;
                ADD_FAILURE() << "D3D12 initialization validation messages were discarded before callback registration";
            }
            const auto count = validationQueue->GetNumStoredMessagesAllowedByRetrievalFilter();
            for (uint64_t index = 0; index < count; ++index) {
                SIZE_T size = 0;
                if (FAILED(validationQueue->GetMessage(index, nullptr, &size)) || size < sizeof(D3D12_MESSAGE)) {
                    ++validationCaptureFailures;
                    ADD_FAILURE() << "Could not query D3D12 validation message " << index;
                    continue;
                }
                std::vector<std::byte> bytes(size);
                auto                  *message = reinterpret_cast<D3D12_MESSAGE *>(bytes.data());
                if (FAILED(validationQueue->GetMessage(index, message, &size))) {
                    ++validationCaptureFailures;
                    ADD_FAILURE() << "Could not read D3D12 validation message " << index;
                    continue;
                }
                validationCapture.Record(message->Severity, message->ID, message->pDescription);
            }
            if (validationQueue->GetNumMessagesDiscardedByMessageCountLimit() != discardedBefore ||
                validationQueue->GetNumStoredMessagesAllowedByRetrievalFilter() != count) {
                ++validationCaptureFailures;
                ADD_FAILURE() << "D3D12 initialization validation queue changed before callback registration";
            }
        }
        void PollValidation()
        {
            if (!validationQueue)
                return;
            const auto errorsNow = validationCapture.errors.load(std::memory_order_relaxed);
            if (errorsNow > validationErrors)
                ADD_FAILURE() << "D3D12 validation reported " << errorsNow - validationErrors << " new errors or corruption messages";
            validationErrors   = errorsNow;
            validationWarnings = validationCapture.warnings.load(std::memory_order_relaxed);
            validationCapture.ReportSamples();
            validationDenied    = validationQueue->GetNumMessagesDeniedByStorageFilter();
            validationDiscarded = validationQueue->GetNumMessagesDiscardedByMessageCountLimit();
            const auto errors   = validationErrors + validationCaptureFailures;
            failures += errors - validationReportedFailures;
            validationReportedFailures = errors;
        }
        bool StopValidation()
        {
            if (validationCallbackRegistered) {
                // Unregister waits for outstanding callbacks; the captured state and native queue remain alive here.
                if (FAILED(validationQueue->UnregisterMessageCallback(validationCallbackCookie))) {
                    ++validationCaptureFailures;
                    ADD_FAILURE() << "Could not unregister the D3D12 validation callback";
                    PollValidation();
                    return false;
                }
                validationCallbackRegistered = false;
            }
            PollValidation();
            return true;
        }
        bool InitializeValidation()
        {
            auto *device = Instance::Get()->GetDevice();
            if (!info.enableValidation || !device || device->GetAPI() != renderer->GetInfo().backend)
                return false;
            // The provider owns this exact backend device; an InfoQueue proves the DX12 debug layer is active.
            if (device->GetAPI() == API::DX12) {
                auto *native = static_cast<D3D12Device *>(device)->GetNativeHandle();
                if (!native || FAILED(native->QueryInterface(IID_PPV_ARGS(validationQueue.GetAddressOf())))) {
                    ADD_FAILURE() << "D3D12 validation was requested but its native InfoQueue is unavailable";
                    return false;
                }
                validationProbe          = "d3d12_info_queue1_callback";
                validationScope          = "workload_and_renderer_shutdown";
                validationDeniedBaseline = validationQueue->GetNumMessagesDeniedByStorageFilter();
                std::cout << "[ TSAA VALIDATION ] DX12 storage_denied_baseline=" << validationDeniedBaseline << '\n';
                // No packet has been submitted: audit the idle initialization queue before the callback owns capture.
                ReadInitialValidationMessages();
                if (FAILED(validationQueue->RegisterMessageCallback(&D3D12ValidationCapture::Callback, D3D12_MESSAGE_CALLBACK_IGNORE_FILTERS,
                                                                    &validationCapture, &validationCallbackCookie))) {
                    ++validationCaptureFailures;
                    ADD_FAILURE() << "Could not register the D3D12 validation callback";
                } else
                    validationCallbackRegistered = true;
                PollValidation();
                validationActive = validationCallbackRegistered && validationErrors == 0 && validationCaptureFailures == 0;
            } else if (device->GetAPI() == API::VULKAN) {
                const auto &instance = static_cast<VulkanDevice *>(device)->GetVulkanInstance();
                validationActive     = instance.HasValidationLayer() && instance.HasDebugMessenger();
                validationProbe      = "vulkan_layer_and_process_log";
                validationScope      = "external_process_log";
                if (!validationActive)
                    ADD_FAILURE() << "Vulkan validation requires the enabled Khronos layer and an active production debug messenger";
            }
            return validationActive;
        }
        template <class Predicate>
        bool Wait(Predicate predicate, std::chrono::steady_clock::duration timeout = 60s)
        {
            const auto start    = std::chrono::steady_clock::now();
            const auto deadline = start + timeout;
            do {
                Pump();
                if (predicate())
                    return true;
                if (stopped)
                    return false;
                if (std::chrono::steady_clock::now() - start < 5ms)
                    std::this_thread::yield();
                else
                    std::this_thread::sleep_for(1ms);
            } while (std::chrono::steady_clock::now() < deadline);
            return false;
        }
        std::unique_ptr<FramePacket> Packet()
        {
            auto packet          = std::make_unique<FramePacket>();
            packet->sequence     = ++sequence;
            packet->timeSeconds  = double(sequence) / 60.0;
            packet->deltaSeconds = 1.f / 60.f;
            return packet;
        }
        bool Run(std::unique_ptr<FramePacket> packet, AcceptanceFrame &out)
        {
            const auto target       = packet->sequence;
            const auto failureCount = failures;
            bool       accepted     = false;
            if (!Wait([&] {
                    const auto result = renderer->TrySubmit(packet);
                    accepted          = result.status == PacketSubmitStatus::ACCEPTED;
                    if (result.status == PacketSubmitStatus::REJECTED)
                        ADD_FAILURE() << result.error.message;
                    return result.status != PacketSubmitStatus::BUSY;
                }) ||
                !accepted)
                return false;
            if (!Wait([&] { return frames[target].complete || failures != failureCount; }) || failures != failureCount)
                return false;
            out = std::move(frames.at(target));
            frames.erase(target);
            return true;
        }
        RenderResourceKey Key(uint32_t seed) const
        {
            return {Uuid::CreateWithSeed(seed), 1, 1, renderer->GetInfo().deviceEpoch};
        }
        RenderResourcePayload Material(uint32_t seed, Vector4 tint, bool lit = false, bool skinned = false)
        {
            const std::string prefix = skinned ? "#define SKINNED 1\n" : "#define SKINNED 0\n";
            auto opaque  = CompileHostRaster(renderer->GetInfo(), prefix + "#include <aurora/materials/" + (lit ? "Lit" : "Unlit") + ".slang>\n");
            auto motion  = CompileHostRaster(renderer->GetInfo(), prefix + "#include <aurora/materials/Motion.slang>\n");
            opaque.depth = {true, true, CompareOp::LESS_OR_EQUAL};
            motion.depth = {true, false, CompareOp::EQUAL};
            RenderResourcePayload result;
            result.resource                  = Key(seed);
            result.format                    = Name("acceptance-material");
            result.material                  = TestSceneMaterial(std::move(opaque), tint);
            auto &first                      = result.material->techniques.front();
            first.parameters.values[1].value = MakeShaderData(Vector4{lit ? .06f : .5f, lit ? 1.f : 0.f, 0, 0});
            motion.parameterAliases          = first.program.parameterAliases;
            auto previous                    = first;
            previous.tag                     = Name("motion");
            previous.program                 = std::move(motion);
            result.material->techniques.push_back(std::move(previous));
            if (skinned) {
                constexpr auto mask = uint16_t((1u << uint32_t(VertexSemantic::POSITION)) | (1u << uint32_t(VertexSemantic::JOINTS)) |
                                               (1u << uint32_t(VertexSemantic::WEIGHTS)));
                for (auto &technique : result.material->techniques)
                    technique.variants.push_back({technique.program, {}, true, mask});
            }
            return result;
        }
        RenderResourcePayload SkinMesh()
        {
            struct Vertex {
                float   position[3];
                uint8_t joints[4];
                float   weights[4];
            };
            const Vertex                  vertices[] = {{{-.8f, -.8f, 0}, {0, 0, 0, 0}, {1, 0, 0, 0}},
                                                        {{-.8f, .8f, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}},
                                                        {{.8f, -.8f, 0}, {0, 0, 0, 0}, {1, 0, 0, 0}},
                                                        {{.8f, .8f, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}}};
            const std::array<uint16_t, 6> indices{0, 1, 2, 2, 1, 3};
            RenderResourcePayload         result;
            result.resource = Key(9201);
            result.format   = Name("acceptance-skin-mesh");
            result.bytes.resize(sizeof(vertices) + sizeof(indices));
            std::memcpy(result.bytes.data(), vertices, sizeof(vertices));
            std::memcpy(result.bytes.data() + sizeof(vertices), indices.data(), sizeof(indices));
            result.metadata.bounds = AABB{{-1, -1, -.1f}, {1, 1, .1f}};
            result.mesh            = RenderMeshData{
                           {{0, sizeof(vertices), sizeof(Vertex)}},
                           {{0, 0, 0, Format::F_RGB32, "POSITION", 0}, {1, 0, 12, Format::U_RGBA8, "JOINTS", 0}, {2, 0, 16, Format::F_RGBA32, "WEIGHTS", 0}},
                           {{sizeof(vertices), sizeof(indices), IndexType::U16, {6}}}};
            return result;
        }
        std::shared_ptr<const RenderSkinningData> Pose(float offset) const
        {
            auto skin                = std::make_shared<RenderSkinningData>();
            skin->binding            = {Key(9201).product,          Uuid::CreateWithSeed(9210), Uuid::CreateWithSeed(9211), 1, 1, 1, 1,
                                        Uuid::CreateWithSeed(9212), Uuid::CreateWithSeed(9213), Uuid::CreateWithSeed(9214)};
            skin->worldEpoch         = Uuid::CreateWithSeed(9215);
            skin->instanceGeneration = Uuid::CreateWithSeed(9216);
            skin->poseRevision       = sequence + 1;
            skin->matrices           = {RenderIdentityMatrix(), RenderIdentityMatrix(), Transform(offset, 0, 0, 1, 1), RenderIdentityMatrix()};
            skin->bounds             = {{-1.4f, -1, -.1f}, {1.4f, 1, .1f}};
            return skin;
        }
        bool Initialize(std::span<const Extent2D> sizes, bool reference = false)
        {
            hdrReference = reference;
            auto packet  = Packet();
            packet->commands.push_back(CreateScene{acceptanceScene, {}});
            if (const auto error = RegisterScenePass(*packet, {63, 1}, files)) {
                ADD_FAILURE() << error->message;
                return false;
            }
            for (uint32_t i = 0; i < sizes.size(); ++i) {
                ViewDesc camera;
                camera.scene          = acceptanceScene;
                camera.output         = {i, 1};
                camera.cameraPosition = {0, 0, -1};
                cameras.push_back(camera);
                extents.push_back(sizes[i]);
                packet->commands.push_back(CreateViewport{{i, 1}, {ViewportKind::OFFSCREEN, sizes[i]}});
                packet->commands.push_back(CreateView{{i, 1}, camera});
            }
            if (hdrReference) {
                packet->commands.push_back(CreateViewport{referenceViewport, {ViewportKind::OFFSCREEN, {qualityWidth, qualityHeight}}});
                packet->featureCommands.push_back(
                    RegisterRenderFeature{{61, 1}, Name("test.tsaa.reference-output"), std::make_shared<ReferenceOutput>()});
                packet->featureCommands.push_back(RegisterSceneExtension{{62, 1}, {63, 1}, std::make_shared<HdrReference>()});
            }
            const auto object = [&](uint32_t index, uint32_t material, Matrix4 transform,
                                    uint32_t meshSeed = 1201, std::shared_ptr<const RenderSkinningData> skinning = nullptr) {
                RenderMeshDesc meshDesc;
                meshDesc.mesh     = {Key(meshSeed), 1};
                meshDesc.material = {Key(material), 1};
                packet->commands.push_back(CreateRenderEntity{{acceptanceScene, {index, 1}}, transform, {}, meshDesc, std::move(skinning)});
            };
            object(0, 9202, Transform(0, 0, .9f, 1.25f, 1.25f));
            for (uint32_t i = 0; i < 32; ++i)
                object(10 + i, 9203, Transform(-.94f + float(i) * .043f, .1f, .65f, .0038f, .85f, .23f));
            object(2, 9204, Transform(.55f, .45f, .6f, .45f, .55f));
            object(3, 9203, Transform(-.65f, -.5f, .35f, .18f, .13f, .35f));
            object(4, 9202, Transform(-.55f, .1f, .2f, .4f, 1.2f));
            object(5, 9205, Transform(.5f, -.55f, .4f, .18f, .3f), 9201, Pose(0));
            RenderLightDesc light;
            light.intensity = 2;
            light.range     = 10;
            packet->commands.push_back(
                CreateRenderEntity{{acceptanceScene, {6, 1}}, Transform(.6f, .4f, -.5f, 1, 1), {}, std::nullopt, nullptr, light});
            packet->commands.push_back(ResourceCpuReady{HostMesh(renderer->GetInfo())});
            packet->commands.push_back(ResourceCpuReady{SkinMesh()});
            packet->commands.push_back(ResourceCpuReady{Material(9202, {.025f, .025f, .025f, 1})});
            packet->commands.push_back(ResourceCpuReady{Material(9203, {3, 3, 3, 1})});
            packet->commands.push_back(ResourceCpuReady{Material(9204, {.8f, .7f, .6f, 1}, true)});
            packet->commands.push_back(ResourceCpuReady{Material(9205, {.1f, .8f, .2f, 1}, false, true)});
            Settings(*packet, false, false);
            AcceptanceFrame ignored;
            return Run(std::move(packet), ignored) && Wait([&] { return resident.size() == 6 || failures; }) && !failures;
        }
        void Settings(FramePacket &packet, bool temporal, bool readback, bool comparison = false, bool statistics = false)
        {
            for (uint32_t i = 0; i < cameras.size(); ++i) {
                SceneViewSettings settings;
                settings.hdr                = 1;
                settings.environmentEnabled = 0;
                settings.tsaa.mode          = temporal && (!comparison || i == 1) ? SceneTsaaMode::TSAA : SceneTsaaMode::NONE;
                settings.tsaa.statistics    = statistics && settings.tsaa.mode == SceneTsaaMode::TSAA;
                packet.extensions.push_back(SceneViewInput(Name("aurora.scene"), {i, 1}, settings));
                if (readback && (!hdrReference || i != 2))
                    packet.readbacks.push_back({i, 1});
            }
            if (hdrReference) {
                packet.extensions.push_back({Name("test.tsaa.reference-output"), {}, {referenceViewport}});
                packet.extensions.push_back({Name("test.tsaa.hdr-reference"), {}, {{2, 1}}});
                if (readback)
                    packet.readbacks.push_back(referenceViewport);
            }
        }
        void Animate(FramePacket &packet, uint32_t scenario, uint32_t frame, bool reset = false)
        {
            const float t = float(frame);
            for (uint32_t i = 0; i < cameras.size(); ++i) {
                auto &camera            = cameras[i];
                camera.view             = RenderIdentityMatrix();
                camera.view.v[12]       = scenario == 1 ? -t * .25f / qualityWidth : scenario == 5 && frame >= warmFrames ? -.38f : 0;
                camera.cameraPosition.x = -camera.view.v[12];
                if (reset || (scenario == 5 && frame == warmFrames))
                    ++camera.temporalReset;
                packet.commands.push_back(UpdateView{{i, 1}, camera, packet.sequence});
            }
            const Matrix4 rigidWorld =
                Transform(-.65f + (scenario == 2 ? t * 4.f / qualityWidth : 0), -.5f, .35f, .18f, .13f, .35f + (scenario == 2 ? t * .012f : 0));
            const Matrix4 occluderWorld = Transform(-.55f + (scenario == 4 ? t * 8.f / qualityWidth : 0), .1f, .2f, .4f, 1.2f);
            packet.commands.push_back(SetRenderTransform{{acceptanceScene, {3, 1}}, rigidWorld, packet.sequence});
            packet.commands.push_back(SetRenderTransform{{acceptanceScene, {4, 1}}, occluderWorld, packet.sequence});
            packet.commands.push_back(
                SetRenderSkinning{{acceptanceScene, {5, 1}}, Pose(scenario == 3 ? .3f * std::sin(t * .16f) : 0), packet.sequence});
        }
        std::string DeviceDescription() const
        {
            return Instance::Get()->GetDevice()->GetDeviceInfo();
        }
        bool Recreate(uint64_t transientBytes)
        {
            renderer->RequestShutdown();
            if (!Wait([&] { return stopped; }))
                return false;
            renderer.reset();
            frames.clear();
            stopped  = false;
            sequence = completedCount = lastCompletedSequence = failures = 0;
            info.transientPoolBytes                                      = transientBytes;
            auto created                                                 = provider->Create(info);
            if (!std::holds_alternative<std::unique_ptr<IRenderer>>(created))
                return false;
            renderer = std::move(std::get<std::unique_ptr<IRenderer>>(created));
            return bool(renderer);
        }
        void NativeClear(Extent2D extent, bool expectedSuccess)
        {
            DeviceFrameContextInitInfo contextInfo;
            contextInfo.deviceEpoch = renderer->GetInfo().deviceEpoch;
            contextInfo.inflightNum = 1;
            std::unique_ptr<DeviceFrameContext> context(Instance::Get()->GetDevice()->CreateFrameContext(contextInfo));
            ASSERT_TRUE(context);
            FrameGraphBuilder builder;
            Image::Descriptor descriptor;
            descriptor.format  = PixelFormat::RGBA8_UNORM;
            descriptor.extent  = {extent.width, extent.height, 1};
            descriptor.usage   = ImageUsageFlagBit::RENDER_TARGET;
            const auto created = builder.CreateTransient(descriptor);
            ASSERT_TRUE(std::holds_alternative<GraphImageHandle>(created));
            const auto      image = std::get<GraphImageHandle>(created);
            FrameRasterPass pass;
            pass.color = image;
            pass.clear = {1.f, 0.f, 0.f, 1.f};
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Raster(std::move(pass))));
            ASSERT_TRUE(std::holds_alternative<FrameOperationComplete>(builder.Export(image)));
            const auto frozen = builder.Freeze();
            ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const FrozenFrameGraph>>(frozen));
            const auto begin = context->TryBeginSlot();
            ASSERT_TRUE(std::holds_alternative<DeviceFrameLease>(begin));
            const auto lease    = std::get<DeviceFrameLease>(begin);
            auto       compiled = context->Compile(lease, std::get<std::shared_ptr<const FrozenFrameGraph>>(frozen));
            if (!expectedSuccess) {
                ASSERT_TRUE(std::holds_alternative<FrameError>(compiled));
                EXPECT_EQ(std::get<FrameError>(compiled).code, FrameErrorCode::OUT_OF_MEMORY);
                EXPECT_NE(std::get<FrameError>(compiled).message.find("pool budget"), std::string::npos);
                EXPECT_TRUE(std::holds_alternative<FrameOperationComplete>(context->DiscardUnsubmitted(lease)));
                return;
            }
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<BackendCompiledFrame>>(compiled));
            auto       plan       = std::move(std::get<std::unique_ptr<BackendCompiledFrame>>(compiled));
            const auto dispatched = context->Dispatch(plan);
            ASSERT_TRUE(std::holds_alternative<EncodingTicket>(dispatched));
            const auto         ticket = std::get<EncodingTicket>(dispatched);
            FrameCollectResult collected;
            ASSERT_TRUE(Wait([&] {
                collected = context->TryCollect(ticket);
                return !std::holds_alternative<FramePending>(collected);
            }));
            ASSERT_TRUE(std::holds_alternative<std::unique_ptr<RecordedFrame>>(collected));
            auto recorded = std::move(std::get<std::unique_ptr<RecordedFrame>>(collected));
            ASSERT_TRUE(std::holds_alternative<SubmissionAccepted>(context->Submit(recorded)));
            std::array<FrameCompletion, 1> completions;
            ASSERT_TRUE(Wait([&] { return context->PollCompleted(completions) == 1; }));
            EXPECT_EQ(completions.front().status, FrameCompletionStatus::COMPLETE);
        }
        bool InitializeMemoryAdapter()
        {
            auto *device = Instance::Get()->GetDevice();
            if (!device || device->GetAPI() != renderer->GetInfo().backend)
                return false;
            // The fixture owns the exclusive device created by the native renderer provider.
            if (device->GetAPI() == API::DX12) {
                const auto &native = *static_cast<D3D12Device *>(device);
                if (!native.GetNativeHandle() || !native.GetAdapter() || native.GetNativeHandle()->GetNodeCount() != 1)
                    return false;
                adapterLuid           = native.GetNativeHandle()->GetAdapterLuid();
                adapterNodeIndex      = 0;
                adapterIdentitySource = "ID3D12Device.GetAdapterLuid/native IDXGIAdapter";
                if (FAILED(native.GetAdapter()->QueryInterface(IID_PPV_ARGS(memoryAdapter.ReleaseAndGetAddressOf()))))
                    return false;
            } else if (device->GetAPI() == API::VULKAN) {
                const auto &native     = *static_cast<VulkanDevice *>(device);
                const auto  properties = native.GetVulkanInstance().GetInstanceFn().vkGetPhysicalDeviceProperties2;
                if (!properties || !native.GetGpuHandle())
                    return false;
                VkPhysicalDeviceIDProperties identifiers{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
                VkPhysicalDeviceProperties2  propertiesInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
                propertiesInfo.pNext = &identifiers;
                properties(native.GetGpuHandle(), &propertiesInfo);
                if (!identifiers.deviceLUIDValid || !std::has_single_bit(identifiers.deviceNodeMask))
                    return false;
                static_assert(sizeof(adapterLuid) == VK_LUID_SIZE);
                std::memcpy(&adapterLuid, identifiers.deviceLUID, sizeof(adapterLuid));
                adapterNodeIndex      = std::countr_zero(identifiers.deviceNodeMask);
                adapterIdentitySource = "VkPhysicalDeviceIDProperties.deviceLUID/EnumAdapterByLuid";
                Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
                if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(factory.GetAddressOf()))) ||
                    FAILED(factory->EnumAdapterByLuid(adapterLuid, IID_PPV_ARGS(memoryAdapter.ReleaseAndGetAddressOf()))))
                    return false;
            } else
                return false;
            DXGI_ADAPTER_DESC1 desc{};
            return memoryAdapter && SUCCEEDED(memoryAdapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                   desc.AdapterLuid.LowPart == adapterLuid.LowPart && desc.AdapterLuid.HighPart == adapterLuid.HighPart;
        }
        std::optional<ProcessMemory> ReadProcessMemory() const
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO local{}, nonlocal{};
            if (!memoryAdapter || FAILED(memoryAdapter->QueryVideoMemoryInfo(adapterNodeIndex, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) ||
                FAILED(memoryAdapter->QueryVideoMemoryInfo(adapterNodeIndex, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonlocal)))
                return std::nullopt;
            const auto privateBytes = PrivateBytes();
            return privateBytes ? std::optional(ProcessMemory{local.CurrentUsage, nonlocal.CurrentUsage, privateBytes}) : std::nullopt;
        }
        RendererInitInfo                         info;
        std::unique_ptr<IRendererProvider>       provider;
        std::unique_ptr<IRenderer>               renderer;
        ShaderCompilerSlang                      compiler;
        IShaderCompiler                         *previousCompiler   = nullptr;
        bool                                     compilerRegistered = false;
        std::shared_ptr<ShaderFileSystem>        files;
        std::filesystem::path                    root, directory;
        std::string                              backend;
        Microsoft::WRL::ComPtr<IDXGIAdapter3>    memoryAdapter;
        D3D12ValidationCapture                   validationCapture;
        Microsoft::WRL::ComPtr<ID3D12InfoQueue1> validationQueue;
        DWORD                                    validationCallbackCookie     = 0;
        bool                                     validationCallbackRegistered = false;
        uint64_t                                 validationErrors = 0, validationWarnings = 0, validationCaptureFailures = 0;
        uint64_t                                 validationDiscarded = 0, validationDenied = 0, validationReportedFailures = 0;
        uint64_t                                 validationDeniedBaseline = 0;
        bool                                     validationActive         = false;
        std::string                              validationProbe, validationScope;
        LUID                                     adapterLuid{};
        uint32_t                                 adapterNodeIndex = 0;
        std::string                              adapterIdentitySource;
        std::map<uint64_t, AcceptanceFrame>      frames;
        std::set<Uuid>                           resident;
        std::vector<ViewDesc>                    cameras;
        std::vector<Extent2D>                    extents;
        uint64_t                                 sequence = 0, completedCount = 0, lastCompletedSequence = 0, failures = 0;
        bool                                     stopped = false, hdrReference = false;
    };
    class TsaaAcceptanceDx12 : public TsaaAcceptance {};
} // namespace

TEST(TsaaAcceptanceValidation, FiltersMustPreserveEveryDiagnosticSeverity)
{
    D3D12_INFO_QUEUE_FILTER filter{};
    EXPECT_TRUE(PreservesValidationDiagnostics(filter));
    D3D12_MESSAGE_SEVERITY severity = D3D12_MESSAGE_SEVERITY_INFO;
    filter.DenyList.NumSeverities   = 1;
    filter.DenyList.pSeverityList   = &severity;
    for (const auto benign : {D3D12_MESSAGE_SEVERITY_INFO, D3D12_MESSAGE_SEVERITY_MESSAGE}) {
        severity = benign;
        EXPECT_TRUE(PreservesValidationDiagnostics(filter));
    }
    for (const auto diagnostic : {D3D12_MESSAGE_SEVERITY_CORRUPTION, D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_SEVERITY_WARNING}) {
        severity = diagnostic;
        EXPECT_FALSE(PreservesValidationDiagnostics(filter));
    }
    filter = {};
    D3D12_MESSAGE_SEVERITY allowed[]{D3D12_MESSAGE_SEVERITY_CORRUPTION, D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_SEVERITY_WARNING};
    filter.AllowList.NumSeverities = 3;
    filter.AllowList.pSeverityList = allowed;
    EXPECT_TRUE(PreservesValidationDiagnostics(filter));
    for (auto &diagnostic : allowed) {
        const auto original = diagnostic;
        diagnostic          = D3D12_MESSAGE_SEVERITY_INFO;
        EXPECT_FALSE(PreservesValidationDiagnostics(filter));
        diagnostic = original;
    }
    for (auto *list : {&filter.AllowList, &filter.DenyList}) {
        D3D12_MESSAGE_CATEGORY category = D3D12_MESSAGE_CATEGORY_EXECUTION;
        list->NumCategories             = 1;
        list->pCategoryList             = &category;
        EXPECT_FALSE(PreservesValidationDiagnostics(filter));
        list->NumCategories = 0;
        D3D12_MESSAGE_ID id = D3D12_MESSAGE_ID_UNKNOWN;
        list->NumIDs        = 1;
        list->pIDList       = &id;
        EXPECT_FALSE(PreservesValidationDiagnostics(filter));
        list->NumIDs = 0;
    }
}

TEST_P(TsaaAcceptanceDx12, ValidationCallbackSurvivesQueueOverflowAndFiltering)
{
    if (GetParam() != 2)
        GTEST_SKIP() << "D3D12 InfoQueue callback test";
    auto *device = Instance::Get()->GetDevice();
    ASSERT_TRUE(device && device->GetAPI() == API::DX12);
    auto *native = static_cast<D3D12Device *>(device)->GetNativeHandle();
    ASSERT_TRUE(native);
    D3D12ValidationCapture                   capture;
    Microsoft::WRL::ComPtr<ID3D12InfoQueue1> queue;
    ASSERT_TRUE(SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(queue.GetAddressOf()))));
    const auto originalLimit = queue->GetMessageCountLimit();
    ASSERT_TRUE(SUCCEEDED(queue->SetMessageCountLimit(4)));
    const auto discardedBefore = queue->GetNumMessagesDiscardedByMessageCountLimit();
    DWORD      cookie          = 0;
    ASSERT_TRUE(
        SUCCEEDED(queue->RegisterMessageCallback(&D3D12ValidationCapture::Callback, D3D12_MESSAGE_CALLBACK_IGNORE_FILTERS, &capture, &cookie)));
    std::atomic<uint32_t> injectionFailures{0};
    const auto            inject = [&] {
        for (uint32_t index = 0; index < 64; ++index)
            for (const auto severity : {D3D12_MESSAGE_SEVERITY_WARNING, D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_SEVERITY_CORRUPTION})
                if (FAILED(queue->AddApplicationMessage(severity, "TSAA validation callback self-test")))
                    injectionFailures.fetch_add(1, std::memory_order_relaxed);
    };
    std::array<std::thread, 4> producers;
    for (auto &producer : producers)
        producer = std::thread(inject);
    for (auto &producer : producers)
        producer.join();
    EXPECT_LE(queue->GetNumStoredMessages(), 4u);
    EXPECT_GT(queue->GetNumMessagesDiscardedByMessageCountLimit(), discardedBefore);

    D3D12_MESSAGE_SEVERITY  hidden[]{D3D12_MESSAGE_SEVERITY_WARNING, D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_SEVERITY_CORRUPTION};
    D3D12_INFO_QUEUE_FILTER filter{};
    filter.DenyList.NumSeverities = 3;
    filter.DenyList.pSeverityList = hidden;
    const auto filtered           = queue->PushStorageFilter(&filter);
    EXPECT_TRUE(SUCCEEDED(filtered));
    if (SUCCEEDED(filtered)) {
        inject();
        queue->PopStorageFilter();
    }
    // No fatal assertions are allowed while this local callback context remains registered.
    const auto unregistered = queue->UnregisterMessageCallback(cookie);
    if (FAILED(unregistered)) {
        renderer->RequestShutdown();
        EXPECT_TRUE(Wait([&] { return stopped; }, 60s));
        renderer.reset();
        queue.Reset();
    }
    ASSERT_TRUE(SUCCEEDED(unregistered));
    EXPECT_EQ(injectionFailures.load(), 0u);
    EXPECT_EQ(capture.errors.load(), 2u * 64u * (SUCCEEDED(filtered) ? 5u : 4u));
    EXPECT_EQ(capture.warnings.load(), 64u * (SUCCEEDED(filtered) ? 5u : 4u));
    const auto frozenWarnings = capture.warnings.load();
    EXPECT_TRUE(SUCCEEDED(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_WARNING, "TSAA callback already unregistered")));
    EXPECT_EQ(capture.warnings.load(), frozenWarnings);
    EXPECT_TRUE(SUCCEEDED(queue->SetMessageCountLimit(originalLimit)));
}

TEST_P(TsaaAcceptance, Quality)
{
    const char *fullQuality = std::getenv("SKY_TSAA_QUALITY");
    const bool  exportFull  = fullQuality && std::string_view(fullQuality) == "1";
    const std::array<Extent2D, 3> sizes{
        {{qualityWidth, qualityHeight}, {qualityWidth, qualityHeight}, {qualityWidth * referenceScale, qualityHeight * referenceScale}}};
    ASSERT_TRUE(Initialize(sizes, true));
    if (!exportFull) {
        // Default fast CI smoke: verifies GPU profiling intervals, 3-viewport readback, and statistics without writing 1,728 PPM files.
        constexpr uint32_t smokeWarm = 2, smokeMeasured = 2;
        for (const uint32_t scenario : {0u, 5u}) {
            for (uint32_t frame = 0; frame < smokeWarm + smokeMeasured; ++frame) {
                auto           packet    = Packet();
                const uint32_t animFrame = frame < smokeWarm ? frame : (warmFrames + frame - smokeWarm);
                Animate(*packet, scenario, animFrame, frame == 0);
                Settings(*packet, true, frame >= smokeWarm, true, frame >= smokeWarm);
                AcceptanceFrame result;
                ASSERT_TRUE(Run(std::move(packet), result));
                for (const auto *label : {"test.tsaa.reference.hdr-box", "test.tsaa.reference.tonemap"})
                    ASSERT_EQ(std::ranges::count_if(result.profile.intervals, [label](const auto &interval) { return interval.label == label; }), 1);
                if (frame < smokeWarm)
                    continue;
                ASSERT_EQ(result.images.size(), 3u);
                ASSERT_EQ(result.statistics.size(), 1u);
                EXPECT_EQ(result.statistics.front().view, (ViewId{1, 1}));
                if (scenario == 5 && frame == smokeWarm)
                    EXPECT_EQ(result.statistics.front().channelSums[1], 0u);
                for (uint32_t view : {0u, 1u, referenceViewport.index}) {
                    const auto found = std::ranges::find_if(result.images, [view](const auto &image) { return image.viewport == ViewportId{view, 1}; });
                    ASSERT_NE(found, result.images.end());
                    ASSERT_EQ(found->extent.width, qualityWidth);
                    ASSERT_EQ(found->extent.height, qualityHeight);
                }
            }
        }
        return;
    }
    ASSERT_TRUE(Directory("quality"));
    std::ofstream manifest(directory / "frames.csv"), statistics(directory / "statistics.csv");
    ASSERT_TRUE(manifest && statistics);
    manifest << "scenario,frame,sequence,none,tsaa,reference\n";
    StatisticsHeader(statistics);
    for (uint32_t scenario = 0; scenario < scenarios.size(); ++scenario) {
        std::error_code error;
        std::filesystem::create_directories(directory / scenarios[scenario], error);
        ASSERT_FALSE(error) << error.message();
        for (uint32_t frame = 0; frame < warmFrames + measuredFrames; ++frame) {
            auto packet = Packet();
            Animate(*packet, scenario, frame, frame == 0);
            Settings(*packet, true, frame >= warmFrames, true, frame >= warmFrames);
            AcceptanceFrame result;
            ASSERT_TRUE(Run(std::move(packet), result));
            for (const auto *label : {"test.tsaa.reference.hdr-box", "test.tsaa.reference.tonemap"})
                ASSERT_EQ(std::ranges::count_if(result.profile.intervals, [label](const auto &interval) { return interval.label == label; }), 1);
            if (frame < warmFrames)
                continue;
            ASSERT_EQ(result.images.size(), 3u);
            ASSERT_EQ(result.statistics.size(), 1u);
            EXPECT_EQ(result.statistics.front().view, (ViewId{1, 1}));
            ASSERT_TRUE(WriteStatistics(statistics, scenarios[scenario], frame - warmFrames, sequence, result.statistics));
            if (scenario == 5 && frame == warmFrames)
                EXPECT_EQ(result.statistics.front().channelSums[1], 0u);
            const std::string stem = std::string(scenarios[scenario]) + "/frame_" + std::to_string(frame - warmFrames);
            manifest << scenarios[scenario] << ',' << frame - warmFrames << ',' << sequence;
            for (uint32_t view : {0u, 1u, referenceViewport.index}) {
                const auto found = std::ranges::find_if(result.images, [view](const auto &image) { return image.viewport == ViewportId{view, 1}; });
                ASSERT_NE(found, result.images.end());
                const std::string path = stem + (view == 0 ? "_none.ppm" : view == 1 ? "_tsaa.ppm" : "_reference.ppm");
                ASSERT_EQ(found->extent.width, qualityWidth);
                ASSERT_EQ(found->extent.height, qualityHeight);
                ASSERT_TRUE(WritePpm(directory / path, *found));
                manifest << ',' << path;
            }
            manifest << '\n';
        }
    }
    EXPECT_TRUE(manifest && statistics);
    std::ofstream metadata(directory / "configuration.txt");
    metadata << "protocol=2\nbackend=" << backend << "\ndevice=" << DeviceDescription()
             << "\nresolution=320x180\nreference=1280x720 GPU None HDR, 4x4 linear-HDR box, production ToneMap.slang"
             << "\nreference_domain=linear_hdr_before_tonemap\nreference_scale=4\nreference_source_view=2\nreference_output_viewport=3"
             << "\nreference_output_has_scene_view=false\nreference_intermediate=RGBA32_SFLOAT\ntone_map=REINHARD\nexposure=0"
             << "\nreference_display_encoding=sRGB to RGBA8_UNORM\nwarm=16\nmeasured=32\nsharpen=0\n";
    EXPECT_TRUE(metadata);
}

TEST_P(TsaaAcceptance, Performance)
{
    if (!std::getenv("SKY_TSAA_PERFORMANCE") || std::string_view(std::getenv("SKY_TSAA_PERFORMANCE")) != "1")
        GTEST_SKIP() << "Set SKY_TSAA_PERFORMANCE=1 for the explicit native benchmark";
    ASSERT_TRUE(Directory("performance"));
    const std::array<Extent2D, 1> initial{{{1920, 1080}}};
    ASSERT_TRUE(Initialize(initial));
    ASSERT_TRUE(InitializeMemoryAdapter()) << "Native renderer LUID/node must identify its exact DXGI memory adapter";
    std::ofstream samples(directory / "samples.csv"), summary(directory / "summary.csv"), memory(directory / "memory.csv"),
        statistics(directory / "statistics.csv");
    ASSERT_TRUE(samples && summary && memory && statistics);
    samples << "width,height,mode,frame,pass,milliseconds,transient_pool_bytes,query_bytes\n";
    summary << "width,height,mode,pass,count,median_ms,p95_ms\n";
    memory << "width,height,mode,phase,sequence,local_current_bytes,nonlocal_current_bytes,private_bytes,history_bytes,history_slots,snapshot_bytes,"
              "history_bytes_high_water,history_slots_high_water,snapshot_bytes_high_water\n";
    StatisticsHeader(statistics);
    constexpr std::array<const char *, 4> modes{"none", "tsaa", "none_outline", "tsaa_outline"};
    for (const auto extent : {Extent2D{1920, 1080}, Extent2D{2560, 1440}, Extent2D{3840, 2160}})
        for (uint32_t mode = 0; mode < modes.size(); ++mode) {
            const bool temporal = mode % 2 == 1, outline = mode >= 2;
            const auto makePacket = [&](uint32_t frame, bool diagnostic, bool first = false) {
                auto packet = Packet();
                if (first)
                    packet->commands.push_back(ResizeViewport{{0, 1}, extent, packet->sequence});
                Animate(*packet, 2, frame % 32, first);
                Settings(*packet, temporal, false, false, diagnostic);
                if (outline) {
                    const RenderEntityRef selected{acceptanceScene, {3, 1}};
                    packet->extensions.push_back(SceneHighlightInput(Name("aurora.scene"), {0, 1}, std::span{&selected, 1}));
                }
                return packet;
            };
            const auto captureMemory = [&](const char *phase) {
                AcceptanceFrame probe;
                if (!Run(makePacket(0, true), probe) || probe.statistics.size() != (temporal ? 1u : 0u))
                    return false;
                const auto usage = ReadProcessMemory();
                if (!usage || !WriteStatistics(statistics, modes[mode], sequence, sequence, probe.statistics))
                    return false;
                memory << extent.width << ',' << extent.height << ',' << modes[mode] << ',' << phase << ',' << sequence << ',' << usage->local << ','
                       << usage->nonlocal << ',' << usage->privateBytes;
                for (const char *name :
                     {"historyBytes", "historySlots", "snapshotBytes", "historyBytesHighWater", "historySlotsHighWater", "snapshotBytesHighWater"}) {
                    memory << ',';
                    if (temporal) {
                        const auto value = Statistic(probe.statistics.front(), name);
                        if (!value)
                            return false;
                        memory << *value;
                    }
                }
                memory << '\n';
                return bool(memory);
            };
            for (uint32_t frame = 0; frame < 32; ++frame) {
                AcceptanceFrame warm;
                ASSERT_TRUE(Run(makePacket(frame, false, frame == 0), warm));
            }
            ASSERT_TRUE(captureMemory("before"));
            std::map<std::string, std::vector<double>> timings;
            for (uint32_t frame = 0; frame < 120; ++frame) {
                AcceptanceFrame result;
                ASSERT_TRUE(Run(makePacket(frame, false), result));
                ASSERT_TRUE(result.images.empty());
                ASSERT_TRUE(result.statistics.empty());
                ASSERT_TRUE(std::isfinite(result.profile.totalMilliseconds));
                ASSERT_GT(result.profile.totalMilliseconds, 0);
                const auto record = [&](const std::string &label, double milliseconds) {
                    timings[label].push_back(milliseconds);
                    samples << extent.width << ',' << extent.height << ',' << modes[mode] << ',' << frame << ',' << label << ',' << milliseconds
                            << ',' << result.profile.transientPoolBytes << ',' << result.profile.queryBytes << '\n';
                };
                record("total", result.profile.totalMilliseconds);
                std::map<std::string, double> sums;
                for (const auto &interval : result.profile.intervals) {
                    ASSERT_TRUE(std::isfinite(interval.milliseconds));
                    ASSERT_GE(interval.milliseconds, 0);
                    sums[interval.label] += interval.milliseconds;
                }
                for (const auto &[label, value] : sums) {
                    ASSERT_TRUE(std::isfinite(value));
                    record(label, value);
                }
                if (temporal)
                    for (const auto *label : {"scene.tsaa.motion", "scene.tsaa.resolve", "scene.tsaa.reactive.clear"})
                        EXPECT_TRUE(sums.contains(label)) << label;
                if (!temporal)
                    EXPECT_TRUE(std::none_of(sums.begin(), sums.end(), [](const auto &item) { return item.first.starts_with("scene.tsaa."); }));
                if (temporal && outline)
                    EXPECT_TRUE(sums.contains("scene.tsaa.overlay.depth"));
                if (outline) {
                    EXPECT_TRUE(sums.contains("scene.highlight.mask"));
                    EXPECT_TRUE(sums.contains("scene.highlight.outline"));
                }
            }
            ASSERT_TRUE(captureMemory("after"));
            for (const auto &[label, values] : timings)
                summary << extent.width << ',' << extent.height << ',' << modes[mode] << ',' << label << ',' << values.size() << ','
                        << Percentile(values, .5) << ',' << Percentile(values, .95) << '\n';
        }
    EXPECT_TRUE(samples && summary && memory && statistics);
    std::ofstream metadata(directory / "configuration.txt");
    metadata
        << "protocol=1\nbackend=" << backend << "\ndevice=" << DeviceDescription()
        << "\nwarm=32\nmeasured=120\nreadback=disabled in timed samples\nvalidation=disabled\nstatistics=before/after timed samples only\ninflight=2"
        << "\ntransient_pool_budget_bytes=" << info.transientPoolBytes << "\nadapter_luid_high=" << adapterLuid.HighPart
        << "\nadapter_luid_low=" << adapterLuid.LowPart << "\nadapter_node_index=" << adapterNodeIndex
        << "\nadapter_identity_source=" << adapterIdentitySource
        << "\nmemory_scope=DXGI current-process usage, including diagnostic caches; not TSAA exclusive or physical residency"
        << "\nlogical_high_water_scope=renderer_lifetime_including_reset_and_failed_candidates"
        << "\nnone_history_statistics=unavailable (inactive TSAA has no statistics pass)\n";
    EXPECT_TRUE(metadata);
}

TEST_P(TsaaAcceptance, LongStress)
{
    const char *durationText = std::getenv("SKY_TSAA_STRESS_SECONDS");
    if (!durationText)
        GTEST_SKIP() << "Set SKY_TSAA_STRESS_SECONDS; >=1800 seconds is required for long-stress acceptance";
    char      *end     = nullptr;
    const auto seconds = std::strtoul(durationText, &end, 10);
    ASSERT_TRUE(end && *end == 0 && seconds > 0 && seconds <= 86400);
    ASSERT_TRUE(Directory("stress"));
    ASSERT_TRUE(InitializeValidation());
    const std::array<Extent2D, 2> initial{{{320, 180}, {640, 360}}};
    ASSERT_TRUE(Initialize(initial));
    ASSERT_TRUE(InitializeMemoryAdapter());
    std::ofstream metadata(directory / "configuration.txt");
    metadata << "protocol=2\nbackend=" << backend << "\ndevice=" << DeviceDescription()
             << "\nvalidation=" << (validationActive ? "enabled" : "disabled") << "\nvalidation_probe=" << validationProbe
             << "\nvalidation_capture_scope=" << validationScope
             << "\nvalidation_error_policy=fail_on_error_or_corruption\nvalidation_lifecycle_audit=external_process_log"
             << "\nstatistics=every 128 completed frames\ninflight=2\nsubmission=wait for each GPU completion"
             << "\ntransient_pool_budget_bytes=" << info.transientPoolBytes << "\nadapter_luid_high=" << adapterLuid.HighPart
             << "\nadapter_luid_low=" << adapterLuid.LowPart << "\nadapter_node_index=" << adapterNodeIndex
             << "\nadapter_identity_source=" << adapterIdentitySource
             << "\nlogical_high_water_scope=renderer_lifetime_including_reset_and_failed_candidates"
             << "\nstop_policy=complete_128_frame_sample_cycle\n";
    ASSERT_TRUE(metadata);
    std::ofstream samples(directory / "samples.csv"), statistics(directory / "statistics.csv");
    ASSERT_TRUE(samples && statistics);
    StatisticsHeader(statistics);
    samples << "elapsed_seconds,frames,failures,private_bytes,local_current_bytes,nonlocal_current_bytes,transient_pool_bytes,query_bytes\n";
    const auto                             start = std::chrono::steady_clock::now();
    std::vector<std::pair<double, double>> memory;
    uint64_t                               frame = 0, peakTransient = 0, peakQuery = 0, peakLocal = 0, peakNonlocal = 0;
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(seconds) || frame % 128 != 0) {
        auto       packet = Packet();
        const auto phase  = uint32_t(frame % 96);
        if (frame % 8 == 0)
            for (uint32_t view = 0; view < 2; ++view) {
                const uint32_t scale = 1 + uint32_t((frame / 8 + view) % 3);
                packet->commands.push_back(ResizeViewport{{view, 1}, {320 * scale, 180 * scale}, packet->sequence});
            }
        Animate(*packet, uint32_t(frame / 96 % scenarios.size()), phase, frame % 96 == 0);
        Settings(*packet, frame % 12 >= 3, false, false, (frame + 1) % 128 == 0);
        AcceptanceFrame result;
        ASSERT_TRUE(Run(std::move(packet), result));
        ++frame;
        peakTransient = std::max(peakTransient, result.profile.transientPoolBytes);
        peakQuery     = std::max(peakQuery, result.profile.queryBytes);
        EXPECT_LE(result.profile.transientPoolBytes, 256ull * 1024 * 1024);
        EXPECT_LE(result.profile.queryBytes, 1024ull * 1024);
        if (frame % 128 == 0) {
            ASSERT_EQ(result.statistics.size(), 2u);
            ASSERT_TRUE(WriteStatistics(statistics, "stress", frame, sequence, result.statistics));
            for (const auto &entry : result.statistics)
                EXPECT_LE(Statistic(entry, "historySlotsHighWater").value_or(UINT64_MAX), 2u * (info.inflightFrames + 1u));
            statistics.flush();
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const auto   usage   = ReadProcessMemory();
            ASSERT_TRUE(usage);
            peakLocal    = std::max(peakLocal, usage->local);
            peakNonlocal = std::max(peakNonlocal, usage->nonlocal);
            memory.emplace_back(elapsed, double(usage->privateBytes));
            samples << elapsed << ',' << frame << ',' << failures << ',' << usage->privateBytes << ',' << usage->local << ',' << usage->nonlocal
                    << ',' << result.profile.transientPoolBytes << ',' << result.profile.queryBytes << '\n';
            samples.flush();
        }
    }
    const double        elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::vector<double> baseline, tail;
    for (const auto &[time, bytes] : memory) {
        if (time >= elapsed * .25 && time < elapsed * .5)
            baseline.push_back(bytes);
        if (time >= elapsed * .75)
            tail.push_back(bytes);
    }
    const double growth = Percentile(tail, .5) - Percentile(baseline, .5);
    if (seconds >= 1800) {
        EXPECT_FALSE(baseline.empty());
        EXPECT_FALSE(tail.empty());
        EXPECT_LE(growth, 64.0 * 1024 * 1024);
    }
    EXPECT_EQ(frame % 128, 0u);
    EXPECT_EQ(failures, 0u);
    renderer->RequestShutdown();
    ASSERT_TRUE(Wait([&] { return stopped; }, 60s));
    ASSERT_TRUE(StopValidation());
    EXPECT_EQ(failures, 0u);
    EXPECT_EQ(completedCount, sequence);
    EXPECT_TRUE(samples && statistics);
    std::ofstream summary(directory / "summary.json");
    summary << "{\"protocol\":2,\"requested_seconds\":" << seconds << ",\"elapsed_seconds\":" << elapsed << ",\"frames\":" << frame
            << ",\"overshoot_seconds\":" << std::max(0.0, elapsed - double(seconds)) << ",\"final_sample_frame\":" << frame
            << ",\"failures\":" << failures << ",\"long_stress_eligible\":" << (seconds >= 1800 ? "true" : "false")
            << ",\"private_median_growth_bytes\":" << growth << ",\"peak_transient_pool_bytes\":" << peakTransient
            << ",\"peak_query_bytes\":" << peakQuery << ",\"stopped\":" << (stopped ? "true" : "false")
            << ",\"sampled_peak_local_current_bytes\":" << peakLocal << ",\"sampled_peak_nonlocal_current_bytes\":" << peakNonlocal
            << ",\"completed_sequences\":" << completedCount << ",\"submitted_sequences\":" << sequence
            << ",\"validation_active\":" << (validationActive ? "true" : "false");
    if (validationQueue)
        summary << ",\"validation_errors\":" << validationErrors << ",\"validation_warnings\":" << validationWarnings
                << ",\"validation_capture_failures\":" << validationCaptureFailures
                << ",\"validation_filtered_messages_baseline\":" << validationDeniedBaseline
                << ",\"validation_filtered_messages\":" << validationDenied << ",\"validation_storage_discarded_messages\":" << validationDiscarded;
    summary << "}\n";
    EXPECT_TRUE(summary);
}

TEST_P(TsaaAcceptance, TransientBudgetConfigurationAndSessionRestart)
{
    for (const auto invalidBytes : {uint64_t{0}, DeviceInit::MAX_TRANSIENT_POOL_BYTES + 1, UINT64_MAX}) {
        auto invalid               = info;
        invalid.transientPoolBytes = invalidBytes;
        const auto created         = provider->Create(invalid);
        ASSERT_TRUE(std::holds_alternative<RendererError>(created));
        EXPECT_EQ(std::get<RendererError>(created).code, RendererErrorCode::INVALID_ARGUMENT);
    }
    const auto initialEpoch = renderer->GetInfo().deviceEpoch;
    ASSERT_TRUE(Recreate(255));
    EXPECT_GT(renderer->GetInfo().deviceEpoch, initialEpoch);
    NativeClear({8, 8}, false);
    NativeClear({4, 4}, true);
    ASSERT_TRUE(Recreate(256));
    NativeClear({8, 8}, true);
    ASSERT_TRUE(Recreate(DeviceInit::MAX_TRANSIENT_POOL_BYTES));
    NativeClear({8, 8}, true);
    ASSERT_EQ(RendererInitInfo{}.transientPoolBytes, 256ull * 1024 * 1024);
    ASSERT_TRUE(Recreate(RendererInitInfo{}.transientPoolBytes));
    NativeClear({8192, 8193}, false);
    NativeClear({8, 8}, true);
}

INSTANTIATE_TEST_SUITE_P(Windows, TsaaAcceptance, testing::Values(0u, 1u, 2u));
INSTANTIATE_TEST_SUITE_P(WindowsDx12, TsaaAcceptanceDx12, testing::Values(2u));
