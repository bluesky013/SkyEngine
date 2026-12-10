//
// Created on 2026/11/10.
//
#include <weather/render/EnvironmentRenderFeature.h>

#include "HostSceneFixture.h"
#include "SceneSkyProbePass.h"
#include "TsaaPass.h"
#include <algorithm>
#include <array>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Instance.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <core/file/FileSystem.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <framework/platform/PlatformBase.h>
#include <framework/window/NativeWindow.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#if WEATHER_TEST_PARTICLE
    #include <particle/render/ParticleRenderFeature.h>
    #include <particle/render/ParticleRenderPayload.h>
#endif

#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>

using namespace sky;
using namespace sky::aurora;
using namespace sky::weather;
using namespace std::chrono_literals;

namespace {
    class TsaaStableSkyProbe final : public ISceneRenderExtension {
    public:
        Name GetName() const override
        {
            return Name("test.tsaa.stable-sky");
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
            return payload.bytes.empty() ? std::nullopt
                                         : std::optional{RendererError{RendererErrorCode::INVALID_ARGUMENT, "Unexpected sky probe data"}};
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            if (shader)
                return FrameOperationComplete{};
            backend            = context.GetRendererInfo().backend;
            const auto program = CompileHostRaster(context.GetRendererInfo(), R"(
#include <aurora/pipeline/TsaaPass.slangh>
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
float4 FSMain(float4 position : SV_Position) : SV_Target {
    float2 clip = (position.xy * gTsaa.extentJitter.xy * 2 - 1) * float2(1, gTsaa.extentJitter.z);
    float4 farPoint = mul(gTsaa.inverseViewProjection, float4(clip, 1, 1));
    float3 direction = normalize(farPoint.xyz - gTsaa.cameraPosition.xyz * farPoint.w);
    return float4(0.5 + 0.4 * direction, 1);
})");
            if (!program.vertex || !program.fragment)
                return FrameError{FrameErrorCode::COMPILE_FAILED, "Stable sky probe compilation failed"};
            auto created = context.CreateShader(program);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            shader = std::get<ShaderPtr>(created);
            return FrameOperationComplete{};
        }
        FrameOperationResult Build(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &) override
        {
            const auto target = context.GetOutput(stage.view.view.output);
            if (!target || !shader)
                return FrameError{FrameErrorCode::INVALID_STATE, "Stable sky probe output unavailable"};
            auto flip = RenderIdentityMatrix();
            flip.v[5] = -1;
            aurora::shared::TsaaParams params{};
            params.inverseViewProjection = (target->logicalToClip * flip * stage.view.view.projection * stage.view.view.view).Inverse();
            params.cameraPosition        = {stage.view.view.cameraPosition.x, stage.view.view.cameraPosition.y, stage.view.view.cameraPosition.z, 1};
            params.extentJitter          = {1.f / stage.extent.width, 1.f / stage.extent.height, backend == API::VULKAN ? 1.f : -1.f, 0};
            PassResourceBindings bindings(aurora::shared::GetTsaaPassReflection());
            auto                 result = bindings.UniformData(aurora::shared::TsaaPassBindings::gTsaa, params);
            if (std::holds_alternative<FrameError>(result))
                return result;
            RasterDraw draw;
            draw.shader         = shader;
            draw.command        = {3, 1, 0, 0};
            draw.scissor.extent = stage.extent;
            const PassResourceBindings *groups[]{&bindings};
            result = PassResourceBindings::Apply(context, draw, groups);
            if (std::holds_alternative<FrameError>(result))
                return result;
            FrameRasterPass pass;
            pass.color        = stage.color;
            pass.load         = LoadOp::LOAD;
            pass.profileLabel = "test.tsaa.stable-sky";
            pass.draws.push_back(std::move(draw));
            return context.Fullscreen(std::move(pass));
        }

    private:
        API       backend = API::DEFAULT;
        ShaderPtr shader;
    };

    struct MediumLightingProbeInput {
        Vector4  positionScale{0, 0, 0, 1};
        uint32_t mode = 0;
        Vector4  opticalView{};
    };

    FrameExtensionPayload MediumLightingProbePayload(const MediumLightingProbeInput &input)
    {
        FrameExtensionPayload payload{Name("test.medium.lighting"), {}, {{0, 1}}, {}};
        payload.bytes.resize(sizeof(input));
        std::memcpy(payload.bytes.data(), &input, sizeof(input));
        return payload;
    }

    class MediumLightingProbe final : public ISceneRenderExtension {
    public:
        Name GetName() const override
        {
            return Name("test.medium.lighting");
        }
        uint32_t GetOrder() const override
        {
            return UINT32_MAX;
        }
        bool RequiresDepth() const override
        {
            return false;
        }
        std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
        {
            if (payload.bytes.size() != sizeof(MediumLightingProbeInput))
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid medium lighting test probe"};
            return {};
        }
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
        {
            if (shader)
                return FrameOperationComplete{};
            const auto program = CompileHostRaster(context.GetRendererInfo(), R"(
#include <aurora/pipeline/SceneSkyProbePass.slangh>
#define AURORA_MEDIUM_MULTIPLE_SCATTERING_TEXTURE gSkyMultipleScattering
#define AURORA_MEDIUM_CLOUD_SCATTERING_TEXTURE gSkyCloudScattering
#define AURORA_MEDIUM_TRANSMITTANCE_TEXTURE gSkyTransmittance
#define AURORA_MEDIUM_CLOUD_OPTICAL_TEXTURE gSkyCloudOpticalDepth
#include <aurora/MediumTransport.slang>
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0, 1);
}
float4 FSMain(float4 position : SV_Position) : SV_Target {
    MediumParameters medium = DecodeMediumParameters(gSkyProbe.medium);
    uint mode = (uint)gSkyProbe.display.z % 16;
    float3 value = 0;
    if (mode < 2)
        value = MediumAtmosphereIncidentRadiance(medium, gSkyProbe.camera.xyz);
    if (mode == 1) {
        MediumSample local = SampleMedium(medium, gSkyProbe.camera.xyz);
        value *= local.rayleigh + local.mie;
    }
    float3 up = normalize(gSkyProbe.camera.xyz + float3(0, medium.planetRadius, 0));
    float cosine = gSkyProbe.display.w;
    float3 ray = float3(sqrt(max(0.0, 1.0-cosine*cosine)), cosine, 0);
    if (mode == 2 && medium.cloudMultipleScattering > 0.5) {
        MediumSample local = SampleMedium(medium, gSkyProbe.camera.xyz);
        for (uint light = 0; light < 2; ++light) {
            float3 direction = light == 0 ? medium.sunDirection : medium.moonDirection;
            float3 beam = light == 0 ? medium.sunRadiance : medium.moonRadiance;
            value += local.cloud * medium.cloudAlbedo * medium.cloudColor *
                    MediumCloudMultipleSource(medium, gSkyProbe.display.xy,
                        MediumReadCloudScattering(0, cosine).a, MediumCloudRetention(), dot(up,direction)) * beam;
        }
    }
    if (mode == 3)
        value = MediumGroundSource(medium, gSkyProbe.camera.xyz, up, ray, gSkyProbe.display.y);
    if (mode == 4)
        value = MediumReadCloudScattering(gSkyProbe.display.x, cosine).rgb;
    if (mode == 5)
        value = MediumReadCloudScattering(gSkyProbe.display.x, cosine).aaa;
    if (mode == 6)
        value = MediumCloudRetention();
    if (mode == 7)
        value = float3(MediumCloudVerticalOpticalDepth(medium, gSkyProbe.camera.xyz, up, 0), 0);
    if (mode == 8) {
        float lightCosine = gSkyProbe.display.y;
        float phi = 2.0 * CLOUD_PI * floor(position.x / 3.0) / 64.0;
        float phaseCosine = lightCosine * cosine +
            sqrt(max(0.0, (1.0-lightCosine*lightCosine)*(1.0-cosine*cosine))) * cos(phi);
        value = CloudAzimuthalRedistribution(gSkyProbe.display.x, medium.cloudAlbedo * medium.cloudColor,
            medium.cloudAnisotropy, lightCosine, cosine, phaseCosine);
    }
    if (mode == 9 || mode == 10) {
        float distance = gSkyProbe.display.x > 0 ? gSkyProbe.display.x : MediumBackgroundDistance(medium, gSkyProbe.camera.xyz, ray);
        MediumTransport transport = IntegrateMedium(medium, gSkyProbe.camera.xyz, gSkyProbe.camera.xyz + ray * distance);
        value = mode == 9 ? transport.scattering : transport.transmittance;
    }
    if (mode == 11)
        value = MediumSurfaceTransmittance(medium, gSkyProbe.camera.xyz, medium.sunDirection);
    if (mode == 12) {
        uint width, height;
        uint lookupIndex = (uint)position.x / 3 % 4;
        float texelValue;
        if (lookupIndex == 0) {
            gSkyTransmittance.GetDimensions(width, height);
            texelValue = gSkyTransmittance.Load(int3(width / 2, height / 2, 0)).x;
        } else if (lookupIndex == 1) {
            gSkyMultipleScattering.GetDimensions(width, height);
            texelValue = gSkyMultipleScattering.Load(int3(width / 2, height / 2, 0)).x;
        } else if (lookupIndex == 2) {
            gSkyCloudOpticalDepth.GetDimensions(width, height);
            texelValue = gSkyCloudOpticalDepth.Load(int3(width / 2, height / 2, 0)).x;
        } else {
            gSkyCloudScattering.GetDimensions(width, height);
            texelValue = gSkyCloudScattering.Load(int3(width / 2, height / 2, 0)).x;
        }
        value = float3(width, height, texelValue);
    }
    if (mode == 13)
        value = gSkyProbe.camera.xyz;
    if (gSkyProbe.display.z >= 16) {
        uint bits = asuint(value[(uint)position.x % 3]);
        return float4(bits & 255, (bits >> 8) & 255, (bits >> 16) & 255, bits >> 24) / 255.0;
    }
    return float4(value * gSkyProbe.camera.w, 1);
})");
            if (!program.vertex || !program.fragment)
                return FrameError{FrameErrorCode::COMPILE_FAILED, "Atmosphere test probe shader failed"};
            auto created = context.CreateShader(program);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            shader = std::get<ShaderPtr>(created);
            return FrameOperationComplete{};
        }
        FrameOperationResult
        Build(FrameGraphBuildContext &context, const SceneRenderStageContext &stage, const FrameExtensionPayload &payload) override
        {
            if (!stage.medium || payload.bytes.size() != sizeof(MediumLightingProbeInput))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Medium lighting test probe requires a medium"};
            MediumLightingProbeInput input;
            std::memcpy(&input, payload.bytes.data(), sizeof(input));
            shared::SceneSkyProbeParams params{};
            params.camera    = input.positionScale;
            params.display.z = static_cast<float>(input.mode);
            params.display.x = input.opticalView.x;
            params.display.y = input.opticalView.y;
            params.display.w = input.opticalView.z;
            if (input.mode % 16 == 13)
                params.camera = {stage.medium->volume.cachedLighting ? 1.f : 0.f, float(stage.mediumQuality.resolutionDivisor),
                                 stage.mediumQuality.opticalDepthTolerance, 1.f};
            const auto packed = PackSceneMedium(*stage.medium);
            std::copy(packed.begin(), packed.end(), params.medium);
            PassResourceBindings bindings(shared::GetSceneSkyProbePassReflection());
            if (auto result = bindings.UniformData(shared::SceneSkyProbePassBindings::gSkyProbe, params); std::holds_alternative<FrameError>(result))
                return result;
            if (auto result = bindings.Image(shared::SceneSkyProbePassBindings::gSkyMultipleScattering, stage.mediumLighting.atmosphereIncident);
                std::holds_alternative<FrameError>(result))
                return result;
            for (const auto [slot, image] :
                 {std::pair{shared::SceneSkyProbePassBindings::gSkyTransmittance, stage.mediumLighting.transmittance},
                  std::pair{shared::SceneSkyProbePassBindings::gSkyCloudOpticalDepth, stage.mediumLighting.cloudOpticalDepth},
                  std::pair{shared::SceneSkyProbePassBindings::gSkyCloudScattering, stage.mediumLighting.cloudScattering}}) {
                if (auto result = bindings.Image(slot, image); std::holds_alternative<FrameError>(result))
                    return result;
            }
            RasterDraw draw;
            draw.shader              = shader;
            draw.command.vertexCount = 3;
            draw.scissor.extent      = stage.extent;
            const PassResourceBindings *groups[]{&bindings};
            if (auto result = PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<FrameError>(result))
                return result;
            FrameRasterPass pass;
            pass.color        = stage.color;
            pass.load         = LoadOp::LOAD;
            pass.profileLabel = "test.medium.lighting";
            pass.draws.push_back(std::move(draw));
            return context.Fullscreen(std::move(pass));
        }

    private:
        ShaderPtr shader;
    };

    double ExposedLinearFromReinhardByte(uint8_t value)
    {
        const double encoded = value / 255.0;
        const double display = encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
        return display / (1.0 - display);
    }

    Vector3 SkyProbeColor(uint32_t x, uint32_t y, Extent2D extent, float focal = 1)
    {
        const double dx    = (2.0 * (x + .5) / extent.width - 1) / focal;
        const double dy    = (1 - 2.0 * (y + .5) / extent.height) / focal;
        const double scale = .4 / std::sqrt(dx * dx + dy * dy + 1);
        return {float(.5 + dx * scale), float(.5 + dy * scale), float(.5 + scale)};
    }

    float DecodeProbeFloat(const uint8_t *bytes)
    {
        const uint32_t bits = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
        return std::bit_cast<float>(bits);
    }

    EnvironmentSettings CloudLightingProbeSettings()
    {
        EnvironmentSettings settings;
        auto               &physical = settings.values.physical;
        physical.steps               = 32;
        physical.lightSteps          = 16;
        physical.atmosphereDensity = physical.ambient = 0;
        physical.cloudThickness                       = 1000;
        physical.cloudExtinction                      = 0.002f;
        physical.cloudAlbedo                          = 0.99f;
        physical.cloudAnisotropy                      = 0.7f;
        settings.values.clouds.height                 = 1500;
        settings.values.clouds.coverage               = 1;
        settings.values.clouds.color                  = {1, 1, 1};
        settings.celestial.enabled                    = true;
        settings.celestial.unit                       = CelestialLightUnit::LUX;
        settings.celestial.latitude                   = 0;
        settings.celestial.sunColor = settings.celestial.moonColor = {1, 1, 1};
        settings.celestial.sunIntensity                            = 10000;
        settings.celestial.moonIntensity                           = 0;
        return settings;
    }

    constexpr std::array<std::string_view, 9> ProfileCases{
        "clear", "cloud-low", "fog", "rain", "ue-clear", "ue-cloud-single", "ue-cloud-multiple", "ue-cloud-ground18", "ue-cloud-ground40"};
    constexpr std::array<std::string_view, 5> ProfileScenarios{"steady", "wind", "camera", "cut", "invalidation"};

    struct ProfileOptions {
        uint32_t         frames       = 120;
        uint32_t         warmup       = 128;
        uint32_t         backend      = 3;
        uint32_t         reference    = 0;
        uint32_t         present      = 0;
        std::string_view selectedCase = "all";
        std::string_view scenario     = "steady";
    };

    testing::AssertionResult ReadProfileCount(const char *name, uint32_t minimum, uint32_t maximum, uint32_t &value)
    {
        const auto *environment = std::getenv(name);
        if (!environment || !*environment)
            return testing::AssertionSuccess();
        const std::string_view input(environment);
        uint64_t               candidate = 0;
        const auto             result    = std::from_chars(input.data(), input.data() + input.size(), candidate);
        if (result.ec != std::errc{} || result.ptr != input.data() + input.size() || candidate < minimum || candidate > maximum)
            return testing::AssertionFailure() << name << " must be an integer in [" << minimum << ", " << maximum << "]";
        value = static_cast<uint32_t>(candidate);
        return testing::AssertionSuccess();
    }

    testing::AssertionResult ReadProfileOptions(ProfileOptions &options)
    {
        auto candidate = options;
        for (const auto result : {ReadProfileCount("WEATHER_PROFILE_FRAMES", 1, 1000, candidate.frames),
                                  ReadProfileCount("WEATHER_PROFILE_WARMUP", 1, 4096, candidate.warmup),
                                  ReadProfileCount("WEATHER_PROFILE_BACKEND", 0, 2, candidate.backend),
                                  ReadProfileCount("WEATHER_PROFILE_REFERENCE", 0, 1, candidate.reference),
                                  ReadProfileCount("WEATHER_PROFILE_PRESENT", 0, 1, candidate.present)})
            if (!result)
                return result;
        if (const auto *selected = std::getenv("WEATHER_PROFILE_CASE"); selected && *selected) {
            candidate.selectedCase = selected;
            if (candidate.selectedCase != "all" && std::find(ProfileCases.begin(), ProfileCases.end(), candidate.selectedCase) == ProfileCases.end())
                return testing::AssertionFailure() << "Unsupported WEATHER_PROFILE_CASE";
        }
        if (const auto *selected = std::getenv("WEATHER_PROFILE_SCENARIO"); selected && *selected) {
            candidate.scenario = selected;
            if (candidate.scenario != "all" &&
                std::find(ProfileScenarios.begin(), ProfileScenarios.end(), candidate.scenario) == ProfileScenarios.end())
                return testing::AssertionFailure() << "Unsupported WEATHER_PROFILE_SCENARIO";
        }
        options = candidate;
        return testing::AssertionSuccess();
    }

    EnvironmentSettings PhysicalProfileSettings(std::string_view profile)
    {
        if (profile.starts_with("ue-")) {
            auto settings                              = CloudLightingProbeSettings();
            settings.values.physical.atmosphereDensity = 1;
            settings.values.physical.lightSteps        = 4;
            settings.values.clouds.coverage            = profile == "ue-clear" ? 0.f : 1.f;
            settings.celestial.latitude                = 35;
            settings.celestial.sunIntensity            = 120000;
            return settings;
        }
        EnvironmentSettings settings;
        settings.values.physical.steps      = 32;
        settings.values.physical.lightSteps = 4;
        settings.values.physical.ambient    = 0;
        settings.values.clouds.height       = 1500;
        settings.values.clouds.scale        = 3000;
        settings.values.clouds.coverage     = profile == "cloud-low" || profile == "rain" ? 0.6f : 0.f;
        settings.values.fog.extinction      = profile == "fog" || profile == "rain" ? 0.0005f : 0.f;
        settings.values.fog.scaleHeight     = 300;
        settings.celestial.enabled          = true;
        settings.celestial.unit             = CelestialLightUnit::LUX;
        settings.celestial.sunColor         = {1, 1, 1};
        settings.celestial.sunIntensity     = 120000;
        settings.celestial.moonIntensity    = 0.25f;
        return settings;
    }

    struct GpuSamples {
        std::map<std::string, std::vector<double>> passes;
        uint64_t                                   poolBytes  = 0;
        uint64_t                                   queryBytes = 0;
        size_t                                     count      = 0;

        void Append(const FrameGpuProfile &profile)
        {
            ++count;
            std::map<std::string, double> costs{{"total", profile.totalMilliseconds}};
            for (const auto &interval : profile.intervals)
                costs[interval.label] += interval.milliseconds;
            for (auto &[label, values] : passes)
                values.push_back(0);
            for (const auto &[label, duration] : costs) {
                auto &values = passes[label];
                values.resize(count, 0);
                values.back() = duration;
            }
            poolBytes  = std::max(poolBytes, profile.transientPoolBytes);
            queryBytes = std::max(queryBytes, profile.queryBytes);
        }
    };

    double Percentile(std::vector<double> values, double fraction)
    {
        std::sort(values.begin(), values.end());
        return values[static_cast<size_t>(std::ceil(values.size() * fraction)) - 1];
    }

    int64_t UnixMilliseconds()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    void PrintGpuSamples(
        uint32_t backend, std::string_view profile, uint32_t reference, std::string_view state, const GpuSamples &samples, std::string_view scenario)
    {
        for (const auto &[label, values] : samples.passes)
            std::cout << "WEATHER_PAIRED_GPU backend=" << backend << " profile=" << profile << " reference=" << reference << " state=" << state
                      << " scenario=" << scenario << " pass=" << label << " samples=" << values.size() << " p50_ms=" << Percentile(values, 0.5)
                      << " p95_ms=" << Percentile(values, 0.95) << " transient_pool_bytes=" << samples.poolBytes
                      << " query_payload_bytes=" << samples.queryBytes << std::endl;
    }

    void PrintProfileFrame(uint32_t               backend,
                           std::string_view       profile,
                           std::string_view       scenario,
                           std::string_view       phase,
                           uint32_t               pair,
                           bool                   enabled,
                           double                 sampleTime,
                           const Vector3         &camera,
                           const FrameGpuProfile &gpu)
    {
        std::cout << "WEATHER_GPU_FRAME backend=" << backend << " profile=" << profile << " scenario=" << scenario << " phase=" << phase
                  << " pair=" << pair << " state=" << (enabled ? "on" : "off") << " sample_time_s=" << sampleTime << " camera_x=" << camera.x
                  << " camera_y=" << camera.y << " camera_z=" << camera.z << " total_ms=" << gpu.totalMilliseconds;
        for (const char *label : {"scene.atmosphere.transmittance", "scene.atmosphere.multiple-scattering", "scene.cloud.scattering",
                                  "scene.sky.brdf", "scene.cloud.optical-depth", "scene.sky.radiance", "particle.sprites"}) {
            const auto count =
                std::count_if(gpu.intervals.begin(), gpu.intervals.end(), [&](const auto &interval) { return interval.label == label; });
            std::cout << ' ' << label << "_producers=" << count;
        }
        std::cout << std::endl;
    }
} // namespace

TEST(WeatherPrograms, PackagedReferenceAndRealtimeEntriesCompileForEveryTarget)
{
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    ShaderCompilerSlang compiler;
    for (const auto target : {ShaderTarget::SPIRV, ShaderTarget::MSL, ShaderTarget::DXIL}) {
        SCOPED_TRACE(static_cast<uint32_t>(target));
        for (const std::string_view entry : {"VSMain", "FSMain", "FSIntegrate", "FSResolve", "FSReactive"}) {
            SCOPED_TRACE(std::string(entry));
            ShaderCompileDesc desc{};
            desc.sourcePath = "weather/Environment.slang";
            ASSERT_TRUE(files.ReadFile(desc.sourcePath, desc.source));
            desc.entry      = entry;
            desc.stage      = entry == "VSMain" ? ShaderStageFlagBit::VS : ShaderStageFlagBit::FS;
            desc.target     = target;
            desc.fileSystem = &files;
            ShaderCompileResult result;
            ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
        }
    }
}

class WeatherShaderPrograms : public testing::TestWithParam<ShaderTarget> {};

TEST_P(WeatherShaderPrograms, PackagedEnvironmentCompiles)
{
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    ShaderCompilerSlang compiler;
    for (const char *entry : {"VSMain", "FSMain", "FSIntegrate", "FSResolve", "FSReactive"}) {
        SCOPED_TRACE(entry);
        ShaderCompileDesc desc;
        desc.sourcePath = "weather/Environment.slang";
        ASSERT_TRUE(files.ReadFile(desc.sourcePath, desc.source));
        desc.entry      = entry;
        desc.stage      = std::string_view(entry) == "VSMain" ? ShaderStageFlagBit::VS : ShaderStageFlagBit::FS;
        desc.target     = GetParam();
        desc.fileSystem = &files;
        ShaderCompileResult result;
        std::cout << "WEATHER_SHADER_COMPILE " << entry << std::endl;
        ASSERT_TRUE(compiler.Compile(desc, result)) << result.errorInfo;
    }
}
INSTANTIATE_TEST_SUITE_P(ShaderTargets, WeatherShaderPrograms, testing::Values(ShaderTarget::SPIRV, ShaderTarget::DXIL, ShaderTarget::MSL));

TEST(EnvironmentSceneRegistration, InvalidQualityPreservesExistingPacketCommands)
{
    FramePacket packet;
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{7, 1}, false});
    SceneEnvironmentQuality quality;
    quality.medium.resolutionDivisor = 0;
    const auto rejected              = RegisterScenePass(packet, {63, 1}, {}, {}, quality);
    ASSERT_TRUE(rejected);
    EXPECT_EQ(rejected->code, RendererErrorCode::INVALID_ARGUMENT);
    ASSERT_EQ(packet.featureCommands.size(), 1u);
    const auto *existing = std::get_if<SetRenderFeatureEnabled>(&packet.featureCommands.front());
    ASSERT_TRUE(existing);
    EXPECT_EQ(existing->id, (RenderFeatureId{7, 1}));
    EXPECT_FALSE(existing->enabled);
    quality.medium.resolutionDivisor = 2;
    ASSERT_FALSE(RegisterScenePass(packet, {63, 1}, {}, {}, quality));
    ASSERT_EQ(packet.featureCommands.size(), 2u);
    ASSERT_TRUE(std::holds_alternative<RegisterRenderFeature>(packet.featureCommands.back()));
    EXPECT_EQ(std::get<RegisterRenderFeature>(packet.featureCommands.back()).id, (RenderFeatureId{63, 1}));
}

class EnvironmentNativeTest : public testing::TestWithParam<uint32_t> {
protected:
    virtual bool EnableGpuProfiling() const
    {
        return false;
    }
    virtual bool EnableValidation() const
    {
        return true;
    }
    void SetUp() override
    {
        previous = ShaderCompilerFactory::Get().GetCompiler();
        ShaderCompilerFactory::Get().Register(&compiler);
        RendererInitInfo info;
        info.backend                 = GetParam() == 2 ? API::DX12 : API::VULKAN;
        info.vulkan.dynamicRendering = GetParam() != 1;
        info.enableValidation        = EnableValidation();
        info.gpuProfiling            = EnableGpuProfiling();
        info.prepareWorkers = info.encodeWorkers = 3;
        provider                                 = CreateRendererProvider();
        auto created                             = provider->Create(info);
        if (const auto *error = std::get_if<RendererError>(&created))
            FAIL() << error->message;
        renderer = std::move(std::get<std::unique_ptr<IRenderer>>(created));
    }
    template <class T>
    const T *Find() const
    {
        for (const auto &event : events)
            if (const auto *value = std::get_if<T>(&event))
                return value;
        return nullptr;
    }
    template <class P>
    bool Until(P predicate, std::chrono::seconds timeout = 15s)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        do {
            if (profileWindow) {
                Platform::Get()->PoolEvent(profileWindowClosed, EventPollMode::NON_BLOCKING);
                if (!stopping) {
                    const auto status = CheckProfileWindow();
                    if (!status) {
                        ADD_FAILURE() << status.message();
                        return false;
                    }
                }
            }
            std::array<RendererEvent, 16> batch;
            auto                          count = renderer->PollEvents(batch);
            for (size_t i = 0; i < count; ++i)
                events.push_back(std::move(batch[i]));
            if (predicate())
                return true;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }
    void TearDown() override
    {
        stopping = true;
        if (renderer) {
            renderer->RequestShutdown();
            EXPECT_TRUE(Until([&] { return Find<RendererStopped>(); }));
            renderer.reset();
        }
        provider.reset();
        Instance::Destroy();
        profileWindow.reset();
        if (profilePlatformInitialized)
            Platform::Get()->Shutdown();
        ShaderCompilerFactory::Get().Register(previous);
    }
    testing::AssertionResult OpenProfileWindow()
    {
        profilePlatformInitialized = true;
        if (!Platform::Get()->Init({}))
            return testing::AssertionFailure() << "Profile window platform initialization failed";
        profileWindow.reset(NativeWindow::Create({outputExtent.width, outputExtent.height, "WeatherProfile", "Sky weather GPU profile", nullptr}));
        if (!profileWindow)
            return testing::AssertionFailure() << "Profile window creation failed";
        profileWindow->SetCloseDeferred(true);
        const auto handle = static_cast<HWND>(profileWindow->GetNativeHandle());
        RECT       client{}, outer{};
        if (!GetClientRect(handle, &client) || !GetWindowRect(handle, &outer))
            return testing::AssertionFailure() << "Profile window size query failed: " << GetLastError();
        const auto width  = outer.right - outer.left + static_cast<LONG>(outputExtent.width) - (client.right - client.left);
        const auto height = outer.bottom - outer.top + static_cast<LONG>(outputExtent.height) - (client.bottom - client.top);
        if (!SetWindowPos(handle, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
            return testing::AssertionFailure() << "Profile window resize failed: " << GetLastError();
        Platform::Get()->PoolEvent(profileWindowClosed, EventPollMode::NON_BLOCKING);
        return CheckProfileWindow();
    }
    testing::AssertionResult CheckProfileWindow()
    {
        if (!profileWindow)
            return testing::AssertionSuccess();
        if (profileWindowClosed)
            return testing::AssertionFailure() << "Profile window closed by user; measurement cancelled";
        const auto handle = static_cast<HWND>(profileWindow->GetNativeHandle());
        RECT       client{};
        if (!GetClientRect(handle, &client))
            return testing::AssertionFailure() << "Profile window size query failed: " << GetLastError();
        profileWindowExtent = {static_cast<uint32_t>(client.right - client.left), static_cast<uint32_t>(client.bottom - client.top)};
        if (!IsWindowVisible(handle) || IsIconic(handle) || profileWindowExtent.width != outputExtent.width ||
            profileWindowExtent.height != outputExtent.height)
            return testing::AssertionFailure() << "Profile window must remain visible at " << outputExtent.width << 'x' << outputExtent.height
                                               << "; actual client=" << profileWindowExtent.width << 'x' << profileWindowExtent.height;
        return testing::AssertionSuccess();
    }
    void SetLandscapeCamera(float height)
    {
        constexpr float nearPlane = 0.1f, farPlane = 100000.f, focal = 1.7320508f;
        viewCamera.projection     = Matrix4{{focal * outputExtent.height / outputExtent.width, 0, 0, 0},
                                            {0, focal, 0, 0},
                                            {0, 0, farPlane / (farPlane - nearPlane), 1},
                                            {0, 0, -nearPlane * farPlane / (farPlane - nearPlane), 0}};
        viewCamera.view           = RenderIdentityMatrix();
        viewCamera.view.v[13]     = -height;
        viewCamera.cameraPosition = {0, height, 0};
    }
    void AddInfiniteGround(FramePacket &packet)
    {
        auto                   mesh    = HostMesh(renderer->GetInfo());
        const auto             inverse = (viewCamera.projection * viewCamera.view).Inverse();
        std::array<Vector3, 4> vertices;
        for (uint32_t i = 0; i < vertices.size(); ++i) {
            const auto point = inverse * Vector4{i >= 2 ? 1.f : -1.f, i % 2 ? 1.f : -1.f, 0.5f, 1.f};
            vertices[i]      = profileMovingGround ? Vector3{i >= 2 ? 1.f : -1.f, i % 2 ? 1.f : -1.f, 0.f}
                                                   : Vector3{point.x / point.w, point.y / point.w, point.z / point.w};
        }
        std::memcpy(mesh.bytes.data(), vertices.data(), sizeof(vertices));
        mesh.metadata.bounds = {vertices.front(), vertices.front()};
        for (const auto &point : vertices)
            mesh.metadata.bounds->Merge({point, point});
        if (profileMovingGround)
            mesh.metadata.bounds.reset();
        const std::string source = std::string("#define LIT_GROUND ") + (litGround ? "1\n" : "0\n") + "#define PRODUCTION_GROUND " +
                                   (productionGround ? "1\n" : "0\n") + "#define REFERENCE_CARDS " + (groundCards ? "1\n" : "0\n") +
                                   "#define REFERENCE_SPHERES " + (referenceSpheres ? "1\n" : "0\n") + "#define PROFILE_MOVING_GROUND " +
                                   (profileMovingGround ? "1\n" : "0\n") + R"(
#include <aurora/pipeline/OpaquePass.slangh>
#include <aurora/pipeline/MaterialBlock.slangh>
#if PRODUCTION_GROUND
#define VSMain ProductionVSMain
#define FSMain ProductionFSMain
#include <aurora/materials/Lit.slang>
#undef VSMain
#undef FSMain
#endif
#if LIT_GROUND
#include <aurora/pipeline/SceneLightingPass.slangh>
#endif
struct VertexOut { float4 position : SV_Position; float3 world : TEXCOORD0; };
VertexOut VSMain(float3 position : POSITION) {
    VertexOut result;
#if PROFILE_MOVING_GROUND
    // The profiling camera uses a symmetric perspective projection and an orthonormal view.
    float3 right = gOpaquePass.viewProjection[0].xyz;
    float3 up = gOpaquePass.viewProjection[1].xyz;
    float3 forward = gOpaquePass.viewProjection[3].xyz;
    result.position = float4(position.xy, 0.5, 1);
    result.world = gOpaquePass.cameraPosition.xyz + forward + right * (position.x / dot(right,right)) + up * (position.y / dot(up,up));
#else
    result.position = mul(gOpaquePass.viewProjection, float4(position, 1));
    result.world = position;
#endif
    return result;
}
struct FragmentOut { float4 color : SV_Target; float depth : SV_Depth; };
FragmentOut FSMain(VertexOut input) {
    float3 origin = gOpaquePass.cameraPosition.xyz;
    float3 ray = normalize(input.world - origin);
    float distance = ray.y < -0.000001 ? -origin.y / ray.y : 1e30;
    float3 normal = float3(0,1,0);
    int sphere = -1;
#if REFERENCE_SPHERES
    for (int i=0;i<6;++i) {
        float3 center = float3((float(i)-2.5)*10.0,4,45);
        float3 offset = origin-center;
        float b = dot(offset,ray), c = dot(offset,offset)-16.0;
        float discriminant = b*b-c;
        if (discriminant < 0) continue;
        float nearHit = -b-sqrt(discriminant);
        if (nearHit>0 && nearHit<distance) {
            distance=nearHit;
            normal=normalize(origin+ray*distance-center);
            sphere=i;
        }
    }
#endif
    if (distance <= 0.0 || distance >= 1e29) discard;
    float3 point = origin + ray * distance;
    float4 clip = mul(gOpaquePass.viewProjection, float4(point, 1));
    float depth = clip.z / clip.w;
    if (depth < 0.0 || depth >= 1.0) discard;
    float2 cell = point.xz * gMaterial.surface.x;
    float2 footprint = max(fwidth(cell), 0.00001);
    float2 a = cell - 0.5 * footprint, b = cell + 0.5 * footprint;
    float2 integralA = floor(a * 0.5) + saturate(frac(a * 0.5) * 2.0 - 1.0);
    float2 integralB = floor(b * 0.5) + saturate(frac(b * 0.5) * 2.0 - 1.0);
    float2 odd = saturate((integralB - integralA) / footprint);
    float checker = odd.x + odd.y - 2.0 * odd.x * odd.y;
    float3 albedo = gMaterial.tint.xyz * (gMaterial.surface.x > 0.0 ? lerp(1.0, 0.55, checker) : 1.0);
#if REFERENCE_CARDS
#if REFERENCE_SPHERES
    if (point.z > 20.0 && point.z < 30.0 && abs(point.x) < 12.0)
        albedo = point.x < -4.0 ? 0.02 : point.x < 4.0 ? 0.18 : 0.9;
#else
    if (point.z > 200.0 && point.z < 300.0 && abs(point.x) < 120.0)
        albedo = point.x < -40.0 ? 0.02 : point.x < 40.0 ? 0.18 : 0.9;
#endif
#endif
    float roughness = 1.0, metallic = 0.0;
#if REFERENCE_SPHERES
    if (sphere>=0) {
        metallic=sphere>=3 ? 1.0 : 0.0;
        roughness=(sphere%3)==0 ? 0.08 : (sphere%3)==1 ? 0.35 : 0.8;
        albedo=metallic>0 ? float3(0.91,0.65,0.25) : float3(0.18,0.18,0.18);
    }
#endif
    float3 lighting = 1.0;
#if LIT_GROUND
    lighting = gMaterial.surface.yzw;
    for (uint i = 0; i < (uint)gSceneLighting.lightCount.x; ++i) {
        if (gSceneLighting.directions[i].w == 1.0)
            lighting += gSceneLighting.colors[i].rgb * gSceneLighting.colors[i].w
                * saturate(-gSceneLighting.directions[i].y) / 3.14159265;
    }
#endif
    FragmentOut result;
    result.color = float4(albedo * lighting, 1);
#if PRODUCTION_GROUND
    result.color = ShadeLitSurface(point, normal, float4(albedo,1), roughness, metallic);
#endif
    result.depth = depth;
    return result;
})";
        auto program = CompileHostRaster(renderer->GetInfo(), source);
        ASSERT_TRUE(program.vertex && program.fragment);
        program.depth = {true, true, CompareOp::LESS_OR_EQUAL};
        RenderResourcePayload material;
        material.resource = {Uuid::CreateWithSeed(1302), 1, 1, renderer->GetInfo().deviceEpoch};
        material.format   = Name("runtime-material");
        material.material = TestSceneMaterial(std::move(program), groundTint);
        groundParameters  = {groundGrid ? 0.02f : 0.f, groundSkyRadiance.x, groundSkyRadiance.y, groundSkyRadiance.z};
        material.material->techniques.front().parameters.values[1].value = MakeShaderData(groundParameters);
        RenderEntityDesc entity;
        entity.mesh     = {mesh.resource, 1};
        entity.material = {material.resource, 1};
        entity.world    = RenderIdentityMatrix();
        packet.commands.push_back(CreateRenderEntity{{{0, 1}, {1, 1}}, entity});
        packet.commands.push_back(ResourceCpuReady{std::move(mesh)});
        groundEntity   = entity;
        groundMaterial = material;
        packet.commands.push_back(ResourceCpuReady{std::move(material)});
    }
    void UpdateGroundLighting(FramePacket &packet, const EnvironmentSettings &settings, bool create)
    {
        const auto evaluated = EvaluateCelestial(settings.celestial, nullptr);
        ASSERT_TRUE(std::holds_alternative<CelestialFrame>(evaluated));
        const auto &celestial = std::get<CelestialFrame>(evaluated);
        for (uint32_t i = 0; i < 2; ++i) {
            RenderEntityDesc light;
            light.properties.light.kind      = RenderLightKind::DIRECTIONAL;
            light.properties.light.direction = -(i ? celestial.moonDirection : celestial.sunDirection);
            light.properties.light.color     = i ? celestial.moonRadiance : celestial.sunRadiance;
            light.properties.light.intensity = 1.f;
            if (celestial.unit == CelestialLightUnit::LUX) {
                light.properties.light.unit      = RenderLightUnit::PHOTOMETRIC;
                const auto &beam                 = light.properties.light.color;
                light.properties.light.intensity = 0.2126f * beam.x + 0.7152f * beam.y + 0.0722f * beam.z;
                light.properties.light.color     = light.properties.light.intensity > 0.f ? beam / light.properties.light.intensity : Vector3{};
            } else if (productionGround)
                light.properties.light.color *= 0.318309886f;
            const RenderEntityRef id{{0, 1}, {2 + i, 1}};
            if (create)
                packet.commands.push_back(CreateRenderEntity{id, light});
            else
                packet.commands.push_back(UpdateRenderEntity{id, light, packet.sequence});
        }
        const Vector4 parameters{groundGrid ? 0.02f : 0.f, groundSkyRadiance.x, groundSkyRadiance.y, groundSkyRadiance.z};
        if (!create && (parameters.x != groundParameters.x || parameters.y != groundParameters.y || parameters.z != groundParameters.z ||
                        parameters.w != groundParameters.w)) {
            packet.releasedResources.push_back(groundMaterial.resource);
            groundMaterial.resource.revision                                       = packet.sequence;
            groundParameters                                                       = parameters;
            groundMaterial.material->techniques.front().parameters.values[1].value = MakeShaderData(parameters);
            groundEntity.material                                                  = {groundMaterial.resource, packet.sequence};
            packet.commands.push_back(UpdateRenderEntity{{{0, 1}, {1, 1}}, groundEntity, packet.sequence});
            packet.commands.push_back(ResourceCpuReady{groundMaterial});
        }
    }
    void Render(EnvironmentSettings settings, bool geometry, int particleBlend = -1)
    {
        ASSERT_FALSE(profileWindow && secondOutput);
        auto packet      = std::make_unique<FramePacket>();
        packet->sequence = 1;
        ViewDesc camera  = viewCamera;
        camera.scene     = {0, 1};
        camera.output    = {0, 1};
        ViewportDesc viewport;
        viewport.extent = outputExtent;
        viewport.format = outputFormat;
        renderedExtent  = outputExtent;
        if (profileWindow) {
            viewport.kind         = ViewportKind::NATIVE_WINDOW;
            viewport.nativeWindow = reinterpret_cast<uintptr_t>(profileWindow->GetNativeHandle());
        }
        packet->commands = {CreateScene{{0, 1}, {}}, CreateViewport{{0, 1}, viewport}, CreateView{{0, 1}, camera}};
        ASSERT_FALSE(RegisterScenePass(*packet, {63, 1}, TestShaderSources(), {}, quality));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), {0, 1},
                                                    {hdr ? 1u : 0u,
                                                     exposure,
                                                     environmentIntensity,
                                                     exposureMode,
                                                     referenceMedium,
                                                     lensTransmittance,
                                                     toneMap,
                                                     atmosphereMultipleScattering,
                                                     cloudMultipleScattering,
                                                     groundAlbedo,
                                                     environmentEnabled,
                                                     {},
                                                     tsaa}));
        NativeFileSystem bundle{FilePath(WEATHER_TEST_BUNDLE)};
        const auto       loaded = LoadShaderResources(bundle, renderer->GetInfo().backend, ShaderResourceMode::DEVELOPMENT);
        if (const auto *error = std::get_if<std::string>(&loaded))
            FAIL() << *error;
        const auto resources = std::get<ShaderResources>(loaded);
        auto       feature   = std::make_shared<EnvironmentRenderFeature>(resources);
        packet->featureCommands.push_back(RegisterSceneExtension{{10, 1}, {63, 1}, feature});
        if (stableSkyProbe) {
            packet->featureCommands.push_back(RegisterSceneExtension{{12, 1}, {63, 1}, std::make_shared<TsaaStableSkyProbe>()});
            FrameExtensionPayload sky{Name("test.tsaa.stable-sky"), {}, {{0, 1}}, {}};
            if (secondOutput && sharedOutputWeather)
                sky.outputs.push_back({1, 1});
            packet->extensions.push_back(std::move(sky));
        }
        if (mediumLightingProbe) {
            packet->featureCommands.push_back(RegisterSceneExtension{{11, 1}, {63, 1}, std::make_shared<MediumLightingProbe>()});
            packet->extensions.push_back(MediumLightingProbePayload(*mediumLightingProbe));
        }
        if (weatherEnabled) {
            auto encoded = frozen ? EncodeEnvironment(*frozen, {0, 1}) : EncodeEnvironment(settings, {0, 1}, 0);
            if (frozen)
                frozen->values.fog.extinction = 0.f;
            ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
            packet->extensions.push_back(std::move(std::get<FrameExtensionPayload>(encoded)));
        }
        if (!profileWindow)
            packet->readbacks.push_back({0, 1});
        if (infiniteGround)
            ASSERT_NO_FATAL_FAILURE(AddInfiniteGround(*packet));
        if (infiniteGround && litGround)
            ASSERT_NO_FATAL_FAILURE(UpdateGroundLighting(*packet, settings, true));
        if (secondOutput) {
            camera.output = {1, 1};
            packet->commands.push_back(CreateViewport{{1, 1}, viewport});
            packet->commands.push_back(CreateView{{1, 1}, camera});
            packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), {1, 1},
                                                        {hdr ? 1u : 0u,
                                                         exposure,
                                                         environmentIntensity,
                                                         exposureMode,
                                                         referenceMedium,
                                                         lensTransmittance,
                                                         toneMap,
                                                         atmosphereMultipleScattering,
                                                         cloudMultipleScattering,
                                                         groundAlbedo,
                                                         environmentEnabled,
                                                         {},
                                                         secondOutputTsaa.value_or(tsaa)}));
            EnvironmentSettings other = sharedOutputWeather ? settings : EnvironmentSettings{};
            if (!sharedOutputWeather)
                other.values.sky.horizon = other.values.sky.zenith = other.values.sky.ground = {0, 0, 1};
            if (weatherEnabled) {
                auto otherPayload = EncodeEnvironment(other, {1, 1}, 0);
                packet->extensions.push_back(std::move(std::get<FrameExtensionPayload>(otherPayload)));
            }
            packet->readbacks.push_back({1, 1});
        }
        if (geometry) {
            auto mesh = HostMesh(renderer->GetInfo()), material = HostMaterial(renderer->GetInfo());
            material.material->techniques.front().parameters.values.front().value = MakeShaderData(geometryColor);
            material.material->techniques.front().program.depth                   = {true, true, CompareOp::LESS_OR_EQUAL};
            RenderEntityDesc entity;
            entity.mesh        = {mesh.resource, 1};
            entity.material    = {material.resource, 1};
            entity.world       = RenderIdentityMatrix();
            entity.world.v[14] = thinGeometry ? 0.9f : 0.5f;
            packet->commands.push_back(CreateRenderEntity{{{0, 1}, {0, 1}}, entity});
            if (thinGeometry) {
                entity.world.v[0]  = 1.f / (0.8f * outputExtent.width);
                entity.world.v[12] = 2.f * 31.5f / outputExtent.width - 1.f;
                entity.world.v[14] = thinForegroundDepth;
                packet->commands.push_back(CreateRenderEntity{{{0, 1}, {1, 1}}, entity});
            }
            packet->commands.push_back(ResourceCpuReady{std::move(mesh)});
            packet->commands.push_back(ResourceCpuReady{std::move(material)});
        }
#if WEATHER_TEST_PARTICLE
        if (particleBlend >= 0) {
            auto sprite = std::make_shared<particle::ParticleRenderFeature>(resources);
            packet->featureCommands.push_back(RegisterSceneExtension{{9, 1}, {63, 1}, sprite});
            RenderResourcePayload white;
            white.resource       = {Uuid::Create(), 1, 3, renderer->GetInfo().deviceEpoch};
            white.format         = Name("material-image");
            white.metadata.image = {1, 1, 1, 1, RenderImageFormat::RGBA8_UNORM};
            white.bytes          = {255, 255, 255, 255};
            if (precipitationAtlas) {
                white.metadata.image = {16, 8, 1, 1, RenderImageFormat::RGBA8_UNORM};
                white.bytes.resize(16 * 8 * 4);
                for (uint32_t y = 0; y < 8; ++y)
                    for (uint32_t x = 0; x < 16; ++x) {
                        const int    dx = int(x % 8) * 2 - 7, dy = int(y) * 2 - 7;
                        const bool   covered = x < 8 ? x == 3 || x == 4 : dx * dx + dy * dy <= 40;
                        const size_t offset  = (y * 16 + x) * 4;
                        white.bytes[offset] = white.bytes[offset + 1] = white.bytes[offset + 2] = 255;
                        white.bytes[offset + 3]                                                 = covered ? 255 : 0;
                    }
            }
            particle::ParticleRenderTexture texture{{}, white.resource};
            particle::ParticleRenderFrame   frame;
            frame.world       = Uuid::Create();
            frame.revision    = 1;
            auto &emitter     = frame.emitters.emplace_back();
            emitter.blend     = particleBlend == 0   ? particle::ParticleBlendMode::ALPHA
                                : particleBlend == 1 ? particle::ParticleBlendMode::PREMULTIPLIED
                                                     : particle::ParticleBlendMode::ADDITIVE;
            auto &instance    = emitter.instances.emplace_back();
            instance.position = {0, 0, 0.25f};
            instance.size     = 0.5f;
            instance.color    = {particleBlend == 1 ? 0.5f : 1.f, 0, 0, 0.5f};
            if (profileParticles) {
                emitter.instances.clear();
                for (uint32_t i = 0; i < 1024; ++i) {
                    auto &drop    = emitter.instances.emplace_back();
                    drop.position = viewCamera.cameraPosition + Vector3{float(i % 32) - 15.5f, float(i / 32) - 15.5f, 40.f};
                    drop.size     = 0.15f;
                    drop.color    = {0.7f, 0.8f, 1.f, 0.4f};
                }
            }
            profileParticleFrame   = frame;
            profileParticleTexture = texture;
            auto payload           = particle::EncodeParticleRenderFrame(frame, {0, 1}, std::span{&texture, 1});
            ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(payload));
            particlePayload = std::get<FrameExtensionPayload>(payload);
            packet->extensions.push_back(std::move(std::get<FrameExtensionPayload>(payload)));
            if (secondOutput && sharedOutputWeather) {
                auto reference    = *particlePayload;
                reference.outputs = {{1, 1}};
                packet->extensions.push_back(std::move(reference));
            }
            packet->commands.push_back(ResourceCpuReady{std::move(white)});
        }
#endif
        auto submit = renderer->TrySubmit(packet);
        ASSERT_EQ(submit.status, PacketSubmitStatus::ACCEPTED) << submit.error.message;
        // Cold physical scenes compile the complete weather/LUT program set; warm frames retain the default wait.
        ASSERT_TRUE(Until(
            [&] {
                return (Find<FrameCompleted>() && (profileWindow || Pixels({0, 1})) && (!secondOutput || Pixels({1, 1}))) || Find<RendererFailure>();
            },
            180s));
        if (const auto *failure = Find<RendererFailure>())
            FAIL() << failure->error.message;
        if (!profileWindow)
            ASSERT_NE(Find<ViewportReadback>(), nullptr);
    }
    const ViewportReadback *Pixels(ViewportId id) const
    {
        for (const auto &event : events)
            if (const auto *read = std::get_if<ViewportReadback>(&event); read && read->viewport == id)
                return read;
        return nullptr;
    }
    void Pixel(uint32_t x, uint32_t y, std::array<int, 3> rgb, ViewportId id = {0, 1})
    {
        const auto *read = Pixels(id);
        ASSERT_TRUE(read);
        for (uint32_t i = 0; i < 3; ++i)
            EXPECT_NEAR(read->bytes[(y * read->extent.width + x) * 4 + i], rgb[i], 3);
    }
    void ExpectPixelsNear(const std::vector<uint8_t> &reference, uint32_t tolerance)
    {
        const auto *read = Pixels({0, 1});
        ASSERT_TRUE(read);
        ASSERT_EQ(read->bytes.size(), reference.size());
        uint32_t maximum = 0;
        size_t   worst   = 0;
        for (size_t i = 0; i < reference.size(); ++i) {
            if (i % 4 == 3)
                continue;
            const auto difference = static_cast<uint32_t>(std::abs(int(read->bytes[i]) - int(reference[i])));
            if (difference > maximum) {
                maximum = difference;
                worst   = i;
            }
        }
        EXPECT_LE(maximum, tolerance) << "pixel=" << worst / 4 << " channel=" << worst % 4;
    }
    void RenderNext(const EnvironmentSettings &settings,
                    bool                       readback,
                    double                    &milliseconds,
                    double                     sampleTime   = 0.0,
                    float                      deltaSeconds = 0.f,
                    std::chrono::seconds       timeout      = 15s)
    {
        ASSERT_FALSE(profileWindow && readback);
        events.clear();
        auto       packet                 = std::make_unique<FramePacket>();
        const auto sequence               = nextSequence++;
        packet->sequence                  = sequence;
        packet->timeSeconds               = sampleTime;
        packet->deltaSeconds              = deltaSeconds;
        const bool     sharedSecondOutput = secondOutput && sharedOutputWeather;
        const uint32_t outputCount        = sharedSecondOutput ? 2u : 1u;
        for (uint32_t output = 0; output < outputCount; ++output) {
            if (updateCamera) {
                auto camera   = viewCamera;
                camera.scene  = {0, 1};
                camera.output = {output, 1};
                packet->commands.push_back(UpdateView{{output, 1}, camera, sequence});
                if (!profileMovingGround && (renderedExtent.width != outputExtent.width || renderedExtent.height != outputExtent.height))
                    packet->commands.push_back(ResizeViewport{{output, 1}, outputExtent, sequence});
            }
            if (weatherEnabled) {
                auto payload = EncodeEnvironment(settings, {output, 1}, sampleTime);
                ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(payload));
                packet->extensions.push_back(std::move(std::get<FrameExtensionPayload>(payload)));
            }
            packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), {output, 1},
                                                        {hdr ? 1u : 0u,
                                                         exposure,
                                                         environmentIntensity,
                                                         exposureMode,
                                                         referenceMedium,
                                                         lensTransmittance,
                                                         toneMap,
                                                         atmosphereMultipleScattering,
                                                         cloudMultipleScattering,
                                                         groundAlbedo,
                                                         environmentEnabled,
                                                         {},
                                                         output == 1 ? secondOutputTsaa.value_or(tsaa) : tsaa}));
            if (readback)
                packet->readbacks.push_back({output, 1});
        }
        if (updateCamera && !profileMovingGround)
            renderedExtent = outputExtent;
        if ((manualParticleUpdates || (weatherEnabled && profileParticles)) && particlePayload) {
#if WEATHER_TEST_PARTICLE
            if (profileParticleMotion || manualParticleUpdates) {
                ASSERT_TRUE(profileParticleFrame);
                auto frame      = *profileParticleFrame;
                frame.revision  = sequence;
                auto &instances = frame.emitters.front().instances;
                for (size_t i = 0; profileParticleMotion && i < instances.size(); ++i) {
                    const float x         = static_cast<float>(std::fmod(double(i % 32) + sampleTime * 3.0, 32.0)) - 15.5f;
                    const float y         = static_cast<float>(std::fmod(double(i / 32) + 32.0 - std::fmod(sampleTime * 25.0, 32.0), 32.0)) - 15.5f;
                    instances[i].position = viewCamera.cameraPosition + Vector3{x, y, 40.f};
                }
                auto payload = particle::EncodeParticleRenderFrame(frame, {0, 1}, std::span{&profileParticleTexture, 1});
                ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(payload));
                particlePayload = std::move(std::get<FrameExtensionPayload>(payload));
            }
#endif
            packet->extensions.push_back(*particlePayload);
            if (sharedSecondOutput) {
                auto reference    = *particlePayload;
                reference.outputs = {{1, 1}};
                packet->extensions.push_back(std::move(reference));
            }
        }
        if (stableSkyProbe) {
            FrameExtensionPayload sky{Name("test.tsaa.stable-sky"), {}, {{0, 1}}, {}};
            if (sharedSecondOutput)
                sky.outputs.push_back({1, 1});
            packet->extensions.push_back(std::move(sky));
        }
        if (mediumLightingProbe)
            packet->extensions.push_back(MediumLightingProbePayload(*mediumLightingProbe));
        if (infiniteGround && litGround)
            ASSERT_NO_FATAL_FAILURE(UpdateGroundLighting(*packet, settings, false));
        const auto start  = std::chrono::steady_clock::now();
        auto       submit = renderer->TrySubmit(packet);
        if (submit.status == PacketSubmitStatus::BUSY)
            ASSERT_TRUE(Until([&] {
                if (Find<RendererFailure>())
                    return true;
                submit = renderer->TrySubmit(packet);
                return submit.status != PacketSubmitStatus::BUSY;
            })) << "Renderer remained busy while submitting sequence "
                << sequence;
        if (const auto *failure = Find<RendererFailure>())
            FAIL() << failure->error.message;
        ASSERT_EQ(submit.status, PacketSubmitStatus::ACCEPTED) << submit.error.message;
        ASSERT_TRUE(Until(
            [&] {
                const auto *completed = Find<FrameCompleted>();
                return Find<RendererFailure>() ||
                       (completed && completed->sequence == sequence && (!readback || (Pixels({0, 1}) && (!sharedSecondOutput || Pixels({1, 1})))));
            },
            timeout));
        milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (const auto *failure = Find<RendererFailure>())
            FAIL() << failure->error.message;
        ASSERT_TRUE(Find<FrameCompleted>());
        ASSERT_GT(Find<FrameCompleted>()->submissionSerial, 0u);
    }
    void Capture(const std::string &profile)
    {
        const auto *directory = std::getenv("WEATHER_CAPTURE_DIR");
        if (!directory || !*directory)
            return;
        const auto *pixels = Pixels({0, 1});
        ASSERT_TRUE(pixels);
        ASSERT_EQ(pixels->bytes.size(), size_t(outputExtent.width) * outputExtent.height * 4);
        const auto    filename = std::filesystem::path(directory) / (profile + "-" + std::to_string(GetParam()) + ".ppm");
        std::ofstream image(filename, std::ios::binary);
        ASSERT_TRUE(image.is_open());
        image << "P6\n" << outputExtent.width << " " << outputExtent.height << "\n255\n";
        for (size_t i = 0; i < pixels->bytes.size(); i += 4)
            image.write(reinterpret_cast<const char *>(pixels->bytes.data() + i), 3);
        image.close();
        ASSERT_FALSE(image.fail());
    }
    std::filesystem::path AcceptanceDirectory(const std::string &scenario)
    {
        const auto      *overrideRoot = std::getenv("SKY_TSAA_ACCEPTANCE_DIR");
        const auto       root         = overrideRoot && *overrideRoot
                                            ? std::filesystem::path(overrideRoot)
                                            : std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path().parent_path() /
                                    "cmake-build-debug/tsaa-verification/acceptance";
        const std::array names{"vk_dynamic", "vk_renderpass", "dx12"};
        const auto       directory = root / names[GetParam()] / "weather" / scenario;
        std::error_code  error;
        std::filesystem::create_directories(directory, error);
        if (error) {
            ADD_FAILURE() << "Acceptance directory: " << error.message();
            return {};
        }
        return directory;
    }
    void CaptureAcceptance(const std::string &scenario, const std::string &label)
    {
        const auto directory = AcceptanceDirectory(scenario);
        ASSERT_FALSE(directory.empty());
        const auto *completed = Find<FrameCompleted>();
        ASSERT_TRUE(completed);
        for (uint32_t output = 0; output < (secondOutput ? 2u : 1u); ++output) {
            const auto *read = Pixels({output, 1});
            ASSERT_TRUE(read);
            const auto    path = directory / (std::to_string(completed->sequence) + "-" + label + (output ? "-none.ppm" : "-tsaa.ppm"));
            std::ofstream image(path, std::ios::binary);
            ASSERT_TRUE(image.is_open());
            image << "P6\n" << read->extent.width << ' ' << read->extent.height << "\n255\n";
            for (size_t i = 0; i < read->bytes.size(); i += 4)
                image.write(reinterpret_cast<const char *>(read->bytes.data() + i), 3);
            image.close();
            ASSERT_FALSE(image.fail());
        }
    }
    void RecordAcceptance(
        const std::string &scenario, const char *metric, Rect2D roi, double value, double limit, const char *reference = "same_frame_none")
    {
        const auto directory = AcceptanceDirectory(scenario);
        ASSERT_FALSE(directory.empty());
        const auto      path = directory / "metrics.csv";
        std::error_code error;
        const bool      exists = std::filesystem::exists(path, error);
        ASSERT_FALSE(error);
        std::ofstream report(path, std::ios::app);
        ASSERT_TRUE(report.is_open());
        if (!exists)
            report << "sequence,debug,phase,reset,roi_x,roi_y,roi_w,roi_h,metric,value_byte,limit_byte,reference\n";
        const auto *completed = Find<FrameCompleted>();
        ASSERT_TRUE(completed);
        report << completed->sequence << ',' << static_cast<uint32_t>(tsaa.debug) << ",not_sampled,not_sampled," << roi.offset.x << ','
               << roi.offset.y << ',' << roi.extent.width << ',' << roi.extent.height << ',' << metric << ',' << value << ',' << limit << ','
               << reference << '\n';
        report.close();
        ASSERT_FALSE(report.fail());
        std::cout << "TSAA_ACCEPTANCE weather " << scenario << " backend=" << GetParam() << " sequence=" << completed->sequence << ' ' << metric
                  << '=' << value << " limit=" << limit << std::endl;
    }
    void ExpectNoneLinearColor(uint32_t x, uint32_t y, Vector3 linear)
    {
        ASSERT_TRUE(hdr);
        ASSERT_EQ(exposureMode, RenderExposureMode::RELATIVE_STOPS);
        ASSERT_EQ(exposure, 0);
        ASSERT_EQ(toneMap, RenderToneMapMode::REINHARD);
        const auto *read = Pixels({1, 1});
        ASSERT_TRUE(read);
        const std::array channels{linear.x, linear.y, linear.z};
        for (uint32_t channel = 0; channel < channels.size(); ++channel) {
            const double mapped  = channels[channel] / (1.0 + channels[channel]);
            const double encoded = mapped <= .0031308 ? mapped * 12.92 : 1.055 * std::pow(mapped, 1.0 / 2.4) - .055;
            EXPECT_NEAR(read->bytes[(y * read->extent.width + x) * 4 + channel], encoded * 255, 2)
                << "None pixel=" << x << ',' << y << " channel=" << channel;
        }
    }
    void ExpectNoneDifference(const std::string &scenario, const std::vector<uint8_t> &before, Rect2D roi, bool changed = true)
    {
        const auto *read = Pixels({1, 1});
        ASSERT_TRUE(read);
        ASSERT_EQ(before.size(), read->bytes.size());
        uint32_t maximum = 0;
        for (uint32_t y = 0; y < roi.extent.height; ++y)
            for (uint32_t x = 0; x < roi.extent.width; ++x)
                for (uint32_t channel = 0; channel < 3; ++channel) {
                    const auto offset = ((roi.offset.y + y) * read->extent.width + roi.offset.x + x) * 4 + channel;
                    maximum           = std::max(maximum, uint32_t(std::abs(int(read->bytes[offset]) - int(before[offset]))));
                }
        ASSERT_NO_FATAL_FAILURE(RecordAcceptance(scenario, changed ? "none_change_max_exclusive_min" : "none_invariance_max", roi, maximum,
                                                 changed ? 0 : 1, "previous_none"));
        if (changed)
            EXPECT_GT(maximum, 0u);
        else
            EXPECT_LE(maximum, 1u);
    }
    void ExpectAcceptedHistoryZero(const std::string &scenario, Rect2D roi)
    {
        ASSERT_EQ(tsaa.debug, SceneTsaaDebug::HISTORY_WEIGHT);
        const auto *read = Pixels({0, 1});
        ASSERT_TRUE(read);
        uint32_t maximum = 0;
        for (uint32_t y = 0; y < roi.extent.height; ++y)
            for (uint32_t x = 0; x < roi.extent.width; ++x)
                for (size_t channel = 0; channel < 3; ++channel)
                    maximum = std::max(maximum, uint32_t(read->bytes[((roi.offset.y + y) * read->extent.width + roi.offset.x + x) * 4 + channel]));
        ASSERT_NO_FATAL_FAILURE(RecordAcceptance(scenario, "history_weight_max", roi, maximum, 1));
        EXPECT_LE(maximum, 1u);
    }
    void ExpectAcceptanceReference(const std::string &scenario, Rect2D roi)
    {
        ASSERT_EQ(tsaa.debug, SceneTsaaDebug::COMPOSITE);
        const auto *actual = Pixels({0, 1}), *reference = Pixels({1, 1});
        ASSERT_TRUE(actual && reference);
        ASSERT_EQ(actual->extent.width, reference->extent.width);
        ASSERT_EQ(actual->extent.height, reference->extent.height);
        uint32_t maximum = 0;
        uint64_t total   = 0;
        for (uint32_t y = 0; y < roi.extent.height; ++y)
            for (uint32_t x = 0; x < roi.extent.width; ++x)
                for (size_t channel = 0; channel < 3; ++channel) {
                    const auto offset     = ((roi.offset.y + y) * actual->extent.width + roi.offset.x + x) * 4 + channel;
                    const auto difference = uint32_t(std::abs(int(actual->bytes[offset]) - int(reference->bytes[offset])));
                    maximum               = std::max(maximum, difference);
                    total += difference;
                }
        const double mean = double(total) / (uint64_t(roi.extent.width) * roi.extent.height * 3);
        ASSERT_NO_FATAL_FAILURE(RecordAcceptance(scenario, "reference_max", roi, maximum, 4));
        ASSERT_NO_FATAL_FAILURE(RecordAcceptance(scenario, "reference_mae", roi, mean, 2));
        EXPECT_LE(maximum, 4u);
        EXPECT_LE(mean, 2.0);
    }
    ShaderCompilerSlang                     compiler;
    IShaderCompiler                        *previous = nullptr;
    std::unique_ptr<IRendererProvider>      provider;
    std::unique_ptr<IRenderer>              renderer;
    std::unique_ptr<NativeWindow>           profileWindow;
    Extent2D                                profileWindowExtent{};
    bool                                    profilePlatformInitialized = false;
    bool                                    profileWindowClosed        = false;
    bool                                    stopping                   = false;
    std::vector<RendererEvent>              events;
    ViewDesc                                viewCamera;
    std::optional<EnvironmentFrame>         frozen;
    bool                                    secondOutput        = false;
    bool                                    sharedOutputWeather = false;
    SceneTsaaSettings                       tsaa;
    std::optional<SceneTsaaSettings>        secondOutputTsaa;
    bool                                    stableSkyProbe               = false;
    bool                                    manualParticleUpdates        = false;
    bool                                    precipitationAtlas           = false;
    bool                                    hdr                          = false;
    bool                                    infiniteGround               = false;
    bool                                    groundGrid                   = true;
    bool                                    litGround                    = false;
    bool                                    productionGround             = false;
    bool                                    groundCards                  = false;
    bool                                    referenceSpheres             = false;
    bool                                    updateCamera                 = false;
    bool                                    profileParticles             = false;
    bool                                    profileMovingGround          = false;
    bool                                    profileParticleMotion        = false;
    bool                                    thinGeometry                 = false;
    float                                   thinForegroundDepth          = 0.1f;
    bool                                    weatherEnabled               = true;
    uint32_t                                referenceMedium              = 1;
    uint32_t                                atmosphereMultipleScattering = 1;
    uint32_t                                environmentEnabled           = 1;
    float                                   environmentIntensity         = 1.f;
    uint32_t                                cloudMultipleScattering      = 1;
    Vector3                                 groundAlbedo{};
    SceneEnvironmentQuality                 quality;
    std::optional<MediumLightingProbeInput> mediumLightingProbe;
    std::optional<FrameExtensionPayload>    particlePayload;
#if WEATHER_TEST_PARTICLE
    std::optional<particle::ParticleRenderFrame> profileParticleFrame;
    particle::ParticleRenderTexture              profileParticleTexture;
#endif
    float                 exposure          = 0.f;
    RenderExposureMode    exposureMode      = RenderExposureMode::RELATIVE_STOPS;
    float                 lensTransmittance = 0.65f;
    RenderToneMapMode     toneMap           = RenderToneMapMode::REINHARD;
    Vector3               groundSkyRadiance{};
    Vector4               groundParameters{};
    RenderResourcePayload groundMaterial;
    RenderEntityDesc      groundEntity;
    Vector4               groundTint{0.18f, 0.22f, 0.14f, 1.f};
    Vector4               geometryColor{1, 0, 0, 1};
    Extent2D              outputExtent{8, 8};
    Extent2D              renderedExtent{};
    PixelFormat           outputFormat = PixelFormat::RGBA8_UNORM;
    uint64_t              nextSequence = 2;
};

class EnvironmentProfileNativeTest : public EnvironmentNativeTest {
protected:
    bool EnableGpuProfiling() const override
    {
        return true;
    }
    bool EnableValidation() const override
    {
        uint32_t enabled = 0;
        EXPECT_TRUE(ReadProfileCount("WEATHER_PROFILE_VALIDATION", 0, 1, enabled));
        return enabled != 0;
    }
};

class EnvironmentLookupCacheNativeTest : public EnvironmentNativeTest {
protected:
    struct ProducerCounts {
        uint32_t transmittance     = 0;
        uint32_t incident          = 0;
        uint32_t cloudScattering   = 0;
        uint32_t brdf              = 0;
        uint32_t cloudOpticalDepth = 1;
    };
    bool EnableGpuProfiling() const override
    {
        return true;
    }
    EnvironmentSettings ConfigureLookupScene()
    {
        outputExtent   = {32, 32};
        infiniteGround = litGround = productionGround = hdr = true;
        groundGrid                                          = false;
        referenceMedium                                     = 0;
        exposureMode                                        = RenderExposureMode::EV100;
        exposure                                            = 12;
        lensTransmittance                                   = 0.78f;
        SetLandscapeCamera(100.f);
        auto settings                              = CloudLightingProbeSettings();
        settings.values.physical.steps             = 8;
        settings.values.physical.lightSteps        = 4;
        settings.values.physical.atmosphereDensity = 1;
        settings.values.clouds.coverage            = 0.6f;
        settings.celestial.sunIntensity            = 120000;
        return settings;
    }
    void ExpectLookupFrame(const ProducerCounts &counts)
    {
        ASSERT_TRUE(Pixels({0, 1}));
        if (secondOutput) {
            ASSERT_TRUE(Pixels({1, 1}));
            EXPECT_EQ(Pixels({0, 1})->bytes, Pixels({1, 1})->bytes);
        }
        const auto *completed = Find<FrameCompleted>();
        ASSERT_TRUE(completed);
        ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(completed->gpuProfile));
        const auto &profile = std::get<FrameGpuProfile>(completed->gpuProfile);
        for (const auto &[label, expected] :
             {std::pair{"scene.atmosphere.transmittance", counts.transmittance}, std::pair{"scene.atmosphere.multiple-scattering", counts.incident},
              std::pair{"scene.cloud.scattering", counts.cloudScattering}, std::pair{"scene.sky.brdf", counts.brdf},
              std::pair{"scene.cloud.optical-depth", counts.cloudOpticalDepth}}) {
            const auto actual =
                std::count_if(profile.intervals.begin(), profile.intervals.end(), [&](const auto &interval) { return interval.label == label; });
            EXPECT_EQ(actual, expected) << label;
        }
    }
    void ExpectProfilePasses(std::string_view label, uint32_t expected)
    {
        const auto *completed = Find<FrameCompleted>();
        ASSERT_TRUE(completed);
        ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(completed->gpuProfile));
        const auto &profile = std::get<FrameGpuProfile>(completed->gpuProfile);
        EXPECT_EQ(std::count_if(profile.intervals.begin(), profile.intervals.end(), [&](const auto &interval) { return interval.label == label; }),
                  expected)
            << label;
    }
    void ExpectStageQuality(bool cached, uint32_t divisor)
    {
        const auto *read = Pixels({0, 1});
        ASSERT_TRUE(read);
        ASSERT_GE(read->bytes.size(), 3u * 4);
        EXPECT_FLOAT_EQ(DecodeProbeFloat(read->bytes.data()), cached ? 1.f : 0.f);
        EXPECT_FLOAT_EQ(DecodeProbeFloat(read->bytes.data() + 4), float(divisor));
        EXPECT_FLOAT_EQ(DecodeProbeFloat(read->bytes.data() + 8), quality.medium.opticalDepthTolerance);
    }
};

TEST_P(EnvironmentLookupCacheNativeTest, UncachedLightingRetainsReducedIntegrationAndReferenceOverride)
{
    const auto settings                  = ConfigureLookupScene();
    hdr                                  = false;
    exposureMode                         = RenderExposureMode::RELATIVE_STOPS;
    quality.cachedLighting               = false;
    quality.medium.resolutionDivisor     = 3;
    quality.medium.opticalDepthTolerance = 0.025f;
    mediumLightingProbe                  = MediumLightingProbeInput{{0, 100, 0, 1}, 29, {}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    ASSERT_NO_FATAL_FAILURE(ExpectStageQuality(false, 3));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1, .cloudScattering = 1, .brdf = 1, .cloudOpticalDepth = 0}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.transmittance", 1));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.scattering", 1));

    double elapsed  = 0;
    referenceMedium = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectStageQuality(false, 1));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.cloudOpticalDepth = 0}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.transmittance", 0));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.scattering", 0));

    referenceMedium = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectStageQuality(false, 3));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.cloudOpticalDepth = 0}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.transmittance", 1));
}

TEST_P(EnvironmentLookupCacheNativeTest, CustomQualityUsesRequestedLookupsAndCacheBudgetWithFiniteLighting)
{
    const auto original               = ConfigureLookupScene();
    hdr                               = false;
    exposureMode                      = RenderExposureMode::RELATIVE_STOPS;
    quality.transmittanceExtent       = {32, 12};
    quality.atmosphereIncidentExtent  = {8, 6};
    quality.cloudOpticalDepthExtent   = {24, 20};
    quality.cloudScatteringExtent     = {12, 9};
    quality.skyExtent                 = {32, 16};
    quality.diffuseExtent             = {8, 4};
    quality.brdfExtent                = {12, 10};
    quality.specularMipLevels         = 4;
    quality.transmittanceSamples      = 9;
    quality.atmosphereIncidentSamples = 7;
    quality.diffuseSamples            = 11;
    quality.specularSamples           = 13;
    quality.brdfSamples               = 17;
    quality.lookupCacheEntries        = 1;
    quality.medium.resolutionDivisor  = 1;
    mediumLightingProbe               = MediumLightingProbeInput{{0, 100, 0, 1}, 28, {}};
    ASSERT_NO_FATAL_FAILURE(Render(original, false));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1, .cloudScattering = 1, .brdf = 1}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("scene.sky.specular", quality.specularMipLevels));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.transmittance", 0));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.scattering", 0));
    const auto       reference = Pixels({0, 1})->bytes;
    const std::array expected{quality.transmittanceExtent, quality.atmosphereIncidentExtent, quality.cloudOpticalDepthExtent,
                              quality.cloudScatteringExtent};
    for (size_t lookup = 0; lookup < expected.size(); ++lookup) {
        SCOPED_TRACE(lookup);
        EXPECT_FLOAT_EQ(DecodeProbeFloat(reference.data() + lookup * 12), float(expected[lookup].width));
        EXPECT_FLOAT_EQ(DecodeProbeFloat(reference.data() + lookup * 12 + 4), float(expected[lookup].height));
        EXPECT_TRUE(std::isfinite(DecodeProbeFloat(reference.data() + lookup * 12 + 8)));
    }
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(original, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    EXPECT_EQ(Pixels({0, 1})->bytes, reference);

    mediumLightingProbe->mode = 29;
    ASSERT_NO_FATAL_FAILURE(RenderNext(original, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectStageQuality(true, 1));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));

    mediumLightingProbe->mode        = 25;
    mediumLightingProbe->opticalView = {10000.f, 0.f, 0.5f, 0.f};
    ASSERT_NO_FATAL_FAILURE(RenderNext(original, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    for (uint32_t channel = 0; channel < 3; ++channel) {
        const float radiance = DecodeProbeFloat(Pixels({0, 1})->bytes.data() + channel * 4);
        EXPECT_TRUE(std::isfinite(radiance));
        EXPECT_GE(radiance, 0.f);
    }
    const auto lit     = Pixels({0, 1})->bytes;
    auto       variant = original;
    variant.values.physical.atmosphereDensity *= 1.25f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(variant, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1}));
    ASSERT_NO_FATAL_FAILURE(RenderNext(original, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1}));
    EXPECT_EQ(Pixels({0, 1})->bytes, lit);
    ASSERT_NO_FATAL_FAILURE(RenderNext(original, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    EXPECT_EQ(Pixels({0, 1})->bytes, lit);
}

TEST_P(EnvironmentLookupCacheNativeTest, PhysicalLookupsShareInvalidateAndEvictWithoutImageChanges)
{
    const auto original = ConfigureLookupScene();
    auto       settings = original;
    secondOutput = sharedOutputWeather = true;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1, .cloudScattering = 1, .brdf = 1}));
    const auto reference   = Pixels({0, 1})->bytes;
    const auto groundPixel = ((outputExtent.height * 3 / 4) * outputExtent.width + outputExtent.width / 2) * 4;
    EXPECT_GT(reference[groundPixel], 0u);
    EXPECT_LT(reference[groundPixel], 255u);
    double elapsed = 0;
    for (uint32_t frame = 0; frame < 3; ++frame) {
        SCOPED_TRACE(frame);
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
        EXPECT_EQ(Pixels({0, 1})->bytes, reference);
    }

    settings.celestial.sunIntensity *= 0.6f;
    settings.values.clouds.height += 200;
    settings.values.clouds.coverage = 0.4f;
    settings.values.fog.extinction  = 0.0002f;
    settings.values.physical.steps  = 16;
    groundAlbedo                    = {0.3f, 0.4f, 0.5f};
    updateCamera                    = true;
    SetLandscapeCamera(120.f);
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    EXPECT_NE(Pixels({0, 1})->bytes, reference);

    settings     = original;
    groundAlbedo = {};
    SetLandscapeCamera(100.f);
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    EXPECT_EQ(Pixels({0, 1})->bytes, reference);
    updateCamera = false;

    settings.values.physical.atmosphereDensity = 1.5f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1}));
    EXPECT_NE(Pixels({0, 1})->bytes, reference);

    // Adjacent representable densities must not alias the same physical lookup key.
    settings.values.physical.atmosphereDensity = std::nextafter(1.f, 2.f);
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1}));

    settings                             = original;
    settings.values.physical.cloudAlbedo = 0.85f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.cloudScattering = 1}));
    EXPECT_NE(Pixels({0, 1})->bytes, reference);

    settings                                 = original;
    settings.values.physical.cloudAnisotropy = 0.3f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.cloudScattering = 1}));
    EXPECT_NE(Pixels({0, 1})->bytes, reference);

    settings                     = original;
    settings.values.clouds.color = {0.75f, 0.9f, 1};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.cloudScattering = 1}));
    EXPECT_NE(Pixels({0, 1})->bytes, reference);

    settings = original;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    EXPECT_EQ(Pixels({0, 1})->bytes, reference);

    // Thin layers exercise the incident producer's light-step-dependent transmission fallback.
    settings.values.physical.mieHeight = 100;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1}));
    settings.values.physical.lightSteps = 12;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.incident = 1}));
    settings = original;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    EXPECT_EQ(Pixels({0, 1})->bytes, reference);
    // Four unseen atmosphere keys evict the restored original from both four-entry LRUs.
    for (uint32_t variant = 1; variant <= 4; ++variant) {
        SCOPED_TRACE(variant);
        settings.values.physical.atmosphereDensity = 2.f + variant * 0.125f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1}));
        const auto cold = Pixels({0, 1})->bytes;
        EXPECT_NE(cold, reference);
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
        EXPECT_EQ(Pixels({0, 1})->bytes, cold);
    }
    ASSERT_NO_FATAL_FAILURE(RenderNext(original, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.transmittance = 1, .incident = 1}));
    EXPECT_EQ(Pixels({0, 1})->bytes, reference);
    ASSERT_NO_FATAL_FAILURE(RenderNext(original, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({}));
    EXPECT_EQ(Pixels({0, 1})->bytes, reference);
}

INSTANTIATE_TEST_SUITE_P(Backends, EnvironmentLookupCacheNativeTest, testing::Values(0u, 1u, 2u));

TEST_P(EnvironmentProfileNativeTest, GpuProfileRetiresWithTheSubmittedFrame)
{
    EnvironmentSettings settings;
    settings.values.physical.steps             = 8;
    settings.values.physical.atmosphereDensity = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    for (uint32_t frame = 0; frame < 4; ++frame) {
        double elapsed = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto *completed = Find<FrameCompleted>();
        ASSERT_TRUE(completed);
        ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(completed->gpuProfile));
        const auto &profile = std::get<FrameGpuProfile>(completed->gpuProfile);
        EXPECT_GT(profile.totalMilliseconds, 0.0);
        EXPECT_GT(profile.transientPoolBytes, 0u);
        EXPECT_GT(profile.queryBytes, 0u);
        bool scattering = false, transmittance = false;
        for (const auto &interval : profile.intervals) {
            EXPECT_GE(interval.milliseconds, 0.0);
            EXPECT_LE(interval.milliseconds, profile.totalMilliseconds + 0.01);
            scattering |= interval.label == "weather.scattering";
            transmittance |= interval.label == "weather.transmittance";
        }
        EXPECT_TRUE(scattering && transmittance);
    }
}

TEST_P(EnvironmentProfileNativeTest, EnvironmentLightingSwitchPreservesPhysicalSkyAndDirectLight)
{
    outputExtent   = {32, 32};
    infiniteGround = litGround = productionGround = hdr = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1.f};
    referenceMedium                                     = 0;
    exposureMode                                        = RenderExposureMode::EV100;
    exposure                                            = 14;
    lensTransmittance                                   = 0.78f;
    SetLandscapeCamera(10.f);
    EnvironmentSettings settings;
    settings.values.physical.steps      = 8;
    settings.values.physical.lightSteps = 4;
    settings.values.physical.ambient    = 0;
    settings.values.clouds.coverage     = 0;
    settings.values.fog.extinction      = 0;
    settings.celestial.enabled          = true;
    settings.celestial.unit             = CelestialLightUnit::LUX;
    settings.celestial.latitude         = 0;
    settings.celestial.sunIntensity     = 120000;
    settings.celestial.moonIntensity    = 0;
    const auto expectProbes             = [&](bool expected) {
        const auto *completed = Find<FrameCompleted>();
        ASSERT_NE(completed, nullptr);
        ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(completed->gpuProfile));
        const auto &profile = std::get<FrameGpuProfile>(completed->gpuProfile);
        const auto  count   = std::count_if(profile.intervals.begin(), profile.intervals.end(),
                                                        [](const auto &interval) { return interval.label.starts_with("scene.sky."); });
        EXPECT_EQ(count != 0, expected);
    };
    environmentEnabled = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    ASSERT_NO_FATAL_FAILURE(expectProbes(false));
    const auto disabled    = Pixels({0, 1})->bytes;
    const auto groundPixel = (24 * outputExtent.width + 16) * 4;
    EXPECT_GT(disabled[groundPixel], 20u);
    double elapsed     = 0;
    environmentEnabled = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, 0.0, 0.f, 180s));
    ASSERT_NO_FATAL_FAILURE(expectProbes(true));
    const auto enabled        = Pixels({0, 1})->bytes;
    uint32_t   disabledGround = 0, enabledGround = 0;
    for (uint32_t channel = 0; channel < 3; ++channel) {
        disabledGround += disabled[groundPixel + channel];
        enabledGround += enabled[groundPixel + channel];
    }
    EXPECT_GT(enabledGround, disabledGround);
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t x = 0; x < outputExtent.width; ++x)
            for (uint32_t channel = 0; channel < 3; ++channel) {
                const auto index = (y * outputExtent.width + x) * 4 + channel;
                EXPECT_EQ(enabled[index], disabled[index]);
            }
    environmentEnabled = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(expectProbes(false));
    EXPECT_EQ(Pixels({0, 1})->bytes, disabled);
    environmentEnabled   = 1;
    environmentIntensity = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(expectProbes(true));
    EXPECT_EQ(Pixels({0, 1})->bytes, enabled);
}

TEST_P(EnvironmentProfileNativeTest, DISABLED_GpuProfile1080p)
{
    outputExtent   = {1920, 1080};
    infiniteGround = litGround = productionGround = hdr = true;
    exposure                                            = 15;
    exposureMode                                        = RenderExposureMode::EV100;
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    settings.values.physical.ambient = 0;
    settings.values.clouds.height    = 1500;
    settings.values.clouds.scale     = 3000;
    settings.celestial.enabled       = true;
    settings.celestial.unit          = CelestialLightUnit::LUX;
    settings.celestial.sunColor      = {1, 1, 1};
    settings.celestial.sunIntensity  = 120000;
    settings.celestial.moonIntensity = 0.25f;
    settings.values.physical.steps   = 32;
    profileParticles                 = true;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false, 0));
    for (const auto &name : {"clear", "cloud-low", "cloud-high", "cloud-ambient", "fog", "rain"}) {
        const std::string profileName       = name;
        settings.values.physical.steps      = profileName == "cloud-high" ? 96 : 32;
        settings.values.physical.lightSteps = profileName == "cloud-high" ? 16 : 4;
        settings.values.clouds.coverage     = profileName == "clear" ? 0.f : 0.6f;
        settings.values.fog.extinction      = profileName == "fog" ? 0.0005f : 0.f;
        settings.values.fog.scaleHeight     = 300;
        settings.celestial.sunIntensity     = profileName == "cloud-ambient" ? 0.f : 120000.f;
        settings.celestial.moonIntensity    = profileName == "cloud-ambient" ? 0.f : 0.25f;
        profileParticles                    = profileName == "rain";
        std::map<std::string, std::vector<double>> samples;
        uint64_t                                   poolBytes = 0, queryBytes = 0;
        for (uint32_t frame = 0; frame < 128; ++frame) {
            double elapsed = 0;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, false, elapsed));
            const auto *completed = Find<FrameCompleted>();
            ASSERT_TRUE(completed);
            ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(completed->gpuProfile));
            const auto &profile = std::get<FrameGpuProfile>(completed->gpuProfile);
            if (frame < 8)
                continue;
            samples["total"].push_back(profile.totalMilliseconds);
            std::map<std::string, double> frameIntervals;
            for (const auto &interval : profile.intervals)
                frameIntervals[interval.label] += interval.milliseconds;
            for (const auto &[label, milliseconds] : frameIntervals)
                samples[label].push_back(milliseconds);
            poolBytes  = std::max(poolBytes, profile.transientPoolBytes);
            queryBytes = std::max(queryBytes, profile.queryBytes);
        }
        for (auto &[label, values] : samples) {
            std::sort(values.begin(), values.end());
            std::cout << "WEATHER_GPU backend=" << GetParam() << " profile=" << name << " pass=" << label << " samples=" << values.size()
                      << " p50_ms=" << values[values.size() / 2] << " p95_ms=" << values[static_cast<size_t>(std::ceil(values.size() * 0.95)) - 1]
                      << " transient_pool_bytes=" << poolBytes << " query_payload_bytes=" << queryBytes << std::endl;
        }
    }
}

TEST_P(EnvironmentProfileNativeTest, DISABLED_PairedWeatherIncrement1080p)
{
    ProfileOptions options;
    ASSERT_TRUE(ReadProfileOptions(options));
    if (options.backend < 3 && options.backend != GetParam())
        GTEST_SKIP() << "Filtered by WEATHER_PROFILE_BACKEND";
    outputExtent = {1920, 1080};
    if (options.present)
        ASSERT_TRUE(OpenProfileWindow());
    infiniteGround = litGround = productionGround = hdr = true;
    referenceMedium                                     = options.reference;
    profileMovingGround                                 = options.scenario != "steady";
    exposure                                            = 15;
    exposureMode                                        = RenderExposureMode::EV100;
    const bool ueComparison                             = options.selectedCase.starts_with("ue-");
    if (ueComparison) {
        groundGrid        = false;
        groundCards       = true;
        groundTint        = {.18f, .18f, .18f, 1};
        lensTransmittance = .78f;
        toneMap           = RenderToneMapMode::FILMIC_CALIBRATED;
    }
    SetLandscapeCamera(ueComparison ? 2.f : 100.f);
    profileParticles        = !ueComparison;
    const auto shaderTarget = GetParam() == 2 ? ShaderTarget::DXIL : ShaderTarget::SPIRV;
    const auto producer     = compiler.GetProducerIdentity(shaderTarget);
    ASSERT_FALSE(producer.compiler.empty());
    ASSERT_FALSE(producer.version.empty());
    std::cout << "WEATHER_GPU_CONFIGURATION backend=" << GetParam() << " validation=" << EnableValidation()
              << " scene_weather_shader_producer=production-technique surface_shader_producer=fixture-using-production-lit"
              << " shader_options=default shader_compiler=" << std::quoted(producer.compiler) << " shader_version=" << std::quoted(producer.version)
              << " shader_adapter_version=" << producer.adapterVersion << " shader_reflection_version=" << producer.reflectionVersion
              << " shader_configuration=" << producer.configuration << " reference=" << referenceMedium << " unix_ms=" << UnixMilliseconds()
              << " output=" << (profileWindow ? "present" : "offscreen")
              << " actual_resolution=" << (profileWindow ? profileWindowExtent.width : outputExtent.width) << 'x'
              << (profileWindow ? profileWindowExtent.height : outputExtent.height) << std::endl;
    const auto coldStart = std::chrono::steady_clock::now();
    const auto setupCase = profileMovingGround ? "cloud-low" : "clear";
    ASSERT_NO_FATAL_FAILURE(Render(PhysicalProfileSettings(setupCase), false, 0));
    ASSERT_TRUE(Find<FrameCompleted>());
    ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(Find<FrameCompleted>()->gpuProfile));
    PrintProfileFrame(GetParam(), setupCase, "setup", "cold", 0, true, 0, viewCamera.cameraPosition,
                      std::get<FrameGpuProfile>(Find<FrameCompleted>()->gpuProfile));
    std::cout << "WEATHER_GPU_COLD_SETUP backend=" << GetParam()
              << " cpu_wait_including_compile_ms=" << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - coldStart).count()
              << " unix_ms=" << UnixMilliseconds() << " particles=" << (particlePayload && profileParticles ? 1024 : 0) << std::endl;
    const auto materialVersion = groundMaterial.resource.revision;
    for (const auto name : ProfileCases) {
        if (options.selectedCase != "all" && options.selectedCase != name)
            continue;
        if (options.selectedCase == "all" && name.starts_with("ue-"))
            continue;
        if (name == "rain" && !particlePayload) {
            if (options.selectedCase == name)
                GTEST_SKIP() << "Rain GPU benchmark requires WEATHER_TEST_PARTICLE";
            std::cout << "WEATHER_PAIRED_SKIPPED profile=rain reason=particle-disabled" << std::endl;
            continue;
        }
        SCOPED_TRACE(std::string(name));
        const auto baseSettings = PhysicalProfileSettings(name);
        profileParticles        = name == "rain";
        cloudMultipleScattering = name == "ue-cloud-single" ? 0u : 1u;
        const float meanGround  = name == "ue-cloud-ground18" ? .18f : name == "ue-cloud-ground40" ? .4f : 0.f;
        groundAlbedo            = {meanGround, meanGround, meanGround};
        for (const auto scenario : ProfileScenarios) {
            if (options.scenario != "all" && options.scenario != scenario)
                continue;
            SCOPED_TRACE(std::string(scenario));
            struct PairRecord {
                std::array<FrameGpuProfile, 2> gpu;
                Vector3                        camera;
                double                         time     = 0;
                int64_t                        unixTime = 0;
            };
            GpuSamples              onSamples, offSamples;
            std::vector<PairRecord> records;
            records.reserve(options.warmup + options.frames);
            std::vector<double> deltas;
            const auto          warmupStart      = std::chrono::steady_clock::now();
            auto                measurementStart = warmupStart;
            const float         baseHeight       = ueComparison ? 2.f : 100.f;
            SetLandscapeCamera(baseHeight);
            updateCamera          = profileMovingGround;
            profileParticleMotion = scenario != "steady";
            for (uint32_t pair = 0; pair < options.warmup + options.frames; ++pair) {
                if (pair == options.warmup)
                    measurementStart = std::chrono::steady_clock::now();
                auto         settings   = baseSettings;
                const double sampleTime = scenario == "steady" ? 0.0 : double(pair) / 60.0;
                if (scenario == "wind")
                    settings.values.clouds.wind = {40.f, 0.f, 15.f};
                if (scenario == "camera") {
                    SetLandscapeCamera(baseHeight + 1400.f * (1.f - static_cast<float>(std::cos(sampleTime * .8))));
                    viewCamera.cameraPosition.x = static_cast<float>(sampleTime * 180.0);
                    viewCamera.cameraPosition.z = static_cast<float>(120.0 * std::sin(sampleTime * .4));
                } else if (scenario == "cut") {
                    constexpr std::array<Vector3, 3> locations{{{0, 0, 0}, {1500, 1900, 500}, {-1500, 2900, -750}}};
                    viewCamera.cameraPosition = locations[(pair / 8) % locations.size()] + Vector3{0, baseHeight, 0};
                } else if (scenario == "invalidation") {
                    // Eight reversible producer keys exceed each four-entry LUT cache, without changing exposure.
                    const float key = static_cast<float>(pair % 8);
                    settings.values.physical.atmosphereDensity *= 1.f + .01f * key;
                    settings.values.physical.cloudAlbedo -= .002f * key;
                    settings.values.physical.cloudAnisotropy += .002f * key;
                }
                if (updateCamera) {
                    viewCamera.view       = RenderIdentityMatrix();
                    viewCamera.view.v[12] = -viewCamera.cameraPosition.x;
                    viewCamera.view.v[13] = -viewCamera.cameraPosition.y;
                    viewCamera.view.v[14] = -viewCamera.cameraPosition.z;
                }
                PairRecord record;
                record.camera = viewCamera.cameraPosition;
                record.time   = sampleTime;
                for (uint32_t half = 0; half < 2; ++half) {
                    weatherEnabled = ((pair + half) % 2) == 0;
                    double elapsed = 0;
                    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, false, elapsed, sampleTime, scenario == "steady" ? 0.f : 1.f / 60.f));
                    const auto *completed = Find<FrameCompleted>();
                    ASSERT_TRUE(completed);
                    ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(completed->gpuProfile));
                    const auto &profile = std::get<FrameGpuProfile>(completed->gpuProfile);
                    ASSERT_TRUE(std::isfinite(profile.totalMilliseconds));
                    ASSERT_GT(profile.totalMilliseconds, 0);
                    const auto hasWeather = std::any_of(profile.intervals.begin(), profile.intervals.end(),
                                                        [](const auto &interval) { return interval.label.starts_with("weather."); });
                    ASSERT_EQ(hasWeather, weatherEnabled);
                    const auto hasParticles = std::any_of(profile.intervals.begin(), profile.intervals.end(),
                                                          [](const auto &interval) { return interval.label == "particle.sprites"; });
                    ASSERT_EQ(hasParticles, weatherEnabled && profileParticles);
                    if (scenario == "invalidation" && weatherEnabled && pair >= 8) {
                        for (const char *label : {"scene.atmosphere.transmittance", "scene.atmosphere.multiple-scattering"})
                            EXPECT_EQ(std::count_if(profile.intervals.begin(), profile.intervals.end(),
                                                    [&](const auto &interval) { return interval.label == label; }),
                                      1)
                                << label;
                        if (settings.values.clouds.coverage > 0 && (cloudMultipleScattering || meanGround > 0))
                            EXPECT_EQ(std::count_if(profile.intervals.begin(), profile.intervals.end(),
                                                    [](const auto &interval) { return interval.label == "scene.cloud.scattering"; }),
                                      1);
                    }
                    EXPECT_EQ(groundMaterial.resource.revision, materialVersion);
                    record.gpu[weatherEnabled ? 0 : 1] = profile;
                }
                record.unixTime = UnixMilliseconds();
                if (pair >= options.warmup) {
                    onSamples.Append(record.gpu[0]);
                    offSamples.Append(record.gpu[1]);
                    // Pair before computing percentiles; negative deltas remain visible as measurement noise.
                    deltas.push_back(record.gpu[0].totalMilliseconds - record.gpu[1].totalMilliseconds);
                }
                records.push_back(std::move(record));
            }
            const auto measurementEnd = std::chrono::steady_clock::now();
            PrintGpuSamples(GetParam(), name, referenceMedium, "on", onSamples, scenario);
            PrintGpuSamples(GetParam(), name, referenceMedium, "off", offSamples, scenario);
            for (uint32_t pair = 0; pair < records.size(); ++pair) {
                const auto &record = records[pair];
                const auto  phase  = pair == 0 ? "scenario-first" : pair < options.warmup ? "warmup" : "measure";
                for (uint32_t state = 0; state < 2; ++state)
                    PrintProfileFrame(GetParam(), name, scenario, phase, pair, state == 0, record.time, record.camera, record.gpu[state]);
                if (pair < options.warmup)
                    continue;
                std::cout << "WEATHER_GPU_PAIR backend=" << GetParam() << " profile=" << name << " reference=" << referenceMedium
                          << " scenario=" << scenario << " pair=" << pair - options.warmup << " order=" << (pair % 2 == 0 ? "on-off" : "off-on")
                          << " on_ms=" << record.gpu[0].totalMilliseconds << " off_ms=" << record.gpu[1].totalMilliseconds
                          << " delta_ms=" << deltas[pair - options.warmup] << " unix_ms=" << record.unixTime << std::endl;
            }
            std::cout << "WEATHER_GPU_INCREMENT backend=" << GetParam() << " profile=" << name << " reference=" << referenceMedium
                      << " scenario=" << scenario << " resolution=1920x1080 sun_lux=120000 ev100=15 color=rgba32f pairs=" << deltas.size()
                      << " warmup_pairs=" << options.warmup << " animation_dt_s=" << (scenario == "steady" ? 0.0 : 1.0 / 60.0)
                      << " view_step_budget=" << baseSettings.values.physical.steps
                      << " light_step_budget=" << baseSettings.values.physical.lightSteps
                      << " particle_render_instances=" << (profileParticles ? 1024 : 0) << " particle_solver=none"
                      << " p50_ms=" << Percentile(deltas, 0.5) << " p95_ms=" << Percentile(deltas, 0.95)
                      << " min_ms=" << *std::min_element(deltas.begin(), deltas.end())
                      << " max_ms=" << *std::max_element(deltas.begin(), deltas.end())
                      << " warmup_wall_ms=" << std::chrono::duration<double, std::milli>(measurementStart - warmupStart).count()
                      << " measurement_wall_ms=" << std::chrono::duration<double, std::milli>(measurementEnd - measurementStart).count() << std::endl;
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Backends, EnvironmentProfileNativeTest, testing::Values(0u, 1u, 2u));

TEST_P(EnvironmentNativeTest, RealtimeVacuumAndLowSunPreserveFullResolutionSolarDisk)
{
    outputExtent = {257, 129};
    hdr          = true;
    exposureMode = RenderExposureMode::EV100;
    exposure     = 32;
    SetLandscapeCamera(0);
    viewCamera.view                            = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    auto settings                              = PhysicalProfileSettings("clear");
    settings.values.physical.atmosphereDensity = 0;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    settings.celestial.latitude                                                           = 0;
    settings.celestial.moonIntensity                                                      = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto   reference = Pixels({0, 1})->bytes;
    const double radius    = settings.celestial.sunRadius;
    const double exposed   = 120000.0 / (3.141592653589793 * std::sin(radius) * std::sin(radius)) / (1.2 * std::exp2(32.0));
    const int    expected  = static_cast<int>(std::lround(255.0 * (1.055 * std::pow(exposed / (1 + exposed), 1.0 / 2.4) - 0.055)));
    Pixel(128, 64, {expected, expected, expected});
    Pixel(126, 64, {0, 0, 0});
    referenceMedium = 0;
    double elapsed  = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 1));
    Pixel(128, 64, {expected, expected, expected});
    Pixel(126, 64, {0, 0, 0});

    // Even low-resolution dimensions place the full-resolution sun center between four integration samples.
    outputExtent = {255, 127};
    SetLandscapeCamera(0);
    settings.values.physical.atmosphereDensity = 1;
    settings.celestial.latitude                = 35;
    settings.celestial.hour                    = 17.75f;
    const auto evaluated                       = EvaluateCelestial(settings.celestial, nullptr);
    ASSERT_TRUE(std::holds_alternative<CelestialFrame>(evaluated));
    const auto direction = std::get<CelestialFrame>(evaluated).sunDirection;
    auto       right     = Vector3{0, 1, 0}.Cross(direction);
    right.Normalize();
    const auto up   = direction.Cross(right);
    viewCamera.view = Matrix4{{right.x, up.x, direction.x, 0}, {right.y, up.y, direction.y, 0}, {right.z, up.z, direction.z, 0}, {0, 0, 0, 1}};
    updateCamera    = true;
    referenceMedium = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto       lowSun = Pixels({0, 1})->bytes;
    constexpr size_t center = (63 * 255 + 127) * 4;
    EXPECT_GT(lowSun[center], 5u);
    EXPECT_LT(lowSun[center], 250u);
    referenceMedium = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto &realtime = Pixels({0, 1})->bytes;
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_NEAR(realtime[center + channel], lowSun[center + channel], 2);
}

TEST_P(EnvironmentNativeTest, RealtimeHomogeneousFogPreservesSharpDepthEdges)
{
    outputExtent = {67, 53};
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0;
    v.physical.fogAlbedo         = 1;
    v.physical.ambient           = 1;
    v.fog.extinction             = 1;
    v.fog.baseHeight             = 0.f;
    v.fog.scaleHeight            = 1.e6f;
    v.fog.maxDistance            = 10;
    v.fog.color                  = {0, 1, 0};
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    const auto reference = Pixels({0, 1})->bytes;
    Pixel(33, 26, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});
    referenceMedium = 0;
    double elapsed  = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 3));
    Pixel(33, 26, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});
}

TEST_P(EnvironmentNativeTest, RealtimeThinForegroundRejectsBackgroundFogSamples)
{
    outputExtent = {67, 53};
    thinGeometry = true;
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0;
    v.physical.fogAlbedo         = 1;
    v.physical.ambient           = 1;
    v.fog.extinction             = 5;
    v.fog.baseHeight             = 0.f;
    v.fog.scaleHeight            = 1.e6f;
    v.fog.maxDistance            = 10;
    v.fog.color                  = {0, 1, 0};
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    const auto reference = Pixels({0, 1})->bytes;
    Pixel(31, 26, {155, 100, 0});
    Pixel(30, 26, {3, 252, 0});
    referenceMedium = 0;
    double elapsed  = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 3));
    Pixel(31, 26, {155, 100, 0});
    Pixel(30, 26, {3, 252, 0});
}

TEST_P(EnvironmentNativeTest, RealtimeThinForegroundBelowFogBasePreservesDensityProfile)
{
    outputExtent        = {67, 53};
    thinGeometry        = true;
    thinForegroundDepth = 0.87f;
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0;
    v.physical.fogAlbedo = v.physical.ambient = 1;
    v.fog.extinction                          = 1;
    v.fog.scaleHeight                         = 1000;
    v.fog.maxDistance                         = 10;
    v.fog.color                               = {0, 1, 0};
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    const auto reference = Pixels({0, 1})->bytes;
    // Reparameterizing the base preserves density everywhere, including the thin foreground.
    v.fog.extinction = 0.001f;
    v.fog.baseHeight = 1000.f * std::log(1000.f);
    double elapsed   = 0;
    for (const bool volumetric : {false, true}) {
        v.physical.volumetricFog = volumetric;
        for (const uint32_t path : {1u, 0u}) {
            referenceMedium = path;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
            ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 1));
        }
    }
}

TEST_P(EnvironmentNativeTest, AnalyticFogRangeDoesNotChangeCloudSurfaceLighting)
{
    outputExtent                   = {3, 1};
    referenceMedium                = 0;
    mediumLightingProbe            = MediumLightingProbeInput{{0, 0, 0, 1}, 27};
    auto settings                  = CloudLightingProbeSettings();
    settings.values.fog.extinction = 0.001f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto  reference    = Pixels({0, 1})->bytes;
    const float transmission = DecodeProbeFloat(reference.data());
    ASSERT_GT(transmission, 0.f);
    ASSERT_LT(transmission, 1.f);
    double elapsed = 0;
    for (const float range : {1000.f, 2000.f, 3000.f}) {
        settings.values.fog.maxDistance = range;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        EXPECT_EQ(Pixels({0, 1})->bytes, reference);
    }
    settings.values.physical.volumetricFog = true;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_LT(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), transmission);
}

TEST_P(EnvironmentNativeTest, RealtimeCameraCutsResizeAndReferenceSwitchAreReproducible)
{
    referenceMedium = 0;
    outputExtent    = {65, 49};
    hdr             = true;
    exposureMode    = RenderExposureMode::EV100;
    exposure        = 15;
    SetLandscapeCamera(100);
    auto settings = PhysicalProfileSettings("cloud-low");
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto original = Pixels({0, 1})->bytes;
    updateCamera        = true;
    double elapsed      = 0;
    SetLandscapeCamera(2200);
    viewCamera.cameraPosition.x = 1700;
    viewCamera.view.v[12]       = -1700;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto cut = Pixels({0, 1})->bytes;
    EXPECT_NE(cut, original);
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes, cut);
    outputExtent = {67, 51};
    SetLandscapeCamera(100);
    settings.celestial.hour = 17.5f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_EQ(Pixels({0, 1})->bytes.size(), 67u * 51u * 4u);
    const auto resized = Pixels({0, 1})->bytes;
    referenceMedium    = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    referenceMedium = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes, resized);
    outputExtent            = {65, 49};
    settings.celestial.hour = 12;
    SetLandscapeCamera(100);
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes, original);
}

TEST_P(EnvironmentNativeTest, SkyFillsBackgroundAndDepthFogMatchesAnalyticIntegral)
{
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
    settings.values.fog.color                                                             = {0, 1, 0};
    settings.values.fog.extinction                                                        = 1.f;
    settings.values.fog.baseHeight                                                        = 0.f;
    settings.values.fog.scaleHeight                                                       = 1.e6f;
    settings.values.fog.maxDistance                                                       = 10.f;
    Render(settings, true);
    Pixel(4, 4, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});
}

TEST_P(EnvironmentNativeTest, DrivenFogUsesFrozenSnapshotAfterProducerChanges)
{
    EnvironmentSettings settings;
    settings.weather            = {true, true, true, true, true};
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
    settings.values.fog.color                                                             = {0, 1, 0};
    settings.values.fog.baseHeight                                                        = 0.f;
    settings.values.fog.scaleHeight                                                       = 1.e6f;
    settings.values.fog.maxDistance                                                       = 10.f;
    WeatherSnapshot snapshot;
    snapshot.stamp            = {Uuid::Create(), 1, 2, 3, 4};
    snapshot.state.extinction = 1.f;
    frozen                    = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 100));
    snapshot.state.extinction = 0.f;
    Render(settings, true);
    Pixel(4, 4, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});
}

TEST_P(EnvironmentNativeTest, ClearDepthReceivesSkyWithoutFog)
{
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0.2f, 0.4f, 0.8f};
    Render(settings, false);
    Pixel(4, 4, {51, 102, 204});
}

TEST_P(EnvironmentNativeTest, SkyIsLinearBeforeExistingHdrTonemap)
{
    hdr = true;
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {1, 1, 1};
    Render(settings, false);
    Pixel(4, 4, {188, 188, 188});
}

TEST_P(EnvironmentNativeTest, PerspectiveDepthReconstructsWorldDistance)
{
    viewCamera.projection = Matrix4{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 10.f / 9.9f, 1}, {0, 0, -1.f / 9.9f, 0}};
    EnvironmentSettings settings;
    settings.values.fog.color       = {0, 1, 0};
    settings.values.fog.extinction  = 1.f;
    settings.values.fog.baseHeight  = 0.f;
    settings.values.fog.scaleHeight = 1.e6f;
    Render(settings, true);
    Pixel(4, 4, {153, 102, 0});
}

TEST_P(EnvironmentNativeTest, ViewsKeepSeparateSettingsAndFeatureRetiresAfterGpuUse)
{
    secondOutput = true;
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {1, 0, 0};
    Render(settings, false);
    Pixel(4, 4, {255, 0, 0});
    Pixel(4, 4, {0, 0, 255}, {1, 1});
    events.clear();
    auto packet      = std::make_unique<FramePacket>();
    packet->sequence = 2;
    packet->featureCommands.push_back(RetireSceneExtension{{10, 1}, {63, 1}});
    packet->readbacks = {{0, 1}};
    ASSERT_EQ(renderer->TrySubmit(packet).status, PacketSubmitStatus::ACCEPTED);
    ASSERT_TRUE(Until([&] { return (Find<FrameCompleted>() && Find<RenderFeatureRetired>() && Pixels({0, 1})) || Find<RendererFailure>(); }));
    ASSERT_FALSE(Find<RendererFailure>());
    ASSERT_TRUE(Find<RenderFeatureRetired>());
    EXPECT_EQ(Find<RenderFeatureRetired>()->feature, (RenderFeatureId{10, 1}));
    Pixel(4, 4, {0, 0, 0});
}

TEST_P(EnvironmentNativeTest, CloudLayerIsVisibleAgainstUpwardSky)
{
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
    settings.values.clouds.coverage                                                       = 1.f;
    settings.values.clouds.edge                                                           = 0.001f;
    settings.values.clouds.color                                                          = {1, 1, 1};
    Render(settings, false);
    Pixel(4, 4, {255, 255, 255});
}

#if WEATHER_TEST_PARTICLE
TEST_P(EnvironmentNativeTest, AlphaSpritesReceiveMediumAtTheirOwnDepth)
{
    EnvironmentSettings settings;
    settings.values.fog.extinction  = 1.f;
    settings.values.fog.baseHeight  = 0.f;
    settings.values.fog.scaleHeight = 1.e6f;
    settings.values.fog.color       = {0, 1, 0};
    settings.values.fog.maxDistance = 10.f;
    Render(settings, true, 0);
    Pixel(4, 4, {177, 78, 0});
}
TEST_P(EnvironmentNativeTest, PremultipliedSpritesScaleScatteringByAlpha)
{
    EnvironmentSettings settings;
    settings.values.fog.extinction  = 1.f;
    settings.values.fog.baseHeight  = 0.f;
    settings.values.fog.scaleHeight = 1.e6f;
    settings.values.fog.color       = {0, 1, 0};
    settings.values.fog.maxDistance = 10.f;
    Render(settings, true, 1);
    Pixel(4, 4, {177, 78, 0});
}
TEST_P(EnvironmentNativeTest, AdditiveSpritesExtinguishWithoutAddingFogAgain)
{
    EnvironmentSettings settings;
    settings.values.fog.extinction  = 1.f;
    settings.values.fog.baseHeight  = 0.f;
    settings.values.fog.scaleHeight = 1.e6f;
    settings.values.fog.color       = {0, 1, 0};
    settings.values.fog.maxDistance = 10.f;
    Render(settings, true, 2);
    Pixel(4, 4, {254, 100, 0});
}
#endif

TEST_P(EnvironmentNativeTest, PhysicalFogMatchesHomogeneousTransportAndClipsAtDepth)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0.f;
    v.physical.fogAlbedo         = 1.f;
    v.physical.ambient           = 1.f;
    v.fog.extinction             = 1.f;
    v.fog.baseHeight             = 0.f;
    v.fog.scaleHeight            = 1.e6f;
    v.fog.color                  = {0, 1, 0};
    v.fog.maxDistance            = 10.f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    Render(settings, true);
    Pixel(4, 4, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});
}
TEST_P(EnvironmentNativeTest, PhysicalClearMediumPreservesSceneAndUsesPhysicalBackground)
{
    EnvironmentSettings settings;
    settings.values.physical.steps             = 8;
    settings.values.physical.atmosphereDensity = 0.f;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0.2f, 0.4f, 0.8f};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    Pixel(4, 4, {255, 0, 0});
    Pixel(0, 0, {0, 0, 0});
    double elapsed = 0;
    for (const uint32_t path : {0u, 1u}) {
        referenceMedium = path;
        for (const float density : {1.e-8f, 0.f}) {
            settings.values.physical.atmosphereDensity = density;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
            Pixel(4, 4, {255, 0, 0});
            Pixel(0, 0, {0, 0, 0});
        }
    }
    settings.values.physical.steps = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {255, 0, 0});
    Pixel(0, 0, {51, 102, 204});
}

TEST_P(EnvironmentNativeTest, PhysicalVacuumMatchesUnlitSkyEnvironment)
{
    outputExtent   = {32, 32};
    infiniteGround = litGround = productionGround = true;
    groundGrid                                    = false;
    groundTint                                    = {1, 1, 1, 1};
    SetLandscapeCamera(10.f);
    EnvironmentSettings settings;
    settings.values.physical.steps             = 8;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.physical.ambient           = 0;
    settings.celestial.sunIntensity = settings.celestial.moonIntensity = 0;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0.2f, 0.4f, 0.8f};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    Pixel(16, 4, {0, 0, 0});
    Pixel(16, 28, {0, 0, 0});
    referenceMedium = 0;
    double elapsed  = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(16, 4, {0, 0, 0});
    Pixel(16, 28, {0, 0, 0});
    settings.values.physical.atmosphereDensity = 1;
    settings.celestial.enabled                 = true;
    settings.celestial.sunIntensity            = 5;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto &lit = Pixels({0, 1})->bytes;
    EXPECT_GT(lit[(4 * 32 + 16) * 4] + lit[(4 * 32 + 16) * 4 + 1] + lit[(4 * 32 + 16) * 4 + 2], 0);
    EXPECT_GT(lit[(28 * 32 + 16) * 4] + lit[(28 * 32 + 16) * 4 + 1] + lit[(28 * 32 + 16) * 4 + 2], 0);
}
TEST_P(EnvironmentNativeTest, PhysicalAtmosphereProducesDaylightScattering)
{
    EnvironmentSettings settings;
    settings.values.physical.steps  = 48;
    settings.celestial.enabled      = true;
    settings.celestial.latitude     = 45.f;
    settings.celestial.sunIntensity = 5.f;
    viewCamera.view                 = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    Render(settings, false);
    const auto *pixels = Pixels({0, 1});
    ASSERT_TRUE(pixels);
    const auto i = (4 * 8 + 4) * 4;
    EXPECT_GT(pixels->bytes[i + 2], pixels->bytes[i]);
    EXPECT_GT(pixels->bytes[i + 2], 10u);
}

TEST_P(EnvironmentNativeTest, AtmosphereIncidentLutRejectsUnlitAndNonScatteringMedia)
{
    hdr                 = true;
    referenceMedium     = 0;
    exposureMode        = RenderExposureMode::EV100;
    lensTransmittance   = 0.78f;
    mediumLightingProbe = MediumLightingProbeInput{{0, 0, 0, 10}, 0};
    EnvironmentSettings settings;
    auto               &physical = settings.values.physical;
    physical.steps               = 32;
    physical.ambient             = 0;
    physical.rayleigh            = {};
    physical.mieScattering = physical.mieAbsorption = 0;
    settings.celestial.enabled                      = true;
    settings.celestial.unit                         = CelestialLightUnit::LUX;
    settings.celestial.latitude                     = 0;
    settings.celestial.sunColor                     = {1, 1, 1};
    settings.celestial.sunIntensity                 = 1;
    settings.celestial.moonIntensity                = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto checkBlack = [&] {
        const auto &bytes = Pixels({0, 1})->bytes;
        for (size_t channel = 0; channel < 3; ++channel)
            EXPECT_EQ(bytes[(4 * 8 + 4) * 4 + channel], 0u);
    };
    checkBlack();
    double elapsed         = 0;
    physical.mieAbsorption = 0.001f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    checkBlack();
    physical.mieAbsorption          = 0;
    physical.rayleigh               = {0.00001f, 0.00001f, 0.00001f};
    settings.celestial.sunIntensity = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    checkBlack();
    settings.celestial.sunIntensity = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto illuminated = Pixels({0, 1})->bytes;
    EXPECT_GT(illuminated[(4 * 8 + 4) * 4], 10u);
    for (const float height : {-1.f, physical.atmosphereHeight + 1.f}) {
        mediumLightingProbe->positionScale.y = height;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        checkBlack();
    }
    mediumLightingProbe->positionScale.y = 0;
    atmosphereMultipleScattering         = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    atmosphereMultipleScattering = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(illuminated, 0));
}

TEST_P(EnvironmentNativeTest, AtmosphereIncidentLutMatchesIndependentGroundZenithReference)
{
    hdr                 = true;
    referenceMedium     = 0;
    mediumLightingProbe = MediumLightingProbeInput{{0, 0, 0, 10}, 0};
    EnvironmentSettings settings;
    auto               &physical     = settings.values.physical;
    physical.steps                   = 32;
    physical.ambient                 = 0;
    physical.rayleigh                = {0.0000058f, 0.0000135f, 0.0000331f};
    physical.rayleighHeight          = 8000;
    physical.mieScattering           = 0.000003f;
    physical.mieAbsorption           = 0.000001f;
    physical.mieHeight               = 1200;
    physical.planetRadius            = 6360000;
    physical.atmosphereHeight        = 80000;
    settings.celestial.enabled       = true;
    settings.celestial.unit          = CelestialLightUnit::LUX;
    settings.celestial.latitude      = 0;
    settings.celestial.sunColor      = {1, 1, 1};
    settings.celestial.sunIntensity  = 10000;
    settings.celestial.moonIntensity = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    // Independent double-precision angular/path quadrature at the LUT's ground/zenith endpoint.
    const std::array reference{0.006618023339434227, 0.012494312963692215, 0.022177193965442252};
    const auto      &bytes = Pixels({0, 1})->bytes;
    for (size_t channel = 0; channel < reference.size(); ++channel) {
        const auto code = bytes[(4 * 8 + 4) * 4 + channel];
        ASSERT_GT(code, 1u);
        ASSERT_LT(code, 254u);
        const double actual       = ExposedLinearFromReinhardByte(code);
        const double quantization = std::max(ExposedLinearFromReinhardByte(code + 1) - actual, actual - ExposedLinearFromReinhardByte(code - 1));
        const double expected     = reference[channel] * 10;
        EXPECT_NEAR(actual, expected, expected * 0.02 + quantization);
    }
}

TEST_P(EnvironmentNativeTest, AtmosphereIncidentLutTracksLightsHeightAndDensity)
{
    hdr                 = true;
    referenceMedium     = 0;
    exposureMode        = RenderExposureMode::EV100;
    exposure            = 10;
    lensTransmittance   = 0.78f;
    mediumLightingProbe = MediumLightingProbeInput{{0, 0, 0, 10}, 0};
    EnvironmentSettings settings;
    settings.values.physical.steps   = 32;
    settings.values.physical.ambient = 0;
    settings.celestial.enabled       = true;
    settings.celestial.unit          = CelestialLightUnit::LUX;
    settings.celestial.latitude      = 0;
    settings.celestial.sunColor = settings.celestial.moonColor = {1, 1, 1};
    settings.celestial.sunIntensity                            = 1024;
    settings.celestial.moonIntensity                           = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto original = Pixels({0, 1})->bytes;
    const auto center   = (4 * 8 + 4) * 4;
    ASSERT_GT(original[center], 10u);
    ASSERT_LT(original[center + 2], 240u);
    double elapsed                  = 0;
    settings.celestial.sunIntensity = 2048;
    exposure                        = 11;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 1));
    exposure                         = 10;
    settings.celestial.hour          = 0;
    settings.celestial.sunIntensity  = 0;
    settings.celestial.moonIntensity = 1024;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 1));
    settings.celestial.hour                    = 12;
    settings.celestial.sunIntensity            = 1024;
    settings.celestial.moonIntensity           = 0;
    settings.values.physical.atmosphereDensity = 2;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_NE(Pixels({0, 1})->bytes, original);
    settings.values.physical.atmosphereDensity = 1;
    mediumLightingProbe->positionScale.y       = 40000;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_NE(Pixels({0, 1})->bytes, original);
    mediumLightingProbe->positionScale.y = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 0));
}

TEST_P(EnvironmentNativeTest, AtmosphereMultipleScatteringSourceHasQuadraticThinLimit)
{
    hdr                 = true;
    referenceMedium     = 0;
    exposureMode        = RenderExposureMode::EV100;
    lensTransmittance   = 0.78f;
    mediumLightingProbe = MediumLightingProbeInput{{0, 0, 0, 1.e9f}, 1};
    EnvironmentSettings settings;
    auto               &physical = settings.values.physical;
    physical.steps               = 32;
    physical.ambient             = 0;
    physical.planetRadius        = 100000;
    physical.atmosphereHeight    = 1000;
    physical.rayleighHeight      = 100000;
    physical.rayleigh            = {0.000001f, 0.000001f, 0.000001f};
    physical.mieScattering = physical.mieAbsorption = 0;
    settings.celestial.enabled                      = true;
    settings.celestial.unit                         = CelestialLightUnit::LUX;
    settings.celestial.latitude                     = 0;
    settings.celestial.sunColor                     = {1, 1, 1};
    settings.celestial.sunIntensity                 = 1;
    settings.celestial.moonIntensity                = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto full = Pixels({0, 1})->bytes[(4 * 8 + 4) * 4];
    ASSERT_GT(full, 30u);
    ASSERT_LT(full, 240u);
    physical.atmosphereDensity = 0.5f;
    double elapsed             = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto half = Pixels({0, 1})->bytes[(4 * 8 + 4) * 4];
    ASSERT_GT(half, 8u);
    ASSERT_LT(half, full);
    // The incident field is first order; scattering it again must vanish quadratically.
    const double ratio = ExposedLinearFromReinhardByte(full) / ExposedLinearFromReinhardByte(half);
    EXPECT_NEAR(ratio, 4.0, 0.45);
}

TEST_P(EnvironmentNativeTest, CloudScatteringLookupMatchesIndependentNumericalAnchors)
{
    auto settings       = CloudLightingProbeSettings();
    mediumLightingProbe = MediumLightingProbeInput{{0, 2000, 0, 1}, 20};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    struct Anchor {
        uint32_t mode;
        float    optical, cosine, albedo, g;
        double   expected;
    };
    // CPU angular/optical quadrature; texel endpoints avoid blending error in these shader ABI checks.
    const std::array anchors{Anchor{4, 0, 1, .99f, .7f, 1.2841775789695702},
                             Anchor{4, 0, 0, .99f, .7f, 7.466418181799083},
                             Anchor{4, 3.967508076735541f, 1, .99f, .7f, .9405958248451349},
                             Anchor{4, 15.24157902758726f, 0, .99f, .7f, 1.0323741142561262},
                             Anchor{4, 15.24157902758726f, 1, 1, 0, .9553264445334144},
                             Anchor{4, 3.967508076735541f, -1, 0, .7f, 0},
                             Anchor{5, 0, 1, .99f, .7f, .9158512289537782},
                             Anchor{5, 0, 0, .99f, .7f, .5},
                             Anchor{5, 3.967508076735541f, 1, .99f, .7f, .009580568968794568},
                             Anchor{5, 15.24157902758726f, 0, .99f, .7f, 2.4484322339773584e-9},
                             Anchor{6, 0, 1, .99f, .7f, .7862884588153046}};
    for (const auto &anchor : anchors) {
        SCOPED_TRACE(testing::Message() << "mode=" << anchor.mode << " optical=" << anchor.optical << " cosine=" << anchor.cosine);
        mediumLightingProbe->mode                = anchor.mode + 16;
        mediumLightingProbe->opticalView         = {anchor.optical, 0, anchor.cosine, 0};
        settings.values.physical.cloudAlbedo     = anchor.albedo;
        settings.values.physical.cloudAnisotropy = anchor.g;
        double elapsed                           = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto &bytes = Pixels({0, 1})->bytes;
        ASSERT_EQ(Pixels({0, 1})->format, PixelFormat::RGBA8_UNORM);
        ASSERT_GE(bytes.size(), 12u);
        for (size_t channel = 0; channel < 3; ++channel) {
            const float actual = DecodeProbeFloat(bytes.data() + channel * 4);
            ASSERT_TRUE(std::isfinite(actual));
            EXPECT_NEAR(actual, anchor.expected, (anchor.mode == 5 ? 2.e-11 : 2.e-5) + anchor.expected * .002);
        }
    }
}

TEST_P(EnvironmentNativeTest, CloudVerticalOpticalDepthStopsAtGroundAndPreservesThickColumns)
{
    auto settings       = CloudLightingProbeSettings();
    mediumLightingProbe = MediumLightingProbeInput{{0, 2000, 0, 1}, 23};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    struct Column {
        float   base, thickness, extinction, height;
        Vector3 expected;
    };
    const std::array columns{Column{-1000, 2000, .002f, 500, {.6000163f, 1, 0}}, Column{1500, 1000, .16f, 1700, {112, 20, 0}},
                             Column{1500, 1000, .16f, 2300, {16, 116, 0}}, Column{1500, 1000, .2f, 1700, {140, 25, 0}}};
    for (const auto &column : columns) {
        settings.values.clouds.height            = column.base;
        settings.values.physical.cloudThickness  = column.thickness;
        settings.values.physical.cloudExtinction = column.extinction;
        mediumLightingProbe->positionScale.y     = column.height;
        double elapsed                           = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto &bytes = Pixels({0, 1})->bytes;
        ASSERT_EQ(Pixels({0, 1})->format, PixelFormat::RGBA8_UNORM);
        ASSERT_GE(bytes.size(), 12u);
        const std::array expected{column.expected.x, column.expected.y};
        for (size_t channel = 0; channel < expected.size(); ++channel)
            EXPECT_NEAR(DecodeProbeFloat(bytes.data() + channel * 4), expected[channel], .0001 + expected[channel] * .0001);
    }
}

TEST_P(EnvironmentNativeTest, CloudAzimuthRedistributionPreservesRingEnergy)
{
    outputExtent                 = {192, 1};
    auto settings                = CloudLightingProbeSettings();
    settings.values.clouds.color = {1, .5f, .1f};
    mediumLightingProbe          = MediumLightingProbeInput{{0, 2000, 0, 1}, 24, {1.65f, .819152f, .325f, 0}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    struct Sample {
        float optical, lightCosine, viewCosine, g;
        bool  isotropic;
    };
    const std::array samples{Sample{1.65f, .819152f, .325f, .7f, false}, Sample{1.65f, -.819152f, -.325f, .7f, false},
                             Sample{1.65f, .819152f, .325f, 0, true}, Sample{1.65f, 1, .325f, .7f, true}, Sample{16, .01f, .01f, .95f, false}};
    for (const auto &sample : samples) {
        SCOPED_TRACE(testing::Message() << sample.optical << ":" << sample.lightCosine << ":" << sample.g);
        mediumLightingProbe->opticalView         = {sample.optical, sample.lightCosine, sample.viewCosine, 0};
        settings.values.physical.cloudAnisotropy = sample.g;
        double elapsed                           = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto *read = Pixels({0, 1});
        ASSERT_TRUE(read);
        ASSERT_EQ(read->format, PixelFormat::RGBA8_UNORM);
        ASSERT_GE(read->bytes.size(), 192u * 4);
        for (size_t channel = 0; channel < 3; ++channel) {
            double integral = 0;
            for (size_t angle = 0; angle < 64; ++angle) {
                const float value = DecodeProbeFloat(read->bytes.data() + (angle * 3 + channel) * 4);
                ASSERT_TRUE(std::isfinite(value));
                EXPECT_GT(value, 0);
                EXPECT_LE(value, 7.0001f);
                if (sample.isotropic)
                    EXPECT_NEAR(value, 1, .00001);
                integral += value / 64.0;
            }
            EXPECT_NEAR(integral, 1, .00002);
        }
    }
}

TEST_P(EnvironmentNativeTest, CloudMultipleScatteringTracksLightsAlbedoAndViewSwitch)
{
    hdr                 = true;
    auto settings       = CloudLightingProbeSettings();
    mediumLightingProbe = MediumLightingProbeInput{{0, 2000, 0, 1000}, 2, {1, 1, 1, 0}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto original = Pixels({0, 1})->bytes;
    const auto center   = (4 * 8 + 4) * 4;
    ASSERT_GT(original[center], 20u);
    ASSERT_LT(original[center], 240u);
    double     elapsed    = 0;
    const auto checkBlack = [&] {
        for (size_t channel = 0; channel < 3; ++channel)
            EXPECT_EQ(Pixels({0, 1})->bytes[center + channel], 0u);
    };
    cloudMultipleScattering = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    checkBlack();
    cloudMultipleScattering              = 1;
    settings.values.physical.cloudAlbedo = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    checkBlack();
    settings.values.physical.cloudAlbedo = .99f;
    settings.celestial.sunIntensity      = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    checkBlack();
    settings.celestial.sunIntensity = 20000;
    exposure                        = -1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 1));
    exposure                         = 0;
    settings.celestial.hour          = 0;
    settings.celestial.sunIntensity  = 0;
    settings.celestial.moonIntensity = 10000;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 1));
    settings.celestial.hour          = 12;
    settings.celestial.sunIntensity  = 10000;
    settings.celestial.moonIntensity = 0;
    settings.values.clouds.color     = {1, .5f, 0};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto &colored = Pixels({0, 1})->bytes;
    EXPECT_GT(colored[center], colored[center + 1]);
    EXPECT_GT(colored[center + 1], 0u);
    EXPECT_EQ(colored[center + 2], 0u);
    settings.values.clouds.color = {1, 1, 1};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 0));
}

TEST_P(EnvironmentNativeTest, CloudMultipleScatteringSourceHasFiniteRayQuadraticThinLimit)
{
    hdr                                      = true;
    auto settings                            = CloudLightingProbeSettings();
    settings.values.physical.cloudExtinction = 1.e-10f;
    mediumLightingProbe                      = MediumLightingProbeInput{{0, 2000, 0, 1.e16f}, 2, {5.e-8f, 5.e-8f, 1, 0}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto full = Pixels({0, 1})->bytes[(4 * 8 + 4) * 4];
    ASSERT_GT(full, 15u);
    ASSERT_LT(full, 240u);
    settings.values.physical.cloudExtinction *= .5f;
    mediumLightingProbe->opticalView.x *= .5f;
    mediumLightingProbe->opticalView.y *= .5f;
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto half = Pixels({0, 1})->bytes[(4 * 8 + 4) * 4];
    ASSERT_GT(half, 3u);
    ASSERT_LT(half, full);
    EXPECT_NEAR(ExposedLinearFromReinhardByte(full) / ExposedLinearFromReinhardByte(half), 4.0, .35);
}

TEST_P(EnvironmentNativeTest, CloudGroundReflectionMatchesLambertLimitAndCloudShadow)
{
    hdr                                      = true;
    referenceMedium                          = 1;
    cloudMultipleScattering                  = 0;
    groundAlbedo                             = {.18f, .18f, .18f};
    auto settings                            = CloudLightingProbeSettings();
    settings.values.physical.cloudAnisotropy = 0;
    settings.values.physical.cloudExtinction = 1.e-8f;
    mediumLightingProbe                      = MediumLightingProbeInput{{0, 1500, 0, 10}, 3, {0, 0, 1, 0}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto original = Pixels({0, 1})->bytes;
    const auto center   = (4 * 8 + 4) * 4;
    const auto code     = original[center];
    ASSERT_GT(code, 10u);
    ASSERT_LT(code, 240u);
    const double actual       = ExposedLinearFromReinhardByte(code);
    const double quantization = ExposedLinearFromReinhardByte(code + 1) - actual;
    EXPECT_NEAR(actual, 10.0 * .18 / (2.0 * 3.141592653589793), quantization + .001);
    double elapsed                           = 0;
    settings.values.physical.cloudExtinction = .001f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto shadow = Pixels({0, 1})->bytes[center];
    ASSERT_GT(shadow, 1u);
    EXPECT_LT(shadow, code);
    // The coverage-one cloud profile integrates to .825 of its layer thickness.
    EXPECT_NEAR(ExposedLinearFromReinhardByte(shadow) / actual, std::exp(-.825), .025);
    settings.values.physical.cloudExtinction = 1.e-8f;
    mediumLightingProbe->opticalView.y       = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_LT(Pixels({0, 1})->bytes[center], shadow);
    mediumLightingProbe->opticalView.y = 0;
    settings.celestial.sunIntensity    = 0;
    settings.celestial.moonIntensity   = 10000;
    settings.celestial.hour            = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 1));
    groundAlbedo = {};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes[center], 0u);
    groundAlbedo                     = {.18f, .18f, .18f};
    settings.celestial.moonIntensity = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes[center], 0u);
}

TEST_P(EnvironmentNativeTest, CloudScatteringAndGroundControlsReachProductionTransport)
{
    hdr                                      = true;
    cloudMultipleScattering                  = 0;
    auto settings                            = CloudLightingProbeSettings();
    settings.values.physical.cloudAnisotropy = 0;
    settings.celestial.latitude              = 45;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto single = Pixels({0, 1})->bytes;
    const auto center = (4 * 8 + 4) * 4;
    ASSERT_LT(single[center], 240u);
    cloudMultipleScattering = 1;
    double elapsed          = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto multiple = Pixels({0, 1})->bytes;
    ASSERT_LT(multiple[center], 240u);
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_GT(multiple[center + channel], single[center + channel]);
    groundAlbedo = {.8f, .8f, .8f};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_GT(Pixels({0, 1})->bytes[center + channel], multiple[center + channel]);
    cloudMultipleScattering = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_GT(Pixels({0, 1})->bytes[center + channel], single[center + channel]);
    groundAlbedo = {};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(single, 0));
}

TEST_P(EnvironmentNativeTest, VolumeCloudLayerIsVisibleFromBelow)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0.f;
    v.physical.cloudThickness    = 2.f;
    v.physical.cloudExtinction   = 1.f;
    v.clouds.color               = {1, 1, 1};
    v.physical.cloudAlbedo       = 1.f;
    v.physical.ambient           = 1.f;
    v.clouds.height              = 2.f;
    v.clouds.coverage            = 1.f;
    v.fog.maxDistance            = 10.f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    viewCamera.view                             = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    Render(settings, false);
    const auto *pixels = Pixels({0, 1});
    ASSERT_TRUE(pixels);
    EXPECT_GT(pixels->bytes[(4 * 8 + 4) * 4], 150u);
    EXPECT_NEAR(pixels->bytes[(4 * 8 + 4) * 4 + 2], pixels->bytes[(4 * 8 + 4) * 4], 1);
}
TEST_P(EnvironmentNativeTest, VolumeCloudLayerSupportsInsideCamera)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0.f;
    v.physical.cloudThickness    = 4.f;
    v.physical.cloudExtinction   = 1.f;
    v.clouds.color               = {1, 1, 1};
    v.physical.cloudAlbedo       = 1.f;
    v.physical.ambient           = 1.f;
    v.clouds.height              = -2.f;
    v.clouds.coverage            = 1.f;
    v.fog.maxDistance            = 10.f;
    Render(settings, true);
    Pixel(4, 4, {255, 100, 100});
}
#if WEATHER_TEST_PARTICLE
TEST_P(EnvironmentNativeTest, PhysicalMediumAlphaSpritesMatchTheirOwnDepth)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 16;
    v.physical.atmosphereDensity = 0.f;
    v.physical.fogAlbedo         = 1.f;
    v.physical.ambient           = 1.f;
    v.fog.extinction             = 1.f;
    v.fog.baseHeight             = 0.f;
    v.fog.scaleHeight            = 1.e6f;
    v.fog.color                  = {0, 1, 0};
    v.fog.maxDistance            = 10.f;
    Render(settings, true, 0);
    Pixel(4, 4, {177, 78, 0});
    referenceMedium  = 0;
    profileParticles = true;
    double elapsed   = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {177, 78, 0});
}
TEST_P(EnvironmentNativeTest, PhysicalMediumPremultipliedSpritesMatchTheirOwnDepth)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 16;
    v.physical.atmosphereDensity = 0.f;
    v.physical.fogAlbedo         = 1.f;
    v.physical.ambient           = 1.f;
    v.fog.extinction             = 1.f;
    v.fog.baseHeight             = 0.f;
    v.fog.scaleHeight            = 1.e6f;
    v.fog.color                  = {0, 1, 0};
    v.fog.maxDistance            = 10.f;
    Render(settings, true, 1);
    Pixel(4, 4, {177, 78, 0});
    referenceMedium  = 0;
    profileParticles = true;
    double elapsed   = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {177, 78, 0});
}
TEST_P(EnvironmentNativeTest, PhysicalMediumAdditiveSpritesDoNotRepeatScattering)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 16;
    v.physical.atmosphereDensity = 0.f;
    v.physical.fogAlbedo         = 1.f;
    v.physical.ambient           = 1.f;
    v.fog.extinction             = 1.f;
    v.fog.baseHeight             = 0.f;
    v.fog.scaleHeight            = 1.e6f;
    v.fog.color                  = {0, 1, 0};
    v.fog.maxDistance            = 10.f;
    Render(settings, true, 2);
    Pixel(4, 4, {254, 100, 0});
    referenceMedium  = 0;
    profileParticles = true;
    double elapsed   = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {254, 100, 0});
}
#endif

TEST_P(EnvironmentNativeTest, AtmosphereUsesIndependentRgbTransmittance)
{
    geometryColor = {1, 1, 1, 1};
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 100.f;
    v.physical.rayleigh          = {0.002f, 0.004f, 0.008f};
    v.physical.mieScattering = v.physical.mieAbsorption = 0.f;
    v.physical.rayleighHeight                           = 100000.f;
    // The top row is above the planet surface in both clip conventions.
    Render(settings, true);
    Pixel(4, 3, {231, 209, 171});
}
TEST_P(EnvironmentNativeTest, DenseVolumeRemainsEnergyBounded)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 8;
    v.physical.atmosphereDensity = 0.f;
    v.physical.volumetricFog     = true;
    v.physical.fogAlbedo         = 0.25f;
    v.physical.ambient           = 1.f;
    v.fog.extinction             = 1000.f;
    v.fog.baseHeight             = 0.f;
    v.fog.scaleHeight            = 1.e6f;
    v.fog.color                  = {1, 1, 1};
    Render(settings, true);
    Pixel(4, 4, {64, 64, 64});
}
TEST_P(EnvironmentNativeTest, VolumeCloudLayerIsVisibleFromAbove)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0.f;
    v.physical.cloudThickness    = 2.f;
    v.physical.cloudExtinction   = 1.f;
    v.clouds.color               = {1, 1, 1};
    v.physical.cloudAlbedo       = 1.f;
    v.physical.ambient           = 1.f;
    v.clouds.height              = 2.f;
    v.clouds.coverage            = 1.f;
    v.fog.maxDistance            = 10.f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    viewCamera.view                             = Matrix4{{1, 0, 0, 0}, {0, 0, -1, 0}, {0, 1, 0, 0}, {0, 0, 6, 1}};
    Render(settings, false);
    const auto *pixels = Pixels({0, 1});
    ASSERT_TRUE(pixels);
    EXPECT_GT(pixels->bytes[(4 * 8 + 4) * 4], 150u);
    EXPECT_NEAR(pixels->bytes[(4 * 8 + 4) * 4 + 2], pixels->bytes[(4 * 8 + 4) * 4], 1);
}

TEST_P(EnvironmentNativeTest, CloudSampleBudgetBoundaryDoesNotJump)
{
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 40;
    v.physical.atmosphereDensity = 0.f;
    v.physical.cloudThickness    = 1.99999f;
    v.physical.cloudExtinction   = 1.f;
    v.physical.cloudAlbedo       = 1.f;
    v.physical.ambient           = 0.5f;
    v.clouds.height              = 2.f;
    v.clouds.coverage            = 1.f;
    v.clouds.color               = {1, 1, 1};
    v.fog.maxDistance            = 10.f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    viewCamera.view                             = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto before         = Pixels({0, 1})->bytes;
    v.physical.cloudThickness = 2.00001f;
    double elapsed            = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes, before);
}

TEST_P(EnvironmentNativeTest, DistantCloudMatchesIntegratedVerticalProfile)
{
    outputExtent        = {3, 1};
    mediumLightingProbe = MediumLightingProbeInput{{0, 0, 0, 1}, 26, {0, 0, 1, 0}};
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0.f;
    v.physical.cloudThickness    = 1000.f;
    v.physical.cloudExtinction   = 0.0012f;
    v.physical.cloudAlbedo       = 0.f;
    v.physical.ambient           = 0.f;
    v.clouds.height              = 1500.f;
    v.clouds.coverage            = 1.f;
    v.fog.maxDistance            = 100000.f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    // The disjoint 15%/20% smoothstep edges each integrate to half their width.
    const double expected = std::exp(-0.0012 * 1000.0 * (1.0 - 0.15 / 2.0 - 0.20 / 2.0));
    EXPECT_NEAR(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), expected, 1.0 / 255.0);
}

TEST_P(EnvironmentNativeTest, CurvedCloudHorizonIsIndependentOfFogRange)
{
    outputExtent = {64, 64};
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0;
    v.physical.cloudExtinction   = 0.01f;
    v.physical.cloudAlbedo = v.physical.ambient = 1;
    v.clouds.coverage                           = 1;
    v.clouds.height                             = 1500;
    v.fog.maxDistance                           = 1000;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {1, 1, 1};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    EXPECT_GT(Pixels({0, 1})->bytes[(31 * 64 + 32) * 4], 150u);
    const auto original = Pixels({0, 1})->bytes;
    double     elapsed  = 0;
    for (float range : {10000.f, 100000.f, 1000000.f}) {
        v.fog.maxDistance = range;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        EXPECT_EQ(Pixels({0, 1})->bytes, original);
    }
}

TEST_P(EnvironmentNativeTest, CameraCloudCrossingsCutsResizeAndTimeAreReproducible)
{
    outputExtent = {64, 64};
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    settings.values.physical.steps      = 32;
    settings.values.physical.lightSteps = 4;
    settings.values.physical.ambient    = 0;
    settings.values.clouds.height       = 1500;
    settings.values.clouds.coverage     = 0.6f;
    settings.celestial.enabled          = true;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto original = Pixels({0, 1})->bytes;
    updateCamera        = true;
    double elapsed      = 0;
    for (uint32_t i = 0; i < 13; ++i) {
        SetLandscapeCamera(100.f + i * 400.f);
        viewCamera.cameraPosition.x = i * 250.f;
        viewCamera.view.v[12]       = -viewCamera.cameraPosition.x;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        Capture("motion-" + std::to_string(i));
        const auto frozen = Pixels({0, 1})->bytes;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        EXPECT_EQ(Pixels({0, 1})->bytes, frozen);
    }
    outputExtent = {96, 48};
    SetLandscapeCamera(100.f);
    settings.celestial.hour = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes.size(), 96u * 48u * 4u);
    outputExtent = {64, 64};
    SetLandscapeCamera(100.f);
    settings.celestial.hour = 12;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes, original);
}

TEST_P(EnvironmentNativeTest, InfiniteGroundClipsCloudsAndMatchesFogDistance)
{
    outputExtent   = {64, 64};
    infiniteGround = true;
    groundGrid     = false;
    groundTint     = {1, 0, 0, 1};
    SetLandscapeCamera(10.f);
    EnvironmentSettings settings;
    auto               &v        = settings.values;
    v.physical.steps             = 32;
    v.physical.atmosphereDensity = 0.f;
    v.fog.maxDistance            = 1000.f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    Pixel(32, 8, {0, 0, 0});
    Pixel(32, 56, {255, 0, 0});
    const auto clear           = Pixels({0, 1})->bytes;
    v.clouds.height            = 20.f;
    v.clouds.coverage          = 1.f;
    v.clouds.color             = {1, 1, 1};
    v.physical.cloudThickness  = 50.f;
    v.physical.cloudExtinction = 0.1f;
    v.physical.ambient         = 0.5f;
    double elapsed             = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto &cloudy = Pixels({0, 1})->bytes;
    EXPECT_GT(cloudy[(8 * 64 + 32) * 4], 30u);
    EXPECT_TRUE(std::equal(clear.begin() + 32 * 64 * 4, clear.end(), cloudy.begin() + 32 * 64 * 4));
    v.clouds.coverage    = 0.f;
    v.fog.extinction     = 0.02f;
    v.fog.baseHeight     = 0.f;
    v.fog.scaleHeight    = 1.e6f;
    v.fog.color          = {0, 1, 0};
    v.physical.fogAlbedo = 1.f;
    v.physical.ambient   = 1.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    for (const uint32_t y : {40u, 48u, 60u}) {
        const float rayX         = (2.f * 32.5f / 64.f - 1.f) / viewCamera.projection.v[0];
        const float rayY         = (1.f - 2.f * (y + 0.5f) / 64.f) / viewCamera.projection.v[5];
        const float distance     = 10.f * std::sqrt(rayX * rayX + rayY * rayY + 1.f) / -rayY;
        const float transmission = std::exp(-0.02f * distance);
        Pixel(32, y, {static_cast<int>(255.f * transmission), static_cast<int>(255.f * (1.f - transmission)), 0});
    }
}

TEST_P(EnvironmentNativeTest, CloudShadowedAirAvoidsCoherentBands)
{
    outputExtent = {1024, 576};
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    auto               &v = settings.values;
    v.physical.steps      = 96;
    v.physical.lightSteps = 16;
    v.physical.ambient    = 0.f;
    v.clouds.coverage     = 0.6f;
    v.clouds.height       = 1500.f;
    v.clouds.scale        = 3000.f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 0};
    settings.celestial.enabled                  = true;
    settings.celestial.latitude                 = 35.f;
    settings.celestial.sunIntensity             = 10.f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto &pixels    = Pixels({0, 1})->bytes;
    double      curvature = 0, energy = 0;
    // This fixed 2-5 degree elevation band excludes the finite-distance cloud cutoff.
    for (uint32_t y = 246; y < 269; ++y) {
        for (uint32_t x = 0; x < 1024; ++x) {
            const auto i = (y * 1024 + x) * 4 + 2;
            curvature += std::abs(int(pixels[i - 4096]) - 2 * int(pixels[i]) + int(pixels[i + 4096]));
            energy += pixels[i];
        }
    }
    curvature /= 23 * 1024;
    energy /= 23 * 1024;
    EXPECT_LT(curvature, 1.6) << "Coherent shadow bands in the fixed reference view";
    EXPECT_GT(energy, 5.0);
    std::cout << "WEATHER_BANDING backend=" << GetParam() << " mean_blue_curvature=" << curvature << " mean_blue=" << energy << std::endl;
}

TEST_P(EnvironmentNativeTest, PhysicalSkyUsesPlanetHorizonBelowHorizontal)
{
    EnvironmentSettings settings;
    auto               &v    = settings.values;
    v.physical.steps         = 16;
    v.physical.rayleigh      = {0, 0, 0};
    v.physical.mieScattering = 0.f;
    v.physical.mieAbsorption = 0.000001f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    const float s = std::sin(0.005f), c = std::cos(0.005f), height = 1000.f;
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, c, -s, 0}, {0, s, c, 0}, {0, -c * height, s * height, 1}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    Pixel(4, 4, {0, 0, 0});
}

TEST_P(EnvironmentNativeTest, PhysicalAtmosphereDoesNotEmitAuthoredGroundColor)
{
    outputExtent = {64, 64};
    SetLandscapeCamera(10);
    EnvironmentSettings settings;
    settings.values.physical.steps         = 8;
    settings.values.physical.rayleigh      = {};
    settings.values.physical.mieScattering = 0;
    settings.values.physical.mieAbsorption = 0.000001f;
    settings.values.physical.ambient       = 0;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    Pixel(32, 48, {0, 0, 0});
}

TEST_P(EnvironmentNativeTest, DISABLED_CloudDiagnostics)
{
    outputExtent = {1024, 576};
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    settings.values.physical.steps      = 96;
    settings.values.physical.lightSteps = 16;
    settings.values.clouds.coverage     = 0.6f;
    settings.values.clouds.height       = 1500.f;
    settings.values.clouds.scale        = 3000.f;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {1, 1, 1};
    settings.celestial.enabled                                                            = true;
    settings.celestial.latitude                                                           = 35.f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    for (const auto &profile : {"density", "uniform", "ambient", "direct", "uniform-direct", "air-cloud", "uniform-air", "long-ray", "sunset-air"}) {
        const std::string name   = profile;
        auto             &v      = settings.values;
        const bool        direct = name == "direct" || name == "uniform-direct" || name == "air-cloud" || name == "uniform-air";
        v.clouds.coverage        = name == "uniform" || name == "uniform-direct" || name == "uniform-air" ? 1.f : name == "sunset-air" ? 0.f : 0.6f;
        v.physical.cloudAlbedo   = name == "ambient" || direct ? 0.95f : 0.f;
        v.physical.ambient       = name == "ambient" ? 0.5f : 0.f;
        v.physical.atmosphereDensity    = name == "sunset-air" || name == "air-cloud" || name == "uniform-air" ? 1.f : 0.f;
        v.fog.maxDistance               = name == "long-ray" ? 200000.f : 100000.f;
        settings.celestial.sunIntensity = direct || name == "sunset-air" ? 10.f : 0.f;
        v.sky.horizon = v.sky.zenith = v.sky.ground = direct ? Vector3{0, 0, 0} : Vector3{1, 1, 1};
        settings.celestial.hour                     = name == "sunset-air" ? 17.5f : 12.f;
        double elapsed                              = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("diagnostic-" + name));
    }
}

TEST_P(EnvironmentNativeTest, DISABLED_InfiniteGround1080p)
{
    outputExtent   = {1920, 1080};
    infiniteGround = true;
    hdr            = true;
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    settings.values.physical.steps      = 32;
    settings.values.physical.lightSteps = 4;
    settings.celestial.enabled          = true;
    settings.celestial.latitude         = 35.f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    for (const auto &profile : {"clear", "clouds-low", "clouds-high", "fog", "sunset", "night"}) {
        const std::string name                 = profile;
        settings.values.physical.steps         = name == "clouds-high" ? 96u : 32u;
        settings.values.physical.lightSteps    = name == "clouds-high" ? 16u : 4u;
        settings.values.clouds.coverage        = name == "clear" ? 0.f : 0.6f;
        settings.values.clouds.height          = 1500.f;
        settings.values.clouds.scale           = 3000.f;
        settings.values.fog.extinction         = name == "fog" ? 0.0005f : 0.f;
        settings.values.fog.scaleHeight        = 300.f;
        settings.values.physical.volumetricFog = name == "fog";
        settings.values.physical.fogNoise      = name == "fog" ? 0.5f : 0.f;
        settings.celestial.hour                = name == "sunset" ? 17.5f : name == "night" ? 0.f : 12.f;
        double elapsed                         = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("plane-" + name));
    }
}

TEST_P(EnvironmentNativeTest, NeutralGrayExposureMatchesDisplayReference)
{
    hdr           = true;
    geometryColor = {0.18f, 0.18f, 0.18f, 1.f};
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0.18f, 0.18f, 0.18f};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    // Display references for linear 0.18 after Reinhard and one sRGB encode, rounded to 8 bits.
    const std::array<int, 4> reference{81, 109, 141, 173};
    for (uint32_t i = 0; i < reference.size(); ++i) {
        exposure       = static_cast<float>(i) - 1.f;
        double elapsed = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        Pixel(4, 4, {reference[i], reference[i], reference[i]});
        Pixel(0, 0, {reference[i], reference[i], reference[i]});
    }
}

TEST_P(EnvironmentNativeTest, GroundReferenceTracksSunMoonAndSkyFill)
{
    outputExtent   = {64, 64};
    infiniteGround = litGround = true;
    groundGrid                 = false;
    groundTint                 = {0.18f, 0.18f, 0.18f, 1.f};
    groundSkyRadiance          = {0.2f, 0.2f, 0.2f};
    SetLandscapeCamera(10.f);
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 0};
    settings.celestial.enabled                                                            = true;
    settings.celestial.latitude                                                           = 0.f;
    settings.celestial.sunColor = settings.celestial.moonColor = {1, 1, 1};
    settings.celestial.sunIntensity                            = 3.14159265f;
    settings.celestial.moonIntensity                           = 0.f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    Pixel(32, 48, {55, 55, 55});
    const auto initialMaterialVersion = groundMaterial.resource.revision;
    settings.celestial.hour           = 0.f;
    double elapsed                    = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {9, 9, 9});
    EXPECT_EQ(groundMaterial.resource.revision, initialMaterialVersion);
    groundSkyRadiance = {};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {0, 0, 0});
    const auto changedMaterialVersion = groundMaterial.resource.revision;
    EXPECT_GT(changedMaterialVersion, initialMaterialVersion);
    settings.celestial.moonIntensity = 3.14159265f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {46, 46, 46});
    EXPECT_EQ(groundMaterial.resource.revision, changedMaterialVersion);
}

TEST_P(EnvironmentNativeTest, DISABLED_LightingReference1080p)
{
    outputExtent   = {1920, 1080};
    infiniteGround = litGround = groundCards = hdr = true;
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    settings.values.physical.steps      = 96;
    settings.values.physical.lightSteps = 16;
    settings.values.clouds.coverage     = 0.6f;
    settings.values.clouds.height       = 1500.f;
    settings.values.clouds.scale        = 3000.f;
    settings.celestial.enabled          = true;
    settings.celestial.latitude         = 35.f;
    groundSkyRadiance                   = {0.07f, 0.085f, 0.1f};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    for (uint32_t i = 0; i < 3; ++i) {
        exposure       = static_cast<float>(i);
        double elapsed = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("lighting-exposure-" + std::to_string(i)));
    }
    exposure = 1.f;
    for (const auto &profile : {"clouds", "clear", "fog", "sunset", "night"}) {
        const std::string name   = profile;
        auto             &v      = settings.values;
        v.clouds.coverage        = name == "clear" ? 0.f : 0.6f;
        v.fog.extinction         = name == "fog" ? 0.0005f : 0.f;
        v.fog.scaleHeight        = 300.f;
        v.physical.volumetricFog = name == "fog";
        v.physical.fogNoise      = name == "fog" ? 0.5f : 0.f;
        settings.celestial.hour  = name == "sunset" ? 17.5f : name == "night" ? 0.f : 12.f;
        const auto evaluated     = EvaluateCelestial(settings.celestial, nullptr);
        ASSERT_TRUE(std::holds_alternative<CelestialFrame>(evaluated));
        const auto &celestial = std::get<CelestialFrame>(evaluated);
        // Authored diffuse reference, not a sky convolution or a multiple-scattering solution.
        v.physical.ambient = 0.35f * std::max(celestial.sunDirection.y, 0.f) + 0.001f * std::max(celestial.moonDirection.y, 0.f);
        groundSkyRadiance  = Vector3{0.7f, 0.85f, 1.f} * v.physical.ambient;
        double elapsed     = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("lighting-" + name));
    }
}

TEST_P(EnvironmentNativeTest, ProductionSurfaceSharesCelestialBeamConvention)
{
    outputExtent   = {64, 64};
    infiniteGround = litGround = productionGround = hdr = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1};
    SetLandscapeCamera(10.f);
    EnvironmentSettings settings;
    settings.values.physical.steps             = 8;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.physical.ambient           = 0;
    settings.celestial.enabled                 = true;
    settings.celestial.latitude                = 0;
    settings.celestial.sunColor = settings.celestial.moonColor = {1, 1, 1};
    settings.celestial.sunIntensity                            = 3.14159265f;
    settings.celestial.moonIntensity                           = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto daylight = Pixels({0, 1})->bytes[(48 * 64 + 32) * 4];
    EXPECT_GT(daylight, 80u);
    EXPECT_LT(daylight, 120u);
    Pixel(32, 48, {daylight, daylight, daylight});
    settings.celestial.hour = 0;
    double elapsed          = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {0, 0, 0});
    settings.celestial.moonIntensity = 3.14159265f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {daylight, daylight, daylight});
}

TEST_P(EnvironmentNativeTest, IncidentAtmosphereIgnoresCameraFogDistance)
{
    outputExtent   = {64, 64};
    infiniteGround = litGround = productionGround = true;
    groundGrid                                    = false;
    groundTint                                    = {1, 1, 1, 1};
    SetLandscapeCamera(1.f);
    EnvironmentSettings settings;
    auto               &p           = settings.values.physical;
    p.steps                         = 16;
    p.lightSteps                    = 16;
    p.rayleigh                      = {};
    p.mieScattering                 = 0;
    p.mieAbsorption                 = 0;
    p.mieHeight                     = 100000.f;
    p.atmosphereHeight              = 1000.f;
    p.ambient                       = 0;
    settings.values.fog.maxDistance = 10.f;
    settings.celestial.enabled      = true;
    settings.celestial.latitude     = 0;
    settings.celestial.sunColor     = {1, 1, 1};
    settings.celestial.sunIntensity = 3.14159265f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto clear = Pixels({0, 1})->bytes[(48 * 64 + 32) * 4];
    EXPECT_GT(clear, 100u);
    p.mieAbsorption          = 0.001f;
    const float opticalDepth = p.mieAbsorption * p.mieHeight * (1.f - std::exp(-p.atmosphereHeight / p.mieHeight));
    const int   expected     = static_cast<int>(std::lround(clear * std::exp(-opticalDepth)));
    double      elapsed      = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {expected, expected, expected});
    settings.values.fog.maxDistance = 100000.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {expected, expected, expected});
}

TEST_P(EnvironmentNativeTest, DISABLED_ProductionLighting1080p)
{
    outputExtent   = {1920, 1080};
    infiniteGround = litGround = productionGround = groundCards = hdr = true;
    exposure                                                          = 1.f;
    SetLandscapeCamera(100.f);
    EnvironmentSettings settings;
    settings.values.physical.steps      = 96;
    settings.values.physical.lightSteps = 16;
    settings.values.physical.ambient    = 0;
    settings.values.clouds.coverage     = 0.6f;
    settings.values.clouds.height       = 1500.f;
    settings.values.clouds.scale        = 3000.f;
    settings.celestial.enabled          = true;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    for (const auto &profile : {"clouds", "clear", "low", "sunset", "night"}) {
        const std::string name              = profile;
        settings.values.clouds.coverage     = name == "clear" ? 0.f : 0.6f;
        settings.values.physical.steps      = name == "low" ? 32 : 96;
        settings.values.physical.lightSteps = name == "low" ? 4 : 16;
        settings.celestial.hour             = name == "sunset" ? 17.5f : name == "night" ? 0.f : 12.f;
        double elapsed                      = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("production-" + name));
    }
}

TEST_P(EnvironmentNativeTest, PhysicalExposureCalibratesKnownLuminance)
{
    hdr                  = true;
    exposureMode         = RenderExposureMode::EV100;
    exposure             = 10.f;
    const float radiance = (1.2f * 1024.f * 0.18f) / 10000.f;
    geometryColor        = {radiance, radiance, radiance, 1.f};
    EnvironmentSettings settings;
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    Pixel(4, 4, {109, 109, 109});
    double elapsed = 0;
    exposure       = 11.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {81, 81, 81});
    exposure = 9.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {141, 141, 141});
}

TEST_P(EnvironmentNativeTest, PhysicalLensTransmittanceMatchesExposureCompensation)
{
    hdr                  = true;
    exposureMode         = RenderExposureMode::EV100;
    exposure             = 10.f;
    const float radiance = (1.2f * 1024.f * 0.18f) / 10000.f;
    geometryColor        = {radiance, radiance, radiance, 1.f};
    EnvironmentSettings settings;
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    Pixel(4, 4, {109, 109, 109});
    const auto legacy = Pixels({0, 1})->bytes;
    lensTransmittance = 0.78f;
    double elapsed    = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {117, 117, 117});
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], legacy[(4 * 8 + 4) * 4]);
    exposure += std::log2(0.78f / 0.65f);
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(legacy, 1));

    exposureMode = RenderExposureMode::RELATIVE_STOPS;
    exposure     = 0.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto relative = Pixels({0, 1})->bytes;
    lensTransmittance   = 0.65f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(relative, 0));
}

TEST_P(EnvironmentNativeTest, FilmicGrayRampMatchesDisplayReferences)
{
    hdr           = true;
    toneMap       = RenderToneMapMode::ACES_FITTED;
    geometryColor = {1, 1, 1, 1};
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    struct Sample {
        float luminance;
        int   encoded;
    };
    // Independent ACES fitted references after one sRGB encode; no exposure bias.
    const std::array<Sample, 6> samples{{{0.01f, 3}, {0.18f, 91}, {1.f, 206}, {10.f, 252}, {1024.f, 255}, {65536.f, 255}}};
    int                         previous = -1;
    for (const auto &sample : samples) {
        SCOPED_TRACE(sample.luminance);
        exposure       = std::log2(sample.luminance);
        double elapsed = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto *read = Pixels({0, 1});
        ASSERT_TRUE(read);
        const size_t center = (4 * read->extent.width + 4) * 4;
        for (size_t channel = 0; channel < 3; ++channel) {
            EXPECT_NEAR(read->bytes[center + channel], sample.encoded, 1);
            EXPECT_NEAR(read->bytes[center + channel], read->bytes[center], 1);
            EXPECT_EQ(read->bytes[channel], 0);
        }
        EXPECT_GE(read->bytes[center], previous);
        previous = read->bytes[center];
    }
    toneMap        = RenderToneMapMode::REINHARD;
    exposure       = 0.f;
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {188, 188, 188});
    Pixel(0, 0, {0, 0, 0});
}

TEST_P(EnvironmentNativeTest, CalibratedFilmicMatchesIndependentNeutralReferences)
{
    hdr           = true;
    toneMap       = RenderToneMapMode::FILMIC_CALIBRATED;
    geometryColor = {1, 1, 1, 1};
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    struct Sample {
        float value;
        int   encoded;
    };
    const std::array samples{Sample{.01f, 5},  Sample{.05f, 44}, Sample{.18f, 118},   Sample{.3f, 157},
                             Sample{1.f, 221}, Sample{3.f, 245}, Sample{65536.f, 255}};
    for (const auto &sample : samples) {
        SCOPED_TRACE(sample.value);
        exposure       = std::log2(sample.value);
        double elapsed = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        Pixel(4, 4, {sample.encoded, sample.encoded, sample.encoded});
        Pixel(0, 0, {0, 0, 0});
    }
}

TEST_P(EnvironmentNativeTest, CalibratedFilmicMatchesCapturedUeColorAnchors)
{
    hdr     = true;
    toneMap = RenderToneMapMode::FILMIC_CALIBRATED;
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    struct Anchor {
        Vector3            color;
        std::array<int, 3> encoded;
        int                tolerance;
    };
    // Actual UE 5.8 CombineLUTs readback; tolerance includes its 32-cubed interpolation and R10 quantization.
    const std::array anchors{Anchor{{.18f, .05984136f, 0}, {109, 52, 0}, 2},
                             Anchor{{1, .332452f, 0}, {233, 169, 0}, 2},
                             Anchor{{3, .997356f, 0}, {255, 229, 24}, 2},
                             Anchor{{1, 0, 0}, {237, 0, 8}, 2},
                             Anchor{{0, 1, 0}, {0, 233, 0}, 2},
                             Anchor{{0, 0, 1}, {0, 13, 222}, 7},
                             Anchor{{0, 1, 1}, {96, 224, 222}, 2},
                             Anchor{{1, 0, 1}, {242, 58, 224}, 2}};
    for (const auto &anchor : anchors) {
        SCOPED_TRACE(testing::Message() << anchor.color.x << ":" << anchor.color.y << ":" << anchor.color.z);
        settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = anchor.color;
        double elapsed                                                                        = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto *read = Pixels({0, 1});
        ASSERT_TRUE(read);
        for (size_t channel = 0; channel < 3; ++channel)
            EXPECT_NEAR(read->bytes[channel], anchor.encoded[channel], anchor.tolerance);
    }
}

TEST_P(EnvironmentNativeTest, FilmicTransformIncludesColorSpaceConversion)
{
    hdr           = true;
    toneMap       = RenderToneMapMode::ACES_FITTED;
    geometryColor = {1, 0, 0, 1};
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 1, 0};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    Pixel(4, 4, {216, 0, 9});
    Pixel(0, 0, {90, 207, 47});
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
    double elapsed                                                                        = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {216, 0, 9});
    Pixel(0, 0, {0, 0, 204});
}

TEST_P(EnvironmentNativeTest, SrgbTargetEncodesFilmicAndReinhardOnce)
{
    hdr           = true;
    outputFormat  = PixelFormat::RGBA8_SRGB;
    toneMap       = RenderToneMapMode::ACES_FITTED;
    geometryColor = {0.18f, 0.18f, 0.18f, 1.f};
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {1, 0, 0};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    ASSERT_TRUE(Pixels({0, 1}));
    EXPECT_EQ(Pixels({0, 1})->format, PixelFormat::RGBA8_SRGB);
    Pixel(4, 4, {91, 91, 91});
    Pixel(0, 0, {216, 0, 9});
    toneMap        = RenderToneMapMode::FILMIC_CALIBRATED;
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {118, 118, 118});
    Pixel(0, 0, {237, 0, 8});
    toneMap = RenderToneMapMode::REINHARD;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_TRUE(Pixels({0, 1}));
    EXPECT_EQ(Pixels({0, 1})->format, PixelFormat::RGBA8_SRGB);
    Pixel(4, 4, {109, 109, 109});
    Pixel(0, 0, {188, 0, 0});
}

TEST_P(EnvironmentNativeTest, PhysicalSolarDiskRetainsHdrEnergyAndSmallAngularRadius)
{
    outputExtent = {1, 1};
    hdr          = true;
    exposureMode = RenderExposureMode::EV100;
    exposure     = 32;
    SetLandscapeCamera(0);
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    EnvironmentSettings settings;
    settings.values.physical.steps             = 8;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.physical.ambient           = 0;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    settings.celestial.enabled                                                            = true;
    settings.celestial.unit                                                               = CelestialLightUnit::LUX;
    settings.celestial.latitude                                                           = 0;
    settings.celestial.sunColor                                                           = {1, 1, 1};
    settings.celestial.sunIntensity                                                       = 120000;
    settings.celestial.moonIntensity                                                      = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const double radius   = settings.celestial.sunRadius;
    const double exposed  = 120000.0 / (3.141592653589793 * std::sin(radius) * std::sin(radius)) / (1.2 * std::exp2(32.0));
    const double mapped   = exposed / (1.0 + exposed);
    const int    expected = static_cast<int>(std::lround(255.0 * (1.055 * std::pow(mapped, 1.0 / 2.4) - 0.055)));
    Pixel(0, 0, {expected, expected, expected});
    settings.celestial.sunRadius = 0.0001f;
    double elapsed               = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(0, 0, {255, 255, 255});
}

TEST_P(EnvironmentNativeTest, PhysicalSolarDiskRetainsHdrEnergyWithRelativeExposure)
{
    outputExtent = {1, 1};
    hdr          = true;
    exposureMode = RenderExposureMode::RELATIVE_STOPS;
    exposure     = -16;
    SetLandscapeCamera(0);
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    EnvironmentSettings settings;
    settings.values.physical.steps             = 8;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.physical.ambient           = 0;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    settings.celestial.enabled                                                            = true;
    settings.celestial.latitude                                                           = 0;
    settings.celestial.sunColor                                                           = {1, 1, 1};
    settings.celestial.moonIntensity                                                      = 0;
    const auto checkDisk                                                                  = [&](double beam) {
        const double radius   = settings.celestial.sunRadius;
        const double radiance = beam / (3.141592653589793 * std::sin(radius) * std::sin(radius));
        EXPECT_GT(radiance, 65504.0);
        const double exposed  = radiance * std::exp2(-16.0);
        const double mapped   = exposed / (1.0 + exposed);
        const int    expected = static_cast<int>(std::lround(255.0 * (1.055 * std::pow(mapped, 1.0 / 2.4) - 0.055)));
        Pixel(0, 0, {expected, expected, expected});
    };
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    checkDisk(10.0);
    settings.celestial.unit         = CelestialLightUnit::LUX;
    settings.celestial.sunIntensity = 120000;
    double elapsed                  = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    checkDisk(120000.0 / 10000.0);
}

TEST_P(EnvironmentNativeTest, PhysicalSurfaceLightExposureReciprocity)
{
    outputExtent   = {64, 64};
    infiniteGround = litGround = productionGround = hdr = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1.f};
    exposureMode                                        = RenderExposureMode::EV100;
    exposure                                            = 15.f;
    SetLandscapeCamera(10.f);
    EnvironmentSettings settings;
    settings.values.physical.steps             = 32;
    settings.values.physical.atmosphereDensity = 1;
    settings.values.physical.ambient           = 0;
    settings.celestial.enabled                 = true;
    settings.celestial.unit                    = CelestialLightUnit::LUX;
    settings.celestial.latitude                = 0;
    settings.celestial.sunColor                = {1, 1, 1};
    settings.celestial.sunIntensity            = 120000;
    settings.celestial.moonIntensity           = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto reference = Pixels({0, 1})->bytes;
    EXPECT_GT(reference[(48 * 64 + 32) * 4], 50u);
    EXPECT_LT(reference[(48 * 64 + 32) * 4], 180u);
    double elapsed = 0;
    for (const uint32_t path : {1u, 0u}) {
        SCOPED_TRACE(path);
        referenceMedium                 = path;
        settings.celestial.sunIntensity = 120000;
        exposure                        = 15;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto before = Pixels({0, 1})->bytes;
        settings.celestial.sunIntensity *= 2;
        exposure += 1;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto &after          = Pixels({0, 1})->bytes;
        uint32_t    pathDifference = 0, reciprocityDifference = 0;
        for (uint32_t y = 40; y < 60; ++y)
            for (uint32_t x = 8; x < 56; ++x)
                for (uint32_t c = 0; c < 3; ++c) {
                    const auto index      = (y * 64 + x) * 4 + c;
                    pathDifference        = std::max(pathDifference, static_cast<uint32_t>(std::abs(int(reference[index]) - int(before[index]))));
                    reciprocityDifference = std::max(reciprocityDifference, static_cast<uint32_t>(std::abs(int(before[index]) - int(after[index]))));
                }
        EXPECT_LE(pathDifference, 3u);
        EXPECT_LE(reciprocityDifference, 1u);
    }
}

TEST_P(EnvironmentNativeTest, HeightFogBackgroundCrossesPlanetAndUsesDistantSkyLighting)
{
    outputExtent        = {3, 1};
    referenceMedium     = 0;
    mediumLightingProbe = MediumLightingProbeInput{{0, 7, 0, 1}, 25, {0, 0, -1, 0}};
    EnvironmentSettings settings;
    settings.values.physical.steps   = 32;
    settings.values.physical.ambient = 0;
    settings.values.fog.extinction   = 0.002094775f;
    settings.values.fog.baseHeight   = -68.5f;
    settings.values.fog.scaleHeight  = 72.13475f;
    settings.values.fog.color        = {1, 1, 1};
    settings.celestial.enabled       = true;
    settings.celestial.unit          = CelestialLightUnit::LUX;
    settings.celestial.latitude      = 0;
    settings.celestial.sunColor      = {1, 1, 1};
    settings.celestial.sunIntensity  = 120000;
    settings.celestial.moonIntensity = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto background = Pixels({0, 1})->bytes;
    for (uint32_t channel = 0; channel < 3; ++channel)
        ASSERT_GT(DecodeProbeFloat(background.data() + channel * 4), 0.001f);
    double elapsed      = 0;
    mediumLightingProbe = MediumLightingProbeInput{{0, 6000, 0, 1}, 16};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    for (uint32_t channel = 0; channel < 3; ++channel) {
        const float ambient = DecodeProbeFloat(Pixels({0, 1})->bytes.data() + channel * 4);
        EXPECT_NEAR(DecodeProbeFloat(background.data() + channel * 4), ambient, ambient * 0.001f);
    }
    mediumLightingProbe = MediumLightingProbeInput{{0, 7, 0, 1}, 26, {5, 0, -1, 0}};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    aurora::SceneHeightFog fog;
    fog.extinction     = settings.values.fog.extinction;
    fog.baseHeight     = settings.values.fog.baseHeight;
    fog.scaleHeight    = settings.values.fog.scaleHeight;
    const float finite = DecodeProbeFloat(Pixels({0, 1})->bytes.data());
    EXPECT_NEAR(finite, aurora::HeightFogTransmittance(fog, {0, 7, 0}, {0, 2, 0}), 0.001f);
    EXPECT_GT(finite, 0.99f);
    mediumLightingProbe->opticalView.x = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_LT(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), 1e-30f);
    mediumLightingProbe->mode       = 25;
    settings.celestial.sunIntensity = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    for (uint32_t channel = 0; channel < 3; ++channel)
        EXPECT_EQ(DecodeProbeFloat(Pixels({0, 1})->bytes.data() + channel * 4), 0.f);
    settings.values.physical.atmosphereDensity = 0;
    settings.celestial.sunIntensity            = 120000;
    settings.values.fog.baseHeight             = 0;
    settings.values.fog.scaleHeight            = 1000;
    mediumLightingProbe                        = MediumLightingProbeInput{{0, 0, 0, 1}, 25, {50, 0, 0.5f, 0}};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), 0.f);
    mediumLightingProbe->opticalView.x = 1000;
    const auto   celestial             = std::get<CelestialFrame>(EvaluateCelestial(settings.celestial, 0));
    const double mu                    = std::max(0.0, double(celestial.sunDirection.x) * std::sqrt(0.75) + double(celestial.sunDirection.y) * 0.5);
    for (const auto control : {Vector2{4, 100}, Vector2{8, 250}}) {
        settings.values.fog.directionalExponent      = control.x;
        settings.values.fog.directionalStartDistance = control.y;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const double optical  = settings.values.fog.extinction * 2000.0 * (1.0 - std::exp(-0.5));
        const double phase    = std::pow(mu, control.x) / (4.0 * 3.141592653589793);
        const double expected = 120000.0 / aurora::PHYSICAL_LUMINANCE_SCALE * phase * (1.0 - std::exp(-optical * (1.0 - control.y / 1000.0)));
        EXPECT_NEAR(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), expected, expected * 0.001 + 1e-6);
    }
}

TEST_P(EnvironmentNativeTest, PhysicalHeightFogAbsorptionMatchesNumericalOpticalDepth)
{
    outputExtent   = {1, 1};
    infiniteGround = litGround = productionGround = hdr = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1};
    exposureMode                                        = RenderExposureMode::EV100;
    exposure                                            = 15;
    SetLandscapeCamera(10);
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, -1, 0}, {0, 1, 0, 0}, {0, 0, 10, 1}};
    EnvironmentSettings settings;
    settings.values.physical.steps             = 96;
    settings.values.physical.lightSteps        = 16;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.physical.ambient           = 0;
    settings.values.physical.fogAlbedo         = 0;
    settings.values.fog.color                  = {};
    settings.values.physical.fogNoise          = 0;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    settings.celestial.enabled                                                            = true;
    settings.celestial.unit                                                               = CelestialLightUnit::LUX;
    settings.celestial.latitude                                                           = 0;
    settings.celestial.sunColor                                                           = {1, 1, 1};
    settings.celestial.sunIntensity                                                       = 120000;
    settings.celestial.moonIntensity                                                      = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto clear = Pixels({0, 1})->bytes;
    for (uint32_t channel = 0; channel < 3; ++channel) {
        ASSERT_GT(clear[channel], 50u);
        ASSERT_LT(clear[channel], 220u);
    }

    const auto opticalDepth = [](const HeightFogSettings &fog, double originHeight, double directionY, double distance) {
        // Independent quadrature checks the camera integral without adding fog to the direct-light path.
        constexpr uint32_t intervals = 65536;
        const double       step      = std::min(distance, double(fog.maxDistance)) / intervals;
        double             integral  = 0;
        for (uint32_t i = 0; i < intervals; ++i) {
            const double height = originHeight + directionY * (double(i) + 0.5) * step;
            integral += std::exp(-(height - fog.baseHeight) / fog.scaleHeight);
        }
        return double(fog.extinction) * step * integral;
    };
    const auto attenuatedByte = [](uint8_t clearByte, double transmission) {
        // Undo display encoding and Reinhard before applying the Beer-Lambert radiance ratio.
        const double encoded    = double(clearByte) / 255.0;
        const double mapped     = encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
        const double exposed    = mapped / (1.0 - mapped) * transmission;
        const double attenuated = exposed / (1.0 + exposed);
        return 255.0 * (attenuated <= 0.0031308 ? attenuated * 12.92 : 1.055 * std::pow(attenuated, 1.0 / 2.4) - 0.055);
    };
    struct FogCase {
        const char *name;
        float       baseHeight, scaleHeight, extinction, maxDistance;
    };
    const std::array<FogCase, 5> cases{{{"base-above-camera", 20, 6, 0.025f, 40},
                                        {"base-between-camera-and-ground", 5, 4, 0.08f, 40},
                                        {"base-below-ground", -3, 5, 0.12f, 40},
                                        {"range-clips-camera-ray", 5, 4, 0.08f, 3},
                                        {"range-after-density-transition", 5, 4, 0.08f, 12}}};
    double                       elapsed = 0;
    for (const auto &test : cases) {
        SCOPED_TRACE(test.name);
        settings.values.fog.baseHeight  = test.baseHeight;
        settings.values.fog.scaleHeight = test.scaleHeight;
        settings.values.fog.extinction  = test.extinction;
        settings.values.fog.maxDistance = test.maxDistance;
        const auto  &fog                = settings.values.fog;
        const double transmission       = std::exp(-opticalDepth(fog, 10, -1, 10));
        ASSERT_GT(transmission, 0.01);
        ASSERT_LT(transmission, 0.95);
        std::array<uint8_t, 3> reference{};
        for (const uint32_t path : {1u, 0u}) {
            SCOPED_TRACE(path);
            referenceMedium = path;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
            const auto &pixels = Pixels({0, 1})->bytes;
            for (uint32_t channel = 0; channel < 3; ++channel) {
                SCOPED_TRACE(channel);
                EXPECT_NEAR(pixels[channel], attenuatedByte(clear[channel], transmission), 3.0);
                if (path == 1)
                    reference[channel] = pixels[channel];
                else
                    EXPECT_NEAR(pixels[channel], reference[channel], 3);
            }
        }
    }
}

TEST_P(EnvironmentNativeTest, PhysicalCloudOpticalDepthShadowsProductionGround)
{
    outputExtent   = {64, 64};
    infiniteGround = litGround = productionGround = hdr = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1};
    exposureMode                                        = RenderExposureMode::EV100;
    exposure                                            = 15;
    SetLandscapeCamera(100);
    EnvironmentSettings settings;
    settings.values.physical.steps             = 32;
    settings.values.physical.lightSteps        = 16;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.physical.ambient           = 0;
    settings.values.physical.cloudAlbedo       = 0;
    settings.values.physical.cloudThickness    = 1000;
    settings.values.physical.cloudExtinction   = 0.001f;
    settings.values.clouds.height              = 1500;
    settings.celestial.enabled                 = true;
    settings.celestial.unit                    = CelestialLightUnit::LUX;
    settings.celestial.latitude                = 0;
    settings.celestial.sunColor                = {1, 1, 1};
    settings.celestial.sunIntensity            = 120000;
    settings.celestial.moonIntensity           = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    // The second ground point is over 3 km from the view center, outside the bounded cloud cache.
    constexpr std::array<uint32_t, 2> rows{48, 33};
    std::array<std::array<int, 2>, 2> previous{};
    std::array<int, 2>                clear{};
    for (size_t point = 0; point < rows.size(); ++point) {
        clear[point] = Pixels({0, 1})->bytes[(rows[point] * 64 + 32) * 4];
        EXPECT_GT(clear[point], point == 0 ? 60 : 0);
        previous[0][point] = previous[1][point] = clear[point];
    }
    settings.values.clouds.coverage = 1;
    double elapsed                  = 0;
    for (const float extinction : {0.001f, 0.002f, 0.004f}) {
        SCOPED_TRACE(extinction);
        settings.values.physical.cloudExtinction = extinction;
        std::array<std::array<int, 3>, 2> reference{};
        for (const uint32_t path : {1u, 0u}) {
            SCOPED_TRACE(path);
            referenceMedium = path;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
            const auto &pixels = Pixels({0, 1})->bytes;
            for (size_t point = 0; point < rows.size(); ++point) {
                SCOPED_TRACE(rows[point]);
                const auto index = (rows[point] * 64 + 32) * 4;
                EXPECT_LT(pixels[index], previous[path][point]);
                EXPECT_GT(pixels[index], 0u);
                previous[path][point] = pixels[index];
                for (uint32_t channel = 0; channel < 3; ++channel)
                    if (path == 1)
                        reference[point][channel] = pixels[index + channel];
                    else
                        EXPECT_NEAR(pixels[index + channel], reference[point][channel], 3);
            }
        }
    }
    for (size_t point = 0; point < rows.size(); ++point)
        EXPECT_LT(previous[0][point], clear[point] * 0.8);
}

TEST_P(EnvironmentNativeTest, PhysicalCloudInteriorUsesRemainingOpticalDepth)
{
    outputExtent = {1, 1};
    hdr          = true;
    exposureMode = RenderExposureMode::EV100;
    exposure     = 15;
    SetLandscapeCamera(2000);
    viewCamera.view                            = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, -2000, 1}};
    auto settings                              = PhysicalProfileSettings("cloud-low");
    settings.values.physical.lightSteps        = 16;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.clouds.coverage            = 1;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    settings.celestial.moonIntensity                                                      = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    const auto reference = Pixels({0, 1})->bytes;
    EXPECT_GT(reference[0], 5u);
    EXPECT_LT(reference[0], 250u);
    referenceMedium = 0;
    double elapsed  = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 3));
}

TEST_P(EnvironmentNativeTest, DISABLED_PhysicalRealtimeComparison1080p)
{
    uint32_t selectedBackend = 3;
    ASSERT_TRUE(ReadProfileCount("WEATHER_PROFILE_BACKEND", 0, 2, selectedBackend));
    if (selectedBackend < 3 && selectedBackend != GetParam())
        GTEST_SKIP() << "Filtered by WEATHER_PROFILE_BACKEND";
    outputExtent   = {1920, 1080};
    infiniteGround = litGround = productionGround = hdr = true;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1};
    exposureMode                                        = RenderExposureMode::EV100;
    exposure                                            = 15;
    SetLandscapeCamera(100);
    viewCamera.view = Matrix4{{0, 0, -1, 0}, {0, 1, 0, 0}, {1, 0, 0, 0}, {0, -100, 0, 1}};
    ASSERT_NO_FATAL_FAILURE(Render(PhysicalProfileSettings("cloud-low"), false));
    for (const std::string_view name : {"cloud-day", "evening-sun-horizon", "fog-ground"}) {
        auto settings           = PhysicalProfileSettings(name == "fog-ground" ? "fog" : "cloud-low");
        settings.celestial.hour = name == "evening-sun-horizon" ? 17.5f : 12.f;
        for (const uint32_t path : {1u, 0u}) {
            referenceMedium = path;
            double elapsed  = 0;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
            ASSERT_NO_FATAL_FAILURE(Capture("physical-" + std::string(name) + (path ? "-reference" : "-realtime")));
        }
    }
}

TEST_P(EnvironmentNativeTest, DISABLED_PhysicalLightingReference1080p)
{
    outputExtent   = {1920, 1080};
    infiniteGround = litGround = productionGround = groundCards = referenceSpheres = hdr = true;
    groundTint                                                                           = {0.18f, 0.18f, 0.18f, 1};
    exposureMode                                                                         = RenderExposureMode::EV100;
    exposure                                                                             = 15;
    SetLandscapeCamera(10);
    EnvironmentSettings settings;
    settings.values.physical.steps      = 32;
    settings.values.physical.lightSteps = 4;
    settings.values.physical.ambient    = 0;
    settings.values.clouds.height       = 1500;
    settings.values.clouds.scale        = 3000;
    settings.celestial.enabled          = true;
    settings.celestial.unit             = CelestialLightUnit::LUX;
    settings.celestial.sunColor         = {1, 1, 1};
    settings.celestial.sunIntensity     = 120000;
    settings.celestial.moonIntensity    = 0.25f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    for (const auto &profile : {"clear", "clouds", "sunset-fixed", "sunset", "night"}) {
        const std::string name          = profile;
        settings.values.clouds.coverage = name == "clear" ? 0 : 0.6f;
        settings.celestial.hour         = name == "night" ? 0 : name.find("sunset") == 0 ? 17.5f : 12.f;
        exposure                        = name == "night" ? -2.f : name == "sunset" ? 12.f : 15.f;
        double elapsed                  = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("physical-" + name));
    }
}

TEST_P(EnvironmentNativeTest, DISABLED_PhysicalCloudCalibration1080p)
{
    uint32_t selectedBackend = 3;
    ASSERT_TRUE(ReadProfileCount("WEATHER_PROFILE_BACKEND", 0, 2, selectedBackend));
    if (selectedBackend < 3 && selectedBackend != GetParam())
        GTEST_SKIP() << "Filtered by WEATHER_PROFILE_BACKEND";
    outputExtent   = {1920, 1080};
    infiniteGround = litGround = productionGround = groundCards = referenceSpheres = hdr = true;
    groundTint                                                                           = {0.18f, 0.18f, 0.18f, 1};
    exposureMode                                                                         = RenderExposureMode::EV100;
    referenceMedium                                                                      = 0;
    exposure                                                                             = 15;
    SetLandscapeCamera(10);
    EnvironmentSettings settings;
    settings.values.physical.steps           = 32;
    settings.values.physical.lightSteps      = 4;
    settings.values.physical.ambient         = 0;
    settings.values.physical.cloudThickness  = 1000;
    settings.values.physical.cloudExtinction = 0.002f;
    settings.values.physical.cloudAnisotropy = 0.7f;
    settings.values.clouds.height            = 1500;
    settings.values.clouds.scale             = 3000;
    settings.celestial.enabled               = true;
    settings.celestial.unit                  = CelestialLightUnit::LUX;
    settings.celestial.hour                  = 12;
    settings.celestial.latitude              = 35;
    settings.celestial.declination           = 0;
    settings.celestial.sunColor              = {1, 1, 1};
    settings.celestial.sunIntensity          = 120000;
    settings.celestial.moonIntensity         = 0.25f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    struct CalibrationCase {
        const char       *name;
        float             coverage, tint, albedo, ev;
        float             lens               = 0.65f;
        RenderToneMapMode mapping            = RenderToneMapMode::REINHARD;
        uint32_t          multipleScattering = 0;
    };
    const std::array cases{CalibrationCase{"clear-ev15", 0.f, 1.f, 0.99f, 15.f},
                           CalibrationCase{"clear-ev14", 0.f, 1.f, 0.99f, 14.f},
                           CalibrationCase{"cloud-legacy-ev14", 0.6f, 0.9f, 0.95f, 14.f},
                           CalibrationCase{"cloud-white-ev14", 0.6f, 1.f, 0.99f, 14.f},
                           CalibrationCase{"cloud-white-ue-lens-ev14", 0.6f, 1.f, 0.99f, 14.f, 0.78f},
                           CalibrationCase{"cloud-white-filmic-ev14", 0.6f, 1.f, 0.99f, 14.f, 0.78f, RenderToneMapMode::ACES_FITTED},
                           CalibrationCase{"clear-filmic-ev14", 0.f, 1.f, 0.99f, 14.f, 0.78f, RenderToneMapMode::ACES_FITTED},
                           CalibrationCase{"cloud-white-multiple-filmic-ev14", 0.6f, 1.f, 0.99f, 14.f, 0.78f, RenderToneMapMode::ACES_FITTED, 1},
                           CalibrationCase{"clear-multiple-filmic-ev14", 0.f, 1.f, 0.99f, 14.f, 0.78f, RenderToneMapMode::ACES_FITTED, 1}};
    for (const auto &sample : cases) {
        settings.values.clouds.coverage      = sample.coverage;
        settings.values.clouds.color         = {sample.tint, sample.tint, sample.tint};
        settings.values.physical.cloudAlbedo = sample.albedo;
        exposure                             = sample.ev;
        lensTransmittance                    = sample.lens;
        toneMap                              = sample.mapping;
        atmosphereMultipleScattering         = sample.multipleScattering;
        double elapsed                       = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("calibration-" + std::string(sample.name)));
    }
}

TEST_P(EnvironmentNativeTest, DISABLED_UeWeatherComparison1080p)
{
    outputExtent   = {1920, 1080};
    infiniteGround = litGround = productionGround = groundCards = hdr = true;
    groundGrid                                                        = false;
    groundTint                                                        = {.18f, .18f, .18f, 1};
    exposureMode                                                      = RenderExposureMode::EV100;
    exposure                                                          = 15;
    lensTransmittance                                                 = .78f;
    toneMap                                                           = RenderToneMapMode::ACES_FITTED;
    referenceMedium                                                   = 0;
    SetLandscapeCamera(2);
    auto settings                              = CloudLightingProbeSettings();
    settings.values.physical.atmosphereDensity = 1;
    settings.values.physical.lightSteps        = 4;
    settings.celestial.latitude                = 35;
    settings.celestial.sunIntensity            = 120000;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    struct Case {
        const char *name;
        float       coverage;
        uint32_t    multipleScattering;
        float       ground;
    };
    const std::array cases{Case{"clear", 0, 1, 0},
                           Case{"cloud-single-ground-off", 1, 0, 0},
                           Case{"cloud-multiple-ground-off", 1, 1, 0},
                           Case{"cloud-multiple-ground-18", 1, 1, .18f},
                           Case{"cloud-multiple-ground-40", 1, 1, .4f},
                           Case{"cloud-broken-ground-18", .6f, 1, .18f}};
    for (const auto &sample : cases) {
        settings.values.clouds.coverage = sample.coverage;
        cloudMultipleScattering         = sample.multipleScattering;
        groundAlbedo                    = {sample.ground, sample.ground, sample.ground};
        double elapsed                  = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture("ue-compare-" + std::string(sample.name)));
        if (std::string_view(sample.name) == "cloud-multiple-ground-18") {
            toneMap = RenderToneMapMode::FILMIC_CALIBRATED;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
            ASSERT_NO_FATAL_FAILURE(Capture("ue-compare-cloud-multiple-ground-18-calibrated"));
            toneMap = RenderToneMapMode::ACES_FITTED;
        }
    }
}

TEST_P(EnvironmentNativeTest, DISABLED_PhysicalLandscape1080p)
{
    outputExtent              = {1920, 1080};
    hdr                       = true;
    constexpr float nearPlane = 0.1f, farPlane = 100000.f, focal = 1.7320508f;
    viewCamera.projection = Matrix4{{focal * 1080.f / 1920.f, 0, 0, 0},
                                    {0, focal, 0, 0},
                                    {0, 0, farPlane / (farPlane - nearPlane), 1},
                                    {0, 0, -nearPlane * farPlane / (farPlane - nearPlane), 0}};
    viewCamera.view       = RenderIdentityMatrix();
    viewCamera.view.v[13] = -100.f;
    EnvironmentSettings settings;
    settings.values.physical.steps      = 32;
    settings.values.physical.lightSteps = 4;
    settings.celestial.enabled          = true;
    settings.celestial.hour             = 12.f;
    settings.celestial.latitude         = 35.f;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    for (const auto &profile : {"clear", "clouds", "fog", "sunset", "night"}) {
        const std::string name                 = profile;
        settings.values.clouds.coverage        = name == "clear" ? 0.f : 0.6f;
        settings.values.clouds.height          = 1500.f;
        settings.values.clouds.scale           = 3000.f;
        settings.values.fog.extinction         = name == "fog" ? 0.0005f : 0.f;
        settings.values.fog.scaleHeight        = 300.f;
        settings.values.physical.volumetricFog = name == "fog";
        settings.values.physical.fogNoise      = name == "fog" ? 0.5f : 0.f;
        settings.celestial.hour                = name == "sunset" ? 6.5f : name == "night" ? 0.f : 12.f;
        double elapsed                         = 0;
        for (uint32_t i = 0; i < 2; ++i)
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, false, elapsed));
        std::array<double, 8> samples{};
        for (auto &sample : samples)
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, false, sample));
        std::sort(samples.begin(), samples.end());
        std::cout << "WEATHER_LATENCY backend=" << GetParam() << " profile=" << profile
                  << " resolution=1920x1080 steps=32 lightSteps=4 samples=8 median_ms=" << (samples[3] + samples[4]) * 0.5
                  << " max_ms=" << samples.back() << std::endl;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(Capture(name));
    }
}

INSTANTIATE_TEST_SUITE_P(Backends, EnvironmentNativeTest, testing::Values(0u, 1u, 2u));
int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

TEST_P(EnvironmentNativeTest, TsaaEmptySceneAndWeatherReactiveCoverage)
{
    hdr        = true;
    tsaa.mode  = SceneTsaaMode::TSAA;
    tsaa.debug = SceneTsaaDebug::REACTIVE;
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    ASSERT_TRUE(Pixels({0, 1}));
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
    tsaa.debug     = SceneTsaaDebug::HISTORY_WEIGHT;
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {0, 0, 0});
    weatherEnabled = false;
    tsaa.debug     = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {0, 0, 0});
}

#if WEATHER_TEST_PARTICLE
TEST_P(EnvironmentNativeTest, TsaaParticleReactiveMaskMatchesSpriteCoverage)
{
    hdr            = true;
    weatherEnabled = false;
    tsaa.mode      = SceneTsaaMode::TSAA;
    tsaa.debug     = SceneTsaaDebug::REACTIVE;
    EnvironmentSettings settings;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false, 2));
    ASSERT_TRUE(Pixels({0, 1}));
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
    Pixel(0, 0, {0, 0, 0});
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {0, 0, 0});
}
#endif

TEST_P(EnvironmentNativeTest, TsaaReverseDepthBackgroundAndParticleCoverage)
{
    hdr                         = true;
    weatherEnabled              = false;
    viewCamera.depthMode        = RenderDepthMode::REVERSE;
    viewCamera.projection.v[10] = -1;
    viewCamera.projection.v[14] = 1;
    tsaa.mode                   = SceneTsaaMode::TSAA;
    tsaa.debug                  = SceneTsaaDebug::REACTIVE;
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
#if WEATHER_TEST_PARTICLE
    ASSERT_NO_FATAL_FAILURE(Render(settings, false, 2));
#else
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
#endif
    ASSERT_TRUE(Pixels({0, 1}));
    Pixel(0, 0, {0, 0, 0});
#if WEATHER_TEST_PARTICLE
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
#endif
    weatherEnabled = true;
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, 0.0, 0.f, 60s));
    EXPECT_GT(Pixels({0, 1})->bytes[0], 150u);
    weatherEnabled = false;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(0, 0, {0, 0, 0});
    Pixel(4, 4, {0, 0, 0});
}

TEST_P(EnvironmentNativeTest, TsaaOrthographicEmptyHistoryIgnoresTranslationAndRejectsRotation)
{
    hdr            = true;
    weatherEnabled = false;
    tsaa.mode      = SceneTsaaMode::TSAA;
    tsaa.debug     = SceneTsaaDebug::HISTORY_WEIGHT;
    EnvironmentSettings settings;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    Pixel(4, 4, {0, 0, 0});
    double elapsed = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_TRUE(Pixels({0, 1}));
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
    updateCamera                = true;
    viewCamera.view.v[12]       = -100;
    viewCamera.cameraPosition.x = 100;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
    viewCamera.view.v[0]  = 0;
    viewCamera.view.v[2]  = -1;
    viewCamera.view.v[8]  = 1;
    viewCamera.view.v[10] = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {0, 0, 0});
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
}

#if WEATHER_TEST_PARTICLE
TEST_P(EnvironmentNativeTest, TsaaMovingSpriteModesRejectCoverageAndRevealBackground)
{
    outputExtent   = {32, 32};
    hdr            = true;
    weatherEnabled = false;
    stableSkyProbe = true;
    secondOutput = sharedOutputWeather = manualParticleUpdates = true;
    secondOutputTsaa                                           = SceneTsaaSettings{};
    tsaa.mode                                                  = SceneTsaaMode::TSAA;
    tsaa.debug                                                 = SceneTsaaDebug::HISTORY_WEIGHT;
    EnvironmentSettings settings;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false, 0));
    ASSERT_TRUE(profileParticleFrame);
    double elapsed = 0;
    for (const auto mode : {particle::ParticleBlendMode::ALPHA, particle::ParticleBlendMode::PREMULTIPLIED, particle::ParticleBlendMode::ADDITIVE}) {
        const std::string scenario = "moving-sprite-" + std::to_string(static_cast<uint32_t>(mode));
        SCOPED_TRACE(scenario);
        auto &emitter      = profileParticleFrame->emitters.front();
        emitter.blend      = mode;
        auto &instance     = emitter.instances.front();
        instance.position  = {-.5f, 0, .25f};
        instance.size      = .18f;
        instance.color     = {mode == particle::ParticleBlendMode::PREMULTIPLIED ? .4f : .8f, .1f, 0, .5f};
        const auto blended = [&](uint32_t x, uint32_t y) {
            const auto background = SkyProbeColor(x, y, outputExtent);
            return mode == particle::ParticleBlendMode::PREMULTIPLIED ? background * .5f + Vector3{.4f, .1f, 0}
                   : mode == particle::ParticleBlendMode::ADDITIVE    ? background + Vector3{.4f, .05f, 0}
                                                                      : background * .5f + Vector3{.4f, .05f, 0};
        };
        manualParticleUpdates = true;
        tsaa.debug            = SceneTsaaDebug::HISTORY_WEIGHT;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{7, 15}, {2, 2}}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(8, 16, blended(8, 16)));
        EXPECT_GT(Pixels({0, 1})->bytes[(2 * 32 + 2) * 4], 150u);
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "left-weight"));
        instance.position.x = .5f;
        tsaa.debug          = SceneTsaaDebug::COMPOSITE;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{5, 13}, {6, 6}}));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{23, 15}, {2, 2}}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(8, 16, SkyProbeColor(8, 16, outputExtent)));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(24, 16, blended(24, 16)));
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "moved-composite"));
        tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{23, 15}, {2, 2}}));
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "moved-weight"));
        const auto visibleParticle = Pixels({1, 1})->bytes;
        manualParticleUpdates      = false;
        tsaa.debug                 = SceneTsaaDebug::COMPOSITE;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{0, 0}, outputExtent}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, visibleParticle, {{21, 13}, {6, 6}}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(24, 16, SkyProbeColor(24, 16, outputExtent)));
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "removed-composite"));

        manualParticleUpdates = true;
        instance.color        = {.2f, 0, 0, 0};
        tsaa.debug            = SceneTsaaDebug::REACTIVE;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        if (mode == particle::ParticleBlendMode::PREMULTIPLIED)
            EXPECT_GT(Pixels({0, 1})->bytes[(16 * 32 + 24) * 4], 150u);
        else
            Pixel(24, 16, {0, 0, 0});
        const auto zeroAlphaColor =
            SkyProbeColor(24, 16, outputExtent) + (mode == particle::ParticleBlendMode::PREMULTIPLIED ? Vector3{.2f, 0, 0} : Vector3{});
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(24, 16, zeroAlphaColor));
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "zero-alpha-response"));
    }
}

TEST_P(EnvironmentNativeTest, TsaaRainSnowAtlasMotionRejectsCoverageAndClearsRemovedParticles)
{
    outputExtent   = {64, 64};
    hdr            = true;
    weatherEnabled = false;
    stableSkyProbe = true;
    secondOutput = sharedOutputWeather = manualParticleUpdates = precipitationAtlas = true;
    secondOutputTsaa                                                                = SceneTsaaSettings{};
    tsaa.mode                                                                       = SceneTsaaMode::TSAA;
    tsaa.debug                                                                      = SceneTsaaDebug::HISTORY_WEIGHT;
    EnvironmentSettings settings;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false, 0));
    ASSERT_TRUE(profileParticleFrame);
    auto &instances = profileParticleFrame->emitters.front().instances;
    instances.resize(2);
    instances[0].position = {-.5f, .5f, .25f};
    instances[1].position = {.5f, .5f, .25f};
    for (uint32_t i = 0; i < instances.size(); ++i) {
        instances[i].size     = .2f;
        instances[i].color    = {.6f, .7f, 1.f, .6f};
        instances[i].subU     = .5f * i;
        instances[i].subWidth = .5f;
    }
    constexpr const char *scenario = "rain-snow-atlas";
    double                elapsed  = 0;
    for (uint32_t frame = 0; frame < 4; ++frame) {
        const float y           = .5f - .25f * frame;
        instances[0].position.y = instances[1].position.y = y;
        instances[1].position.x                           = .5f + .025f * frame;
        tsaa.debug                                        = SceneTsaaDebug::COMPOSITE;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame / 30.0, 1.f / 30));
        const int pixelY = int((1 - y) * 32);
        const int snowX  = int((1 + instances[1].position.x) * 32);
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, pixelY, SkyProbeColor(16, pixelY, outputExtent) * .4f + Vector3{.36f, .42f, .6f}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(snowX, pixelY, SkyProbeColor(snowX, pixelY, outputExtent) * .4f + Vector3{.36f, .42f, .6f}));
        if (frame) {
            const int previousY = int((.5f + .25f * (frame - 1)) * 32);
            ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{16, previousY}, {1, 1}}));
            ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{int((1.5f + .025f * (frame - 1)) * 32), previousY}, {1, 1}}));
            ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, previousY, SkyProbeColor(16, previousY, outputExtent)));
        }
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "moving-composite"));
        tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame / 30.0, 1.f / 30));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{16, pixelY}, {1, 1}}));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{int((1 + instances[1].position.x) * 32), pixelY}, {1, 1}}));
        EXPECT_GT(Pixels({0, 1})->bytes[(2 * 64 + 2) * 4], 150u);
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "moving-weight"));
    }
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{10, 10}, {12, 12}}));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{42, 10}, {14, 12}}));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "moved-composite"));
    const auto visibleParticles = Pixels({1, 1})->bytes;
    manualParticleUpdates       = false;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, visibleParticles, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 40, SkyProbeColor(16, 40, outputExtent)));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(50, 40, SkyProbeColor(50, 40, outputExtent)));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "removed-composite"));
}
#endif

TEST_P(EnvironmentNativeTest, TsaaAnalyticSkyFogChangesRejectHistoryAndRecoverAfterRemoval)
{
    outputExtent = {32, 32};
    hdr          = true;
    secondOutput = sharedOutputWeather = true;
    secondOutputTsaa                   = SceneTsaaSettings{};
    tsaa.mode                          = SceneTsaaMode::TSAA;
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {.1f, .2f, .4f};
    constexpr const char *scenario                                                        = "analytic-sky-fog";
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{8, 8}, {16, 16}}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, settings.values.sky.horizon));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "sky-seed"));
    auto   previousWeather = Pixels({1, 1})->bytes;
    double elapsed         = 0;
    for (uint32_t frame = 0; frame < 3; ++frame) {
        settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {.4f - .1f * frame, .1f + .2f * frame, .2f};
        tsaa.debug                                                                            = SceneTsaaDebug::HISTORY_WEIGHT;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame / 30.0, 1.f / 30));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, settings.values.sky.horizon));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{8, 8}, {16, 16}}));
        previousWeather = Pixels({1, 1})->bytes;
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "sky-animation-weight"));
        tsaa.debug = SceneTsaaDebug::COMPOSITE;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame / 30.0, 1.f / 30));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{8, 8}, {16, 16}}));
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "sky-animation"));
    }
    settings.skyEnabled             = false;
    settings.values.fog.extinction  = .8f;
    settings.values.fog.maxDistance = 10;
    settings.values.fog.scaleHeight = 1.e6f;
    settings.values.fog.color       = {.2f, .8f, .1f};
    tsaa.debug                      = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, settings.values.fog.color * float(1 - std::exp(-8.0))));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{8, 8}, {16, 16}}));
    previousWeather = Pixels({1, 1})->bytes;
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "fog-abrupt-enable-weight"));
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{8, 8}, {16, 16}}));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "fog-abrupt-enable"));
    settings.values.fog.extinction = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, {}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
    Pixel(16, 16, {0, 0, 0});
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "fog-removed"));
    tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(16 * 32 + 16) * 4], 150u);
}

TEST_P(EnvironmentLookupCacheNativeTest, TsaaWindAndLightingCacheChangesStayCurrentOnly)
{
    outputExtent    = {32, 32};
    hdr             = true;
    referenceMedium = 0;
    exposureMode    = RenderExposureMode::EV100;
    exposure        = 12;
    secondOutput = sharedOutputWeather = true;
    secondOutputTsaa                   = SceneTsaaSettings{};
    tsaa.mode                          = SceneTsaaMode::TSAA;
    tsaa.debug                         = SceneTsaaDebug::HISTORY_WEIGHT;
    SetLandscapeCamera(100);
    // Keep the wind probe inside the cloud layer's angular coverage, away from the planet silhouette.
    viewCamera.view                            = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, -100, 1}};
    auto settings                              = CloudLightingProbeSettings();
    settings.values.physical.steps             = 32;
    settings.values.physical.lightSteps        = 4;
    settings.values.physical.atmosphereDensity = 1;
    settings.values.clouds.coverage            = .6f;
    // Resolve noise within each integration cell; a sub-cell scale converges to the constant filtered mean.
    settings.values.clouds.wind     = {2000, 0, 1000};
    settings.values.clouds.scale    = 5000;
    settings.celestial.sunIntensity = 120000;
    settings.celestial.hour         = 9;
    constexpr const char *scenario  = "physical-wind-cache";
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "wind-seed"));
    const auto initialWeather  = Pixels({1, 1})->bytes;
    auto       previousWeather = initialWeather;
    double     elapsed         = 0;
    for (uint32_t frame = 1; frame <= 3; ++frame) {
        SCOPED_TRACE(testing::Message() << "wind frame=" << frame);
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame * .25, .25f));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
        ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("scene.atmosphere.transmittance", 0));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
        previousWeather = Pixels({1, 1})->bytes;
        ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "wind-weight"));
    }
    EXPECT_NE(Pixels({1, 1})->bytes, initialWeather);
    // Hold transport motion fixed so each following image change requires the edited lighting inputs.
    settings.values.physical.atmosphereDensity = 1.5f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, .75, 0));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("scene.atmosphere.transmittance", 1));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
    previousWeather = Pixels({1, 1})->bytes;
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "atmosphere-density-change-weight"));
    settings.values.physical.cloudAlbedo = .8f;
    settings.values.clouds.coverage      = .95f;
    settings.celestial.sunIntensity      = 60000;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, .75, 0));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("scene.cloud.scattering", 1));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
    previousWeather = Pixels({1, 1})->bytes;
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "lighting-change-weight"));
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, .75, 0));
    {
        SCOPED_TRACE("lighting-change-composite");
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{8, 8}, {16, 16}}));
    }
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "lighting-change-composite"));
    settings.skyEnabled                        = false;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.clouds.coverage            = 0;
    tsaa.debug                                 = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
    Pixel(16, 16, {0, 0, 0}, {1, 1});
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "physical-media-removed-weight"));
    settings.values.physical.steps = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(16 * 32 + 16) * 4], 150u);
}

TEST_P(EnvironmentNativeTest, TsaaPerspectiveDirectionalSkyReprojectsTranslationAndRotation)
{
    outputExtent   = {64, 64};
    hdr            = true;
    weatherEnabled = false;
    stableSkyProbe = true;
    secondOutput = sharedOutputWeather = true;
    secondOutputTsaa                   = SceneTsaaSettings{};
    tsaa.mode                          = SceneTsaaMode::TSAA;
    SetLandscapeCamera(0);
    EnvironmentSettings   settings;
    constexpr const char *scenario = "perspective-direction-sky";
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{16, 16}, {32, 32}}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(8, 8, SkyProbeColor(8, 8, outputExtent, viewCamera.projection.v[0])));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(56, 56, SkyProbeColor(56, 56, outputExtent, viewCamera.projection.v[0])));
    const auto originalSky = Pixels({1, 1})->bytes;
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "direction-sky-seed"));
    double elapsed = 0;
    tsaa.debug     = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
    updateCamera              = true;
    viewCamera.cameraPosition = {100, 40, -25};
    viewCamera.view.v[12]     = -100;
    viewCamera.view.v[13]     = -40;
    viewCamera.view.v[14]     = 25;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, originalSky, {{16, 16}, {32, 32}}, false));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "translation-weight"));
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{16, 16}, {32, 32}}));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "translation-composite"));
    const float angle = .08f, c = std::cos(angle), s = std::sin(angle);
    viewCamera.view       = Matrix4{{c, 0, -s, 0}, {0, 1, 0, 0}, {s, 0, c, 0}, {0, 0, 0, 1}};
    const auto position   = viewCamera.cameraPosition;
    viewCamera.view.v[12] = -(c * position.x + s * position.z);
    viewCamera.view.v[13] = -position.y;
    viewCamera.view.v[14] = s * position.x - c * position.z;
    tsaa.debug            = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, originalSky, {{16, 16}, {32, 32}}));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "rotation-weight"));
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{16, 16}, {32, 32}}));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "rotation-composite"));
    const auto rotatedSky = Pixels({1, 1})->bytes;
    viewCamera.view       = Matrix4{{0, 0, -1, 0}, {0, 1, 0, 0}, {1, 0, 0, 0}, {-position.z, -position.y, position.x, 1}};
    tsaa.debug            = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{30, 30}, {4, 4}}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, rotatedSky, {{16, 16}, {32, 32}}));
    ASSERT_NO_FATAL_FAILURE(CaptureAcceptance(scenario, "outside-previous-frustum"));
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
}
