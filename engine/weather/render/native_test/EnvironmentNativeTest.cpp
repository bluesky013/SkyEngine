//
// Created on 2026/11/10.
//
#include <weather/render/EnvironmentRenderFeature.h>

#include "HostSceneFixture.h"
#include "SceneSkyProbePass.h"
#include "TsaaPass.h"
#include <algorithm>
#include <array>
#include <aurora/adaptor/ShaderCacheHost.h>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Instance.h>
#include <aurora/shader/ShaderCacheService.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderTechnique.h>
#include <bit>
#include <chrono>
#include <cmath>
#include <core/file/FileSystem.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <framework/platform/PlatformBase.h>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#if WEATHER_TEST_PARTICLE
    #include <particle/render/ParticleRenderFeature.h>
    #include <particle/render/ParticleRenderPayload.h>
#endif

using namespace sky;
using namespace sky::aurora;
using namespace sky::weather;
using namespace std::chrono_literals;

namespace {
    class WeatherNativeTestEnvironment final : public ::testing::Environment {
    public:
        static WeatherNativeTestEnvironment *Instance()
        {
            return active;
        }

        void SetUp() override
        {
            active   = this;
            previous = ShaderCompilerFactory::Get().GetCompiler();
            ShaderCompilerFactory::Get().Register(&compiler);
            platformInitialized = Platform::Get()->GetImpl() == nullptr && Platform::Get()->Init({});
            ConfigureHostDevelopmentShaderCache();
            NativeFileSystem bundle{FilePath(WEATHER_TEST_BUNDLE)};
            for (const API api : {API::VULKAN, API::DX12, API::METAL}) {
                auto loaded = LoadShaderResources(bundle, api, ShaderResourceMode::DEVELOPMENT);
                ASSERT_TRUE(std::holds_alternative<ShaderResources>(loaded)) << std::get<std::string>(loaded);
                resources[api] = std::get<ShaderResources>(std::move(loaded));
            }
        }

        void TearDown() override
        {
            LogShaderCacheSummary("WeatherNativeTest", "done");
            resources.clear();
            ShaderCacheService::Get().ShutdownLocalCache();
            if (platformInitialized) {
                Platform::Get()->Shutdown();
                platformInitialized = false;
            }
            ShaderCompilerFactory::Get().Register(previous);
            active = nullptr;
        }

        const ShaderResources &Resources(API api) const
        {
            const auto found = resources.find(api);
            return found != resources.end() ? found->second : resources.at(API::VULKAN);
        }

    private:
        static WeatherNativeTestEnvironment *active;
        ShaderCompilerSlang                  compiler;
        IShaderCompiler                     *previous            = nullptr;
        bool                                 platformInitialized = false;
        std::map<API, ShaderResources>       resources;
    };

    WeatherNativeTestEnvironment *WeatherNativeTestEnvironment::active = nullptr;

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

    EnvironmentSettings PhysicalProfileSettings(std::string_view profile)
    {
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
} // namespace

TEST(WeatherPrograms, PackagedReferenceAndRealtimeEntriesCompileForEveryTarget)
{
    ASSERT_NE(WeatherNativeTestEnvironment::Instance(), nullptr);
    for (const auto backend : {API::VULKAN, API::DX12, API::METAL}) {
        SCOPED_TRACE(static_cast<uint32_t>(backend));
        const auto &resources = WeatherNativeTestEnvironment::Instance()->Resources(backend);
        for (const char *entry : {"FSMain", "FSIntegrate", "FSResolve", "FSReactive"}) {
            SCOPED_TRACE(entry);
            ShaderTechnique technique;
            technique.vertex   = {.relativePath = "weather/Environment.slang", .entry = "VSMain"};
            technique.fragment = {.relativePath = "weather/Environment.slang", .entry = entry};
            auto compiled      = CompileShaderTechnique(resources, backend, technique);
            ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled)) << std::get<RendererError>(compiled).message;
            const auto &program = std::get<RenderTechniqueData>(compiled);
            EXPECT_TRUE(program.vertex && program.fragment);
        }
    }
}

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

class EnvironmentNativeTestBase {
protected:
    virtual ~EnvironmentNativeTestBase() = default;
    virtual uint32_t BackendIndex() const
    {
        return 0;
    }
    virtual bool EnableGpuProfiling() const
    {
        return false;
    }
    virtual bool EnableValidation() const
    {
        return true;
    }

    void SetUpRenderer()
    {
        RendererInitInfo info;
        info.backend                 = BackendIndex() == 2 ? API::DX12 : API::VULKAN;
        info.vulkan.dynamicRendering = BackendIndex() != 1;
        info.enableValidation        = EnableValidation();
        info.gpuProfiling            = EnableGpuProfiling();
        info.prepareWorkers = info.encodeWorkers = 3;
        provider                                 = CreateRendererProvider();
        auto created                             = provider->Create(info);
        if (const auto *error = std::get_if<RendererError>(&created))
            FAIL() << error->message;
        renderer = std::move(std::get<std::unique_ptr<IRenderer>>(created));
    }

    void TearDownRenderer()
    {
        if (renderer) {
            renderer->RequestShutdown();
            EXPECT_TRUE(Until([&] { return Find<RendererStopped>(); }));
            renderer.reset();
        }
        provider.reset();
        Instance::Destroy();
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

    RenderResourcePayload BuildGroundMesh() const
    {
        auto                   mesh = HostMesh(renderer->GetInfo());
        std::array<Vector3, 4> vertices;
        for (uint32_t i = 0; i < vertices.size(); ++i)
            vertices[i] = Vector3{i >= 2 ? 1.f : -1.f, i % 2 ? 1.f : -1.f, 0.f};
        std::memcpy(mesh.bytes.data(), vertices.data(), sizeof(vertices));
        mesh.metadata.bounds.reset();
        return mesh;
    }

    void AddInfiniteGround(FramePacket &packet)
    {
        auto              mesh   = BuildGroundMesh();
        const std::string source = std::string("#define LIT_GROUND ") + (litGround ? "1\n" : "0\n") + "#define PRODUCTION_GROUND " +
                                   (productionGround ? "1\n" : "0\n") + R"(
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
    float3 right = gOpaquePass.viewProjection[0].xyz;
    float3 up = gOpaquePass.viewProjection[1].xyz;
    float3 forward = gOpaquePass.viewProjection[3].xyz;
    result.position = float4(position.xy, 0.5, 1);
    result.world = gOpaquePass.cameraPosition.xyz + forward + right * (position.x / dot(right, right)) + up * (position.y / dot(up, up));
    return result;
}
struct FragmentOut { float4 color : SV_Target; float depth : SV_Depth; };
FragmentOut FSMain(VertexOut input) {
    float3 origin = gOpaquePass.cameraPosition.xyz;
    float3 ray = normalize(input.world - origin);
    float distance = ray.y < -0.000001 ? -origin.y / ray.y : 1e30;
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
    result.color = ShadeLitSurface(point, float3(0, 1, 0), float4(albedo, 1), 1.0, 0.0);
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
        groundLastTint    = groundTint;
        material.material->techniques.front().parameters.values[1].value = MakeShaderData(groundParameters);
        RenderMeshDesc entityMesh;
        entityMesh.mesh     = {mesh.resource, 1};
        entityMesh.material = {material.resource, 1};
        packet.commands.push_back(CreateRenderEntity{{{0, 1}, {1, 1}}, RenderIdentityMatrix(), {}, entityMesh});
        groundMesh     = entityMesh;
        groundMaterial = material;
        packet.commands.push_back(ResourceCpuReady{std::move(mesh)});
        packet.commands.push_back(ResourceCpuReady{std::move(material)});
    }

    void UpdateGroundLighting(FramePacket &packet, const EnvironmentSettings &settings, bool create)
    {
        const auto evaluated = EvaluateCelestial(settings.celestial, nullptr);
        ASSERT_TRUE(std::holds_alternative<CelestialFrame>(evaluated));
        const auto &celestial = std::get<CelestialFrame>(evaluated);
        for (uint32_t i = 0; i < 2; ++i) {
            RenderLightDesc light;
            light.kind      = RenderLightKind::DIRECTIONAL;
            light.direction = -(i ? celestial.moonDirection : celestial.sunDirection);
            light.color     = i ? celestial.moonRadiance : celestial.sunRadiance;
            light.intensity = 1.f;
            if (celestial.unit == CelestialLightUnit::LUX) {
                light.unit      = RenderLightUnit::PHOTOMETRIC;
                const auto &beam = light.color;
                light.intensity = 0.2126f * beam.x + 0.7152f * beam.y + 0.0722f * beam.z;
                light.color     = light.intensity > 0.f ? beam / light.intensity : Vector3{};
            } else if (productionGround)
                light.color *= 0.318309886f;
            const RenderEntityRef id{{0, 1}, {2 + i, 1}};
            if (create)
                packet.commands.push_back(CreateRenderEntity{id, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
            else
                packet.commands.push_back(SetRenderLight{id, light, packet.sequence});
        }
        const Vector4 parameters{groundGrid ? 0.02f : 0.f, groundSkyRadiance.x, groundSkyRadiance.y, groundSkyRadiance.z};
        const bool    paramsChanged = parameters.x != groundParameters.x || parameters.y != groundParameters.y ||
                                   parameters.z != groundParameters.z || parameters.w != groundParameters.w;
        const bool tintChanged = groundTint.x != groundLastTint.x || groundTint.y != groundLastTint.y || groundTint.z != groundLastTint.z ||
                                 groundTint.w != groundLastTint.w;
        if (!create && (paramsChanged || tintChanged)) {
            packet.releasedResources.push_back(groundMaterial.resource);
            groundMaterial.resource.revision                                       = packet.sequence;
            groundParameters                                                       = parameters;
            groundLastTint                                                         = groundTint;
            groundMaterial.material->techniques.front().parameters.values[0].value = MakeShaderData(groundTint);
            groundMaterial.material->techniques.front().parameters.values[1].value = MakeShaderData(parameters);
            groundMesh.material                                                    = {groundMaterial.resource, packet.sequence};
            packet.commands.push_back(SetRenderMesh{{{0, 1}, {1, 1}}, groundMesh, packet.sequence});
            packet.commands.push_back(ResourceCpuReady{groundMaterial});
        }
    }

    void UpdateGeometryEntities(FramePacket &packet)
    {
        if (!geometryCreated)
            return;
        const bool colorChanged = geometryColor.x != geometryLastColor.x || geometryColor.y != geometryLastColor.y ||
                                  geometryColor.z != geometryLastColor.z || geometryColor.w != geometryLastColor.w;
        if (colorChanged) {
            packet.releasedResources.push_back(geometryMaterial.resource);
            geometryMaterial.resource.revision                                       = packet.sequence;
            geometryLastColor                                                        = geometryColor;
            geometryMaterial.material->techniques.front().parameters.values[0].value = MakeShaderData(geometryColor);
            geometryMesh.material                                                    = {geometryMaterial.resource, packet.sequence};
            thinForegroundMesh.material                                              = {geometryMaterial.resource, packet.sequence};
            packet.commands.push_back(SetRenderMesh{{{0, 1}, {0, 1}}, geometryMesh, packet.sequence * 2});
            if (thinGeometryCreated)
                packet.commands.push_back(SetRenderMesh{{{0, 1}, {1, 1}}, thinForegroundMesh, packet.sequence * 2});
            packet.commands.push_back(ResourceCpuReady{geometryMaterial});
        }
        const float targetDepth = geometryDepth.value_or(thinGeometry ? 0.9f : 0.5f);
        auto        world       = RenderIdentityMatrix();
        world.v[12]             = geometryVisible ? 0.f : 100.f;
        world.v[14]             = targetDepth;
        if (world.v[12] != geometryWorld.v[12] || world.v[14] != geometryWorld.v[14]) {
            geometryWorld = world;
            packet.commands.push_back(SetRenderTransform{{{0, 1}, {0, 1}}, geometryWorld, packet.sequence * 2 + 1});
        }
        if (thinGeometryCreated) {
            auto thinWorld  = RenderIdentityMatrix();
            thinWorld.v[0]  = 1.f / (0.8f * outputExtent.width);
            thinWorld.v[12] = thinGeometry ? (2.f * 31.5f / outputExtent.width - 1.f) : 100.f;
            thinWorld.v[14] = thinForegroundDepth;
            if (thinWorld.v[12] != thinForegroundWorld.v[12] || thinWorld.v[14] != thinForegroundWorld.v[14] ||
                thinWorld.v[0] != thinForegroundWorld.v[0]) {
                thinForegroundWorld = thinWorld;
                packet.commands.push_back(SetRenderTransform{{{0, 1}, {1, 1}}, thinForegroundWorld, packet.sequence * 2 + 1});
            }
        }
    }

    void Render(EnvironmentSettings settings, bool geometry, int particleBlend = -1)
    {
        auto packet      = std::make_unique<FramePacket>();
        packet->sequence = 1;
        ViewDesc camera  = viewCamera;
        camera.scene     = {0, 1};
        camera.output    = {0, 1};
        ViewportDesc viewport;
        viewport.extent = outputExtent;
        viewport.format = outputFormat;
        renderedExtent  = outputExtent;
        packet->commands = {CreateScene{{0, 1}, {}}, CreateViewport{{0, 1}, viewport}, CreateView{{0, 1}, camera}};
        const auto &resources = WeatherNativeTestEnvironment::Instance()->Resources(renderer->GetInfo().backend);
        ASSERT_FALSE(RegisterScenePass(*packet, {63, 1}, resources, quality));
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
        auto feature = std::make_shared<EnvironmentRenderFeature>(resources);
        packet->featureCommands.push_back(RegisterSceneExtension{{10, 1}, {63, 1}, feature});
        if (stableSkyProbe || registerStableSkyProbe) {
            packet->featureCommands.push_back(RegisterSceneExtension{{12, 1}, {63, 1}, std::make_shared<TsaaStableSkyProbe>()});
            if (stableSkyProbe) {
                FrameExtensionPayload sky{Name("test.tsaa.stable-sky"), {}, {{0, 1}}, {}};
                if (secondOutput && sharedOutputWeather)
                    sky.outputs.push_back({1, 1});
                packet->extensions.push_back(std::move(sky));
            }
        }
        if (mediumLightingProbe || registerMediumLightingProbe) {
            packet->featureCommands.push_back(RegisterSceneExtension{{11, 1}, {63, 1}, std::make_shared<MediumLightingProbe>()});
            if (mediumLightingProbe)
                packet->extensions.push_back(MediumLightingProbePayload(*mediumLightingProbe));
        }
        if (weatherEnabled) {
            auto encoded = frozen ? EncodeEnvironment(*frozen, {0, 1}) : EncodeEnvironment(settings, {0, 1}, 0);
            if (frozen)
                frozen->values.fog.extinction = 0.f;
            ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
            packet->extensions.push_back(std::move(std::get<FrameExtensionPayload>(encoded)));
        }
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
            RenderMeshDesc entityMesh;
            entityMesh.mesh     = {mesh.resource, 1};
            entityMesh.material = {material.resource, 1};
            auto world          = RenderIdentityMatrix();
            world.v[12]         = geometryVisible ? 0.f : 100.f;
            world.v[14]         = geometryDepth.value_or(thinGeometry ? 0.9f : 0.5f);
            packet->commands.push_back(CreateRenderEntity{{{0, 1}, {0, 1}}, world, {}, entityMesh});
            geometryCreated   = true;
            geometryWorld     = world;
            geometryMesh      = entityMesh;
            geometryMaterial  = material;
            geometryLastColor = geometryColor;
            if (thinGeometry || createThinGeometry) {
                auto thinWorld  = world;
                thinWorld.v[0]  = 1.f / (0.8f * outputExtent.width);
                thinWorld.v[12] = thinGeometry ? (2.f * 31.5f / outputExtent.width - 1.f) : 100.f;
                thinWorld.v[14] = thinForegroundDepth;
                packet->commands.push_back(CreateRenderEntity{{{0, 1}, {1, 1}}, thinWorld, {}, entityMesh});
                thinGeometryCreated = true;
                thinForegroundWorld = thinWorld;
                thinForegroundMesh  = entityMesh;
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
            frame.world              = Uuid::Create();
            frame.revision           = 1u;
            auto &emitter            = frame.cpuFrames.emplace_back();
            emitter.instanceId       = Uuid::Create();
            emitter.subUvColumns     = precipitationAtlas ? 2u : 1u;
            emitter.subUvRows        = 1u;
            auto &spriteRenderer     = emitter.renderers.emplace_back();
            spriteRenderer.type      = particle::ParticleRendererType::SPRITE;
            spriteRenderer.blend     = particleBlend == 0   ? particle::ParticleBlendMode::ALPHA
                                       : particleBlend == 1 ? particle::ParticleBlendMode::PREMULTIPLIED
                                                            : particle::ParticleBlendMode::ADDITIVE;
            auto &instance           = emitter.states.emplace_back();
            instance.position        = {0, 0, 0.25f};
            instance.size            = 0.5f;
            instance.color           = {particleBlend == 1 ? 0.5f : 1.f, 0, 0, 0.5f};
            profileParticleFrame   = frame;
            profileParticleTexture = texture;
            auto payload           = particle::EncodeParticleRenderFrame(frame, {0, 1}, std::span{&texture, 1});
            ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(payload));
            particlePayload = std::get<FrameExtensionPayload>(payload);
            if (particlesActiveOnFirstFrame) {
                packet->extensions.push_back(std::move(std::get<FrameExtensionPayload>(payload)));
                if (secondOutput && sharedOutputWeather) {
                    auto reference    = *particlePayload;
                    reference.outputs = {{1, 1}};
                    packet->extensions.push_back(std::move(reference));
                }
            }
            packet->commands.push_back(ResourceCpuReady{std::move(white)});
        }
#endif
        auto submit = renderer->TrySubmit(packet);
        ASSERT_EQ(submit.status, PacketSubmitStatus::ACCEPTED) << submit.error.message;
        ASSERT_TRUE(Until(
            [&] { return (Find<FrameCompleted>() && Pixels({0, 1}) && (!secondOutput || Pixels({1, 1}))) || Find<RendererFailure>(); }, 180s));
        if (const auto *failure = Find<RendererFailure>())
            FAIL() << failure->error.message;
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
                if (renderedExtent.width != outputExtent.width || renderedExtent.height != outputExtent.height)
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
        if (updateCamera)
            renderedExtent = outputExtent;
        if (manualParticleUpdates && particlePayload) {
#if WEATHER_TEST_PARTICLE
            ASSERT_TRUE(profileParticleFrame);
            auto frame     = *profileParticleFrame;
            frame.revision = sequence;
            auto payload   = particle::EncodeParticleRenderFrame(frame, {0, 1}, std::span{&profileParticleTexture, 1});
            ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(payload));
            particlePayload = std::move(std::get<FrameExtensionPayload>(payload));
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
        UpdateGeometryEntities(*packet);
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

    // Acceptance captures are opt-in via SKY_TSAA_ACCEPTANCE_DIR so normal test runs do not write artifacts.
    std::filesystem::path AcceptanceDirectory(const std::string &scenario)
    {
        const auto *overrideRoot = std::getenv("SKY_TSAA_ACCEPTANCE_DIR");
        if (!overrideRoot || !*overrideRoot)
            return {};
        const std::array names{"vk_dynamic", "vk_renderpass", "dx12"};
        const auto       directory = std::filesystem::path(overrideRoot) / names[BackendIndex()] / "weather" / scenario;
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
        if (directory.empty())
            return;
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
        if (directory.empty())
            return;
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

    std::unique_ptr<IRendererProvider>      provider;
    std::unique_ptr<IRenderer>              renderer;
    std::vector<RendererEvent>              events;
    ViewDesc                                viewCamera;
    std::optional<EnvironmentFrame>         frozen;
    bool                                    secondOutput        = false;
    bool                                    sharedOutputWeather = false;
    SceneTsaaSettings                       tsaa;
    std::optional<SceneTsaaSettings>        secondOutputTsaa;
    bool                                    registerStableSkyProbe      = false;
    bool                                    stableSkyProbe              = false;
    bool                                    registerMediumLightingProbe = false;
    bool                                    manualParticleUpdates       = false;
    bool                                    particlesActiveOnFirstFrame = true;
    bool                                    precipitationAtlas          = false;
    bool                                    hdr                         = false;
    bool                                    infiniteGround              = false;
    bool                                    groundGrid                  = true;
    bool                                    litGround                   = false;
    bool                                    productionGround            = false;
    bool                                    updateCamera                = false;
    bool                                    thinGeometry                = false;
    bool                                    createThinGeometry          = false;
    bool                                    geometryVisible             = true;
    std::optional<float>                    geometryDepth;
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
    Vector4               groundLastTint{};
    RenderResourcePayload groundMaterial;
    RenderMeshDesc        groundMesh;
    bool                  geometryCreated     = false;
    bool                  thinGeometryCreated = false;
    RenderResourcePayload geometryMaterial;
    Matrix4               geometryWorld       = RenderIdentityMatrix();
    RenderMeshDesc        geometryMesh;
    Matrix4               thinForegroundWorld = RenderIdentityMatrix();
    RenderMeshDesc        thinForegroundMesh;
    Vector4               geometryLastColor{};
    Vector4               groundTint{0.18f, 0.22f, 0.14f, 1.f};
    Vector4               geometryColor{1, 0, 0, 1};
    Extent2D              outputExtent{8, 8};
    Extent2D              renderedExtent{};
    PixelFormat           outputFormat = PixelFormat::RGBA8_UNORM;
    uint64_t              nextSequence = 2;
};

class EnvironmentNativeTest : public testing::TestWithParam<uint32_t>, protected EnvironmentNativeTestBase {
protected:
    uint32_t BackendIndex() const override
    {
        return GetParam();
    }
    void SetUp() override
    {
        SetUpRenderer();
    }
    void TearDown() override
    {
        TearDownRenderer();
    }
};

class EnvironmentDualBackendNativeTest : public EnvironmentNativeTest {};

class EnvironmentPhysicsNativeTest : public testing::Test, protected EnvironmentNativeTestBase {
protected:
    uint32_t BackendIndex() const override
    {
        return 0;
    }
    void SetUp() override
    {
        SetUpRenderer();
    }
    void TearDown() override
    {
        TearDownRenderer();
    }
};

class EnvironmentProfileNativeTest : public EnvironmentNativeTest {
protected:
    bool EnableGpuProfiling() const override
    {
        return true;
    }
};

class EnvironmentLookupCacheBase : protected EnvironmentNativeTestBase {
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

class EnvironmentLookupCacheNativeTest : public testing::TestWithParam<uint32_t>, protected EnvironmentLookupCacheBase {
protected:
    uint32_t BackendIndex() const override
    {
        return GetParam();
    }
    void SetUp() override
    {
        SetUpRenderer();
    }
    void TearDown() override
    {
        TearDownRenderer();
    }
};

class EnvironmentLookupQualityNativeTest : public testing::Test, protected EnvironmentLookupCacheBase {
protected:
    uint32_t BackendIndex() const override
    {
        return 0;
    }
    void SetUp() override
    {
        SetUpRenderer();
    }
    void TearDown() override
    {
        TearDownRenderer();
    }
};

// ============================================================================
// 1. Three-Backend RHI Parity Suite (vk_dynamic, vk_renderpass, dx12)
// ============================================================================

TEST_P(EnvironmentNativeTest, AnalyticSkyFogCloudsMultiViewAndRetirement)
{
    secondOutput = true;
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
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    // Frozen snapshot resists producer mutation; second view keeps independent settings.
    Pixel(4, 4, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});
    Pixel(0, 0, {0, 0, 255}, {1, 1});

    // Live analytic depth fog matches integral.
    double elapsed = 0;
    frozen.reset();
    settings.weather              = {};
    settings.values.fog.extinction = 1.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});

    // Perspective depth reconstructs world distance.
    updateCamera          = true;
    viewCamera.projection = Matrix4{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 10.f / 9.9f, 1}, {0, 0, -1.f / 9.9f, 0}};
    settings.values.fog.maxDistance = 1000.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {153, 102, 0});

    // Clear depth receives sky without fog; HDR sky stays linear before Reinhard tonemap.
    viewCamera.projection           = RenderIdentityMatrix();
    geometryVisible                 = false;
    settings.values.fog.extinction  = 0.f;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0.2f, 0.4f, 0.8f};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {51, 102, 204});

    hdr = true;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {1, 1, 1};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {188, 188, 188});

    // Upward cloud layer visible against sky.
    hdr             = false;
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    EnvironmentSettings clouds;
    clouds.values.sky.horizon = clouds.values.sky.zenith = clouds.values.sky.ground = {0, 0, 1};
    clouds.values.clouds.coverage                                                   = 1.f;
    clouds.values.clouds.edge                                                       = 0.001f;
    clouds.values.clouds.color                                                      = {1, 1, 1};
    ASSERT_NO_FATAL_FAILURE(RenderNext(clouds, true, elapsed));
    Pixel(4, 4, {255, 255, 255});

    // Feature retires cleanly after GPU use.
    events.clear();
    auto packet      = std::make_unique<FramePacket>();
    packet->sequence = nextSequence++;
    packet->featureCommands.push_back(RetireSceneExtension{{10, 1}, {63, 1}});
    packet->readbacks = {{0, 1}};
    ASSERT_EQ(renderer->TrySubmit(packet).status, PacketSubmitStatus::ACCEPTED);
    ASSERT_TRUE(Until([&] { return (Find<FrameCompleted>() && Find<RenderFeatureRetired>() && Pixels({0, 1})) || Find<RendererFailure>(); }));
    ASSERT_FALSE(Find<RendererFailure>());
    ASSERT_TRUE(Find<RenderFeatureRetired>());
    EXPECT_EQ(Find<RenderFeatureRetired>()->feature, (RenderFeatureId{10, 1}));
    Pixel(4, 4, {0, 0, 0});
}

#if WEATHER_TEST_PARTICLE
TEST_P(EnvironmentNativeTest, ParticleSpritesComposeWithAnalyticAndPhysicalMedia)
{
    manualParticleUpdates = true;
    EnvironmentSettings analytic;
    analytic.values.fog.extinction  = 1.f;
    analytic.values.fog.baseHeight  = 0.f;
    analytic.values.fog.scaleHeight = 1.e6f;
    analytic.values.fog.color       = {0, 1, 0};
    analytic.values.fog.maxDistance = 10.f;

    ASSERT_NO_FATAL_FAILURE(Render(analytic, true, 0));
    ASSERT_TRUE(profileParticleFrame);
    Pixel(4, 4, {177, 78, 0});

    EnvironmentSettings physical          = analytic;
    physical.values.physical.steps        = 16;
    physical.values.physical.atmosphereDensity = 0.f;
    physical.values.physical.fogAlbedo    = 1.f;
    physical.values.physical.ambient      = 1.f;

    struct ModeCase {
        particle::ParticleBlendMode blend;
        Color                       color;
        std::array<int, 3>          expected;
    };
    const std::array modes{ModeCase{particle::ParticleBlendMode::ALPHA, {1.f, 0, 0, 0.5f}, {177, 78, 0}},
                           ModeCase{particle::ParticleBlendMode::PREMULTIPLIED, {0.5f, 0, 0, 0.5f}, {177, 78, 0}},
                           ModeCase{particle::ParticleBlendMode::ADDITIVE, {1.f, 0, 0, 0.5f}, {254, 100, 0}}};
    double elapsed = 0;
    for (const auto &mode : modes) {
        SCOPED_TRACE(static_cast<uint32_t>(mode.blend));
        profileParticleFrame->cpuFrames.front().renderers.front().blend = mode.blend;
        profileParticleFrame->cpuFrames.front().states.front().color    = mode.color;
        referenceMedium                                                = 1;
        ASSERT_NO_FATAL_FAILURE(RenderNext(analytic, true, elapsed));
        Pixel(4, 4, mode.expected);
        for (const uint32_t path : {1u, 0u}) {
            SCOPED_TRACE(path);
            referenceMedium = path;
            ASSERT_NO_FATAL_FAILURE(RenderNext(physical, true, elapsed));
            Pixel(4, 4, mode.expected);
        }
    }
}
#endif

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

TEST_P(EnvironmentNativeTest, TsaaReactiveCoverageReverseDepthAndOrthoHistory)
{
    hdr        = true;
    tsaa.mode  = SceneTsaaMode::TSAA;
    tsaa.debug = SceneTsaaDebug::REACTIVE;
    particlesActiveOnFirstFrame = false;
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
#if WEATHER_TEST_PARTICLE
    ASSERT_NO_FATAL_FAILURE(Render(settings, false, 2));
#else
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
#endif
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

#if WEATHER_TEST_PARTICLE
    // Particle-only reactive coverage matches sprite footprint and clears after removal.
    tsaa.debug            = SceneTsaaDebug::REACTIVE;
    manualParticleUpdates = true;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
    Pixel(0, 0, {0, 0, 0});
    manualParticleUpdates = false;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {0, 0, 0});
#endif

    // Reverse depth background and particle reactive coverage.
    updateCamera                = true;
    viewCamera.depthMode        = RenderDepthMode::REVERSE;
    viewCamera.projection.v[10] = -1;
    viewCamera.projection.v[14] = 1;
    tsaa.debug                  = SceneTsaaDebug::REACTIVE;
#if WEATHER_TEST_PARTICLE
    manualParticleUpdates = true;
#endif
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(0, 0, {0, 0, 0});
#if WEATHER_TEST_PARTICLE
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
#endif
    weatherEnabled = true;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, 0.0, 0.f, 60s));
    EXPECT_GT(Pixels({0, 1})->bytes[0], 150u);
    weatherEnabled        = false;
    manualParticleUpdates = false;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(0, 0, {0, 0, 0});
    Pixel(4, 4, {0, 0, 0});

    // Orthographic empty history ignores translation and rejects rotation.
    viewCamera = ViewDesc{};
    tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {0, 0, 0});
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(4 * 8 + 4) * 4], 150u);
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

TEST_P(EnvironmentNativeTest, TsaaMovingParticlesAndSkyFogReprojection)
{
    outputExtent   = {32, 32};
    hdr            = true;
    weatherEnabled = false;
    stableSkyProbe = registerStableSkyProbe = true;
    secondOutput = sharedOutputWeather = true;
    secondOutputTsaa                   = SceneTsaaSettings{};
    tsaa.mode                          = SceneTsaaMode::TSAA;
    tsaa.debug                         = SceneTsaaDebug::HISTORY_WEIGHT;
    EnvironmentSettings settings;
    double              elapsed = 0;
#if WEATHER_TEST_PARTICLE
    manualParticleUpdates = true;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false, 0));
    ASSERT_TRUE(profileParticleFrame);
    for (const auto mode : {particle::ParticleBlendMode::ALPHA, particle::ParticleBlendMode::PREMULTIPLIED, particle::ParticleBlendMode::ADDITIVE}) {
        const std::string scenario = "moving-sprite-" + std::to_string(static_cast<uint32_t>(mode));
        SCOPED_TRACE(scenario);
        auto &emitter                          = profileParticleFrame->cpuFrames.front();
        emitter.renderers.front().blend        = mode;
        auto &instance                         = emitter.states.front();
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
        const auto visibleParticle = Pixels({1, 1})->bytes;
        manualParticleUpdates      = false;
        tsaa.debug                 = SceneTsaaDebug::COMPOSITE;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{0, 0}, outputExtent}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, visibleParticle, {{21, 13}, {6, 6}}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(24, 16, SkyProbeColor(24, 16, outputExtent)));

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
    }
    manualParticleUpdates = false;
#else
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
#endif

    // Analytic sky & fog changes reject history and recover after removal.
    stableSkyProbe = false;
    weatherEnabled = true;
    tsaa.debug     = SceneTsaaDebug::COMPOSITE;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {.1f, .2f, .4f};
    constexpr const char *skyScenario                                                     = "analytic-sky-fog";
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(skyScenario, {{8, 8}, {16, 16}}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, settings.values.sky.horizon));
    auto previousWeather = Pixels({1, 1})->bytes;
    for (uint32_t frame = 0; frame < 3; ++frame) {
        settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {.4f - .1f * frame, .1f + .2f * frame, .2f};
        tsaa.debug                                                                            = SceneTsaaDebug::HISTORY_WEIGHT;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame / 30.0, 1.f / 30));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(skyScenario, {{0, 0}, outputExtent}));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, settings.values.sky.horizon));
        ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(skyScenario, previousWeather, {{8, 8}, {16, 16}}));
        previousWeather = Pixels({1, 1})->bytes;
        tsaa.debug      = SceneTsaaDebug::COMPOSITE;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame / 30.0, 1.f / 30));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(skyScenario, {{8, 8}, {16, 16}}));
    }
    settings.skyEnabled             = false;
    settings.values.fog.extinction  = .8f;
    settings.values.fog.maxDistance = 10;
    settings.values.fog.scaleHeight = 1.e6f;
    settings.values.fog.color       = {.2f, .8f, .1f};
    tsaa.debug                      = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(skyScenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, settings.values.fog.color * float(1 - std::exp(-8.0))));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(skyScenario, previousWeather, {{8, 8}, {16, 16}}));
    previousWeather = Pixels({1, 1})->bytes;
    tsaa.debug      = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(skyScenario, {{8, 8}, {16, 16}}));
    settings.values.fog.extinction = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(skyScenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 16, {}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(skyScenario, previousWeather, {{0, 0}, outputExtent}));
    Pixel(16, 16, {0, 0, 0});
    tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(16 * 32 + 16) * 4], 150u);

    // Perspective directional sky reprojects translation, rotation, and rejects outside-frustum rotation.
    weatherEnabled = false;
    stableSkyProbe = true;
    updateCamera   = true;
    outputExtent   = {64, 64};
    SetLandscapeCamera(0);
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    constexpr const char *dirScenario = "perspective-direction-sky";
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(dirScenario, {{16, 16}, {32, 32}}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(8, 8, SkyProbeColor(8, 8, outputExtent, viewCamera.projection.v[0])));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(56, 56, SkyProbeColor(56, 56, outputExtent, viewCamera.projection.v[0])));
    const auto originalSky = Pixels({1, 1})->bytes;
    tsaa.debug             = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
    viewCamera.cameraPosition = {100, 40, -25};
    viewCamera.view.v[12]     = -100;
    viewCamera.view.v[13]     = -40;
    viewCamera.view.v[14]     = 25;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(dirScenario, originalSky, {{16, 16}, {32, 32}}, false));
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(dirScenario, {{16, 16}, {32, 32}}));
    const float angle = .08f, c = std::cos(angle), s = std::sin(angle);
    viewCamera.view       = Matrix4{{c, 0, -s, 0}, {0, 1, 0, 0}, {s, 0, c, 0}, {0, 0, 0, 1}};
    const auto position   = viewCamera.cameraPosition;
    viewCamera.view.v[12] = -(c * position.x + s * position.z);
    viewCamera.view.v[13] = -position.y;
    viewCamera.view.v[14] = s * position.x - c * position.z;
    tsaa.debug            = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(dirScenario, originalSky, {{16, 16}, {32, 32}}));
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(dirScenario, {{16, 16}, {32, 32}}));
    const auto rotatedSky = Pixels({1, 1})->bytes;
    viewCamera.view       = Matrix4{{0, 0, -1, 0}, {0, 1, 0, 0}, {1, 0, 0, 0}, {-position.z, -position.y, position.x, 1}};
    tsaa.debug            = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(dirScenario, {{30, 30}, {4, 4}}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(dirScenario, rotatedSky, {{16, 16}, {32, 32}}));
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(32 * 64 + 32) * 4], 150u);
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
    viewCamera.view                            = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, -100, 1}};
    auto settings                              = CloudLightingProbeSettings();
    settings.values.physical.steps             = 32;
    settings.values.physical.lightSteps        = 4;
    settings.values.physical.atmosphereDensity = 1;
    settings.values.clouds.coverage            = .6f;
    settings.values.clouds.wind                = {2000, 0, 1000};
    settings.values.clouds.scale               = 5000;
    settings.celestial.sunIntensity            = 120000;
    settings.celestial.hour                    = 9;
    constexpr const char *scenario             = "physical-wind-cache";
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
    }
    EXPECT_NE(Pixels({1, 1})->bytes, initialWeather);
    settings.values.physical.atmosphereDensity = 1.5f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, .75, 0));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("scene.atmosphere.transmittance", 1));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
    previousWeather                      = Pixels({1, 1})->bytes;
    settings.values.physical.cloudAlbedo = .8f;
    settings.values.clouds.coverage      = .95f;
    settings.celestial.sunIntensity      = 60000;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, .75, 0));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("scene.cloud.scattering", 1));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
    previousWeather = Pixels({1, 1})->bytes;
    tsaa.debug      = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, .75, 0));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{8, 8}, {16, 16}}));
    settings.skyEnabled                        = false;
    settings.values.physical.atmosphereDensity = 0;
    settings.values.clouds.coverage            = 0;
    tsaa.debug                                 = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, previousWeather, {{0, 0}, outputExtent}));
    Pixel(16, 16, {0, 0, 0}, {1, 1});
    settings.values.physical.steps = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_GT(Pixels({0, 1})->bytes[(16 * 32 + 16) * 4], 150u);
}

TEST_P(EnvironmentProfileNativeTest, GpuProfileAndEnvironmentLightingSwitch)
{
    outputExtent   = {32, 32};
    infiniteGround = litGround = productionGround = hdr = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1.f};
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

    // Reference path retires GPU profile timestamps and transient pool statistics with each frame.
    referenceMedium    = 1;
    environmentEnabled = 0;
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    double elapsed = 0;
    for (uint32_t frame = 0; frame < 2; ++frame) {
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

    // Environment lighting toggle preserves physical sky and direct light.
    const auto expectProbes = [&](bool expected) {
        const auto *completed = Find<FrameCompleted>();
        ASSERT_NE(completed, nullptr);
        ASSERT_TRUE(std::holds_alternative<FrameGpuProfile>(completed->gpuProfile));
        const auto &profile = std::get<FrameGpuProfile>(completed->gpuProfile);
        const auto  count   = std::count_if(profile.intervals.begin(), profile.intervals.end(),
                                            [](const auto &interval) { return interval.label.starts_with("scene.sky."); });
        EXPECT_EQ(count != 0, expected);
    };
    referenceMedium    = 0;
    environmentEnabled = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(expectProbes(false));
    const auto disabled    = Pixels({0, 1})->bytes;
    const auto groundPixel = (24 * outputExtent.width + 16) * 4;
    EXPECT_GT(disabled[groundPixel], 20u);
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

INSTANTIATE_TEST_SUITE_P(Backends, EnvironmentNativeTest, testing::Values(0u, 1u, 2u));
INSTANTIATE_TEST_SUITE_P(Backends, EnvironmentLookupCacheNativeTest, testing::Values(0u, 1u, 2u));
INSTANTIATE_TEST_SUITE_P(Backends, EnvironmentProfileNativeTest, testing::Values(0u, 1u, 2u));

// ============================================================================
// 2. Dual-Backend Depth / Ground / Atlas Parity Suite (vk_dynamic, dx12)
// ============================================================================

TEST_P(EnvironmentDualBackendNativeTest, RealtimeFogPreservesDepthEdgesAndThinForeground)
{
    outputExtent       = {67, 53};
    createThinGeometry = true;
    thinGeometry       = false;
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
    auto reference = Pixels({0, 1})->bytes;
    Pixel(33, 26, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});
    referenceMedium = 0;
    double elapsed  = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 3));
    Pixel(33, 26, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});

    // Thin foreground rejects background fog samples.
    thinGeometry        = true;
    thinForegroundDepth = 0.1f;
    v.fog.extinction    = 5;
    referenceMedium     = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    reference = Pixels({0, 1})->bytes;
    Pixel(31, 26, {155, 100, 0});
    Pixel(30, 26, {3, 252, 0});
    referenceMedium = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 3));
    Pixel(31, 26, {155, 100, 0});
    Pixel(30, 26, {3, 252, 0});

    // Reparameterizing fog base preserves density everywhere, including thin foreground below base.
    thinForegroundDepth = 0.87f;
    v.fog.extinction    = 1;
    v.fog.baseHeight    = 0.f;
    v.fog.scaleHeight   = 1000;
    referenceMedium     = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    reference        = Pixels({0, 1})->bytes;
    v.fog.extinction = 0.001f;
    v.fog.baseHeight = 1000.f * std::log(1000.f);
    for (const bool volumetric : {false, true}) {
        v.physical.volumetricFog = volumetric;
        for (const uint32_t path : {1u, 0u}) {
            referenceMedium = path;
            ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
            ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(reference, 1));
        }
    }
}

TEST_P(EnvironmentDualBackendNativeTest, PhysicalGroundLightingFogAndCloudShadows)
{
    outputExtent   = {64, 64};
    infiniteGround = litGround = productionGround = hdr = true;
    registerMediumLightingProbe                         = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1.f};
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
    // Production surface shares celestial beam convention between sun and moon.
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

    // Vacuum unlit sky environment produces black sky and ground until lit.
    hdr                                        = false;
    groundTint                                 = {1, 1, 1, 1};
    settings.celestial.hour                    = 12;
    settings.celestial.sunIntensity            = 0;
    settings.celestial.moonIntensity           = 0;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0.2f, 0.4f, 0.8f};
    for (const uint32_t path : {1u, 0u}) {
        referenceMedium = path;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        Pixel(32, 8, {0, 0, 0});
        Pixel(32, 56, {0, 0, 0});
    }
    settings.values.physical.atmosphereDensity = 1;
    settings.celestial.sunIntensity            = 5;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    {
        const auto &lit = Pixels({0, 1})->bytes;
        EXPECT_GT(lit[(8 * 64 + 32) * 4] + lit[(8 * 64 + 32) * 4 + 1] + lit[(8 * 64 + 32) * 4 + 2], 0);
        EXPECT_GT(lit[(56 * 64 + 32) * 4] + lit[(56 * 64 + 32) * 4 + 1] + lit[(56 * 64 + 32) * 4 + 2], 0);
    }

    // Incident atmosphere ignores camera fog maxDistance.
    updateCamera    = true;
    referenceMedium = 1;
    SetLandscapeCamera(1.f);
    {
        EnvironmentSettings atmo;
        auto               &p      = atmo.values.physical;
        p.steps                    = 16;
        p.lightSteps               = 16;
        p.rayleigh                 = {};
        p.mieScattering            = 0;
        p.mieAbsorption            = 0;
        p.mieHeight                = 100000.f;
        p.atmosphereHeight         = 1000.f;
        p.ambient                  = 0;
        atmo.values.fog.maxDistance = 10.f;
        atmo.celestial.enabled      = true;
        atmo.celestial.latitude     = 0;
        atmo.celestial.sunColor     = {1, 1, 1};
        atmo.celestial.sunIntensity = 3.14159265f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(atmo, true, elapsed));
        const auto clear = Pixels({0, 1})->bytes[(48 * 64 + 32) * 4];
        EXPECT_GT(clear, 100u);
        p.mieAbsorption          = 0.001f;
        const float opticalDepth = p.mieAbsorption * p.mieHeight * (1.f - std::exp(-p.atmosphereHeight / p.mieHeight));
        const int   expected     = static_cast<int>(std::lround(clear * std::exp(-opticalDepth)));
        ASSERT_NO_FATAL_FAILURE(RenderNext(atmo, true, elapsed));
        Pixel(32, 48, {expected, expected, expected});
        atmo.values.fog.maxDistance = 100000.f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(atmo, true, elapsed));
        Pixel(32, 48, {expected, expected, expected});
    }

    // Physical cloud optical depth shadows production ground near and far across both paths.
    hdr          = true;
    groundTint   = {0.18f, 0.18f, 0.18f, 1};
    exposureMode = RenderExposureMode::EV100;
    exposure     = 15;
    SetLandscapeCamera(100);
    {
        EnvironmentSettings cloud;
        cloud.values.physical.steps             = 32;
        cloud.values.physical.lightSteps        = 16;
        cloud.values.physical.atmosphereDensity = 0;
        cloud.values.physical.ambient           = 0;
        cloud.values.physical.cloudAlbedo       = 0;
        cloud.values.physical.cloudThickness    = 1000;
        cloud.values.physical.cloudExtinction   = 0.001f;
        cloud.values.clouds.height              = 1500;
        cloud.celestial.enabled                 = true;
        cloud.celestial.unit                    = CelestialLightUnit::LUX;
        cloud.celestial.latitude                = 0;
        cloud.celestial.sunColor                = {1, 1, 1};
        cloud.celestial.sunIntensity            = 120000;
        cloud.celestial.moonIntensity           = 0;
        referenceMedium                         = 1;
        ASSERT_NO_FATAL_FAILURE(RenderNext(cloud, true, elapsed));
        constexpr std::array<uint32_t, 2> rows{48, 33};
        std::array<std::array<int, 2>, 2> previous{};
        std::array<int, 2>                clear{};
        for (size_t point = 0; point < rows.size(); ++point) {
            clear[point] = Pixels({0, 1})->bytes[(rows[point] * 64 + 32) * 4];
            EXPECT_GT(clear[point], point == 0 ? 60 : 0);
            previous[0][point] = previous[1][point] = clear[point];
        }
        cloud.values.clouds.coverage = 1;
        for (const float extinction : {0.001f, 0.002f, 0.004f}) {
            SCOPED_TRACE(extinction);
            cloud.values.physical.cloudExtinction = extinction;
            std::array<std::array<int, 3>, 2> reference{};
            for (const uint32_t path : {1u, 0u}) {
                referenceMedium = path;
                ASSERT_NO_FATAL_FAILURE(RenderNext(cloud, true, elapsed));
                const auto &pixels = Pixels({0, 1})->bytes;
                for (size_t point = 0; point < rows.size(); ++point) {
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

    // Physical height fog absorption matches independent numerical optical depth quadrature.
    outputExtent = {1, 1};
    SetLandscapeCamera(10);
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, -1, 0}, {0, 1, 0, 0}, {0, 0, 10, 1}};
    {
        EnvironmentSettings fogTest;
        fogTest.values.physical.steps             = 96;
        fogTest.values.physical.lightSteps        = 16;
        fogTest.values.physical.atmosphereDensity = 0;
        fogTest.values.physical.ambient           = 0;
        fogTest.values.physical.fogAlbedo         = 0;
        fogTest.values.fog.color                  = {};
        fogTest.values.physical.fogNoise          = 0;
        fogTest.values.sky.horizon = fogTest.values.sky.zenith = fogTest.values.sky.ground = {};
        fogTest.celestial.enabled                                                          = true;
        fogTest.celestial.unit                                                             = CelestialLightUnit::LUX;
        fogTest.celestial.latitude                                                         = 0;
        fogTest.celestial.sunColor                                                         = {1, 1, 1};
        fogTest.celestial.sunIntensity                                                     = 120000;
        fogTest.celestial.moonIntensity                                                    = 0;
        referenceMedium                                                                    = 1;
        ASSERT_NO_FATAL_FAILURE(RenderNext(fogTest, true, elapsed));
        const auto clear = Pixels({0, 1})->bytes;
        for (uint32_t channel = 0; channel < 3; ++channel) {
            ASSERT_GT(clear[channel], 50u);
            ASSERT_LT(clear[channel], 220u);
        }
        const auto opticalDepth = [](const HeightFogSettings &fog, double originHeight, double directionY, double distance) {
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
        for (const auto &test : cases) {
            SCOPED_TRACE(test.name);
            fogTest.values.fog.baseHeight  = test.baseHeight;
            fogTest.values.fog.scaleHeight = test.scaleHeight;
            fogTest.values.fog.extinction  = test.extinction;
            fogTest.values.fog.maxDistance = test.maxDistance;
            const double transmission      = std::exp(-opticalDepth(fogTest.values.fog, 10, -1, 10));
            ASSERT_GT(transmission, 0.01);
            ASSERT_LT(transmission, 0.95);
            std::array<uint8_t, 3> reference{};
            for (const uint32_t path : {1u, 0u}) {
                referenceMedium = path;
                ASSERT_NO_FATAL_FAILURE(RenderNext(fogTest, true, elapsed));
                const auto &pixels = Pixels({0, 1})->bytes;
                for (uint32_t channel = 0; channel < 3; ++channel) {
                    EXPECT_NEAR(pixels[channel], attenuatedByte(clear[channel], transmission), 3.0);
                    if (path == 1)
                        reference[channel] = pixels[channel];
                    else
                        EXPECT_NEAR(pixels[channel], reference[channel], 3);
                }
            }
        }
    }

    // Height fog background crosses planet, uses distant sky lighting, and tracks directional inscattering.
    hdr             = false;
    exposureMode    = RenderExposureMode::RELATIVE_STOPS;
    exposure        = 0.f;
    outputExtent    = {3, 1};
    referenceMedium = 0;
    SetLandscapeCamera(10);
    mediumLightingProbe = MediumLightingProbeInput{{0, 7, 0, 1}, 25, {0, 0, -1, 0}};
    {
        EnvironmentSettings bg;
        bg.values.physical.steps   = 32;
        bg.values.physical.ambient = 0;
        bg.values.fog.extinction   = 0.002094775f;
        bg.values.fog.baseHeight   = -68.5f;
        bg.values.fog.scaleHeight  = 72.13475f;
        bg.values.fog.color        = {1, 1, 1};
        bg.celestial.enabled       = true;
        bg.celestial.unit          = CelestialLightUnit::LUX;
        bg.celestial.latitude      = 0;
        bg.celestial.sunColor      = {1, 1, 1};
        bg.celestial.sunIntensity  = 120000;
        bg.celestial.moonIntensity = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(bg, true, elapsed));
        const auto background = Pixels({0, 1})->bytes;
        for (uint32_t channel = 0; channel < 3; ++channel)
            ASSERT_GT(DecodeProbeFloat(background.data() + channel * 4), 0.001f);
        mediumLightingProbe = MediumLightingProbeInput{{0, 6000, 0, 1}, 16};
        ASSERT_NO_FATAL_FAILURE(RenderNext(bg, true, elapsed));
        for (uint32_t channel = 0; channel < 3; ++channel) {
            const float ambient = DecodeProbeFloat(Pixels({0, 1})->bytes.data() + channel * 4);
            EXPECT_NEAR(DecodeProbeFloat(background.data() + channel * 4), ambient, ambient * 0.001f);
        }
        mediumLightingProbe = MediumLightingProbeInput{{0, 7, 0, 1}, 26, {5, 0, -1, 0}};
        ASSERT_NO_FATAL_FAILURE(RenderNext(bg, true, elapsed));
        aurora::SceneHeightFog fog;
        fog.extinction     = bg.values.fog.extinction;
        fog.baseHeight     = bg.values.fog.baseHeight;
        fog.scaleHeight    = bg.values.fog.scaleHeight;
        const float finite = DecodeProbeFloat(Pixels({0, 1})->bytes.data());
        EXPECT_NEAR(finite, aurora::HeightFogTransmittance(fog, {0, 7, 0}, {0, 2, 0}), 0.001f);
        EXPECT_GT(finite, 0.99f);
        mediumLightingProbe->opticalView.x = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(bg, true, elapsed));
        EXPECT_LT(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), 1e-30f);
        mediumLightingProbe->mode = 25;
        bg.celestial.sunIntensity = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(bg, true, elapsed));
        for (uint32_t channel = 0; channel < 3; ++channel)
            EXPECT_EQ(DecodeProbeFloat(Pixels({0, 1})->bytes.data() + channel * 4), 0.f);
        bg.values.physical.atmosphereDensity = 0;
        bg.celestial.sunIntensity            = 120000;
        bg.values.fog.baseHeight             = 0;
        bg.values.fog.scaleHeight            = 1000;
        mediumLightingProbe                  = MediumLightingProbeInput{{0, 0, 0, 1}, 25, {50, 0, 0.5f, 0}};
        ASSERT_NO_FATAL_FAILURE(RenderNext(bg, true, elapsed));
        EXPECT_EQ(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), 0.f);
        mediumLightingProbe->opticalView.x = 1000;
        const auto   celestial             = std::get<CelestialFrame>(EvaluateCelestial(bg.celestial, 0));
        const double mu                    = std::max(0.0, double(celestial.sunDirection.x) * std::sqrt(0.75) + double(celestial.sunDirection.y) * 0.5);
        for (const auto control : {Vector2{4, 100}, Vector2{8, 250}}) {
            bg.values.fog.directionalExponent      = control.x;
            bg.values.fog.directionalStartDistance = control.y;
            ASSERT_NO_FATAL_FAILURE(RenderNext(bg, true, elapsed));
            const double optical  = bg.values.fog.extinction * 2000.0 * (1.0 - std::exp(-0.5));
            const double phase    = std::pow(mu, control.x) / (4.0 * 3.141592653589793);
            const double expected = 120000.0 / aurora::PHYSICAL_LUMINANCE_SCALE * phase * (1.0 - std::exp(-optical * (1.0 - control.y / 1000.0)));
            EXPECT_NEAR(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), expected, expected * 0.001 + 1e-6);
        }
    }
}

#if WEATHER_TEST_PARTICLE
TEST_P(EnvironmentDualBackendNativeTest, TsaaRainSnowAtlasMotionRejectsCoverageAndClearsRemovedParticles)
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
    auto &emitter       = profileParticleFrame->cpuFrames.front();
    emitter.subUvColumns = 2u;
    emitter.subUvRows    = 1u;
    auto &instances     = emitter.states;
    instances.resize(2);
    instances[0].position = {-.5f, .5f, .25f};
    instances[1].position = {.5f, .5f, .25f};
    for (uint32_t i = 0; i < instances.size(); ++i) {
        instances[i].size  = .2f;
        instances[i].color = {.6f, .7f, 1.f, .6f};
        instances[i].subUv = static_cast<float>(i);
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
        tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed, frame / 30.0, 1.f / 30));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{16, pixelY}, {1, 1}}));
        ASSERT_NO_FATAL_FAILURE(ExpectAcceptedHistoryZero(scenario, {{int((1 + instances[1].position.x) * 32), pixelY}, {1, 1}}));
        EXPECT_GT(Pixels({0, 1})->bytes[(2 * 64 + 2) * 4], 150u);
    }
    tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{10, 10}, {12, 12}}));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{42, 10}, {14, 12}}));
    const auto visibleParticles = Pixels({1, 1})->bytes;
    manualParticleUpdates       = false;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectAcceptanceReference(scenario, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneDifference(scenario, visibleParticles, {{0, 0}, outputExtent}));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(16, 40, SkyProbeColor(16, 40, outputExtent)));
    ASSERT_NO_FATAL_FAILURE(ExpectNoneLinearColor(50, 40, SkyProbeColor(50, 40, outputExtent)));
}
#endif

INSTANTIATE_TEST_SUITE_P(Backends, EnvironmentDualBackendNativeTest, testing::Values(0u, 2u));

// ============================================================================
// 3. Single-Backend Shader Physics, LUT & Calibration Suite (vk_dynamic)
// ============================================================================

TEST_F(EnvironmentPhysicsNativeTest, HdrExposureAndFilmicToneMapCalibration)
{
    hdr           = true;
    geometryColor = {0.18f, 0.18f, 0.18f, 1.f};
    EnvironmentSettings settings;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0.18f, 0.18f, 0.18f};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    double elapsed = 0;

    // Neutral gray relative exposure ramp (Reinhard + sRGB).
    const std::array<int, 4> reinhardRef{81, 109, 141, 173};
    for (uint32_t i = 0; i < reinhardRef.size(); ++i) {
        exposure = static_cast<float>(i) - 1.f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        Pixel(4, 4, {reinhardRef[i], reinhardRef[i], reinhardRef[i]});
        Pixel(0, 0, {reinhardRef[i], reinhardRef[i], reinhardRef[i]});
    }

    // Physical EV100 calibration and lens transmittance reciprocity.
    exposureMode         = RenderExposureMode::EV100;
    exposure             = 10.f;
    const float radiance = (1.2f * 1024.f * 0.18f) / 10000.f;
    geometryColor        = {radiance, radiance, radiance, 1.f};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {109, 109, 109});
    const auto legacy = Pixels({0, 1})->bytes;
    exposure          = 11.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {81, 81, 81});
    exposure = 9.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {141, 141, 141});

    exposure          = 10.f;
    lensTransmittance = 0.78f;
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

    // ACES fitted gray ramp and color space conversion.
    toneMap       = RenderToneMapMode::ACES_FITTED;
    geometryColor = {1, 1, 1, 1};
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    struct Sample {
        float luminance;
        int   encoded;
    };
    const std::array<Sample, 6> acesSamples{{{0.01f, 3}, {0.18f, 91}, {1.f, 206}, {10.f, 252}, {1024.f, 255}, {65536.f, 255}}};
    int                         previous = -1;
    for (const auto &sample : acesSamples) {
        SCOPED_TRACE(sample.luminance);
        exposure = std::log2(sample.luminance);
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto  *read   = Pixels({0, 1});
        const size_t center = (4 * read->extent.width + 4) * 4;
        for (size_t channel = 0; channel < 3; ++channel) {
            EXPECT_NEAR(read->bytes[center + channel], sample.encoded, 1);
            EXPECT_NEAR(read->bytes[center + channel], read->bytes[center], 1);
            EXPECT_EQ(read->bytes[channel], 0);
        }
        EXPECT_GE(read->bytes[center], previous);
        previous = read->bytes[center];
    }
    exposure      = 0.f;
    geometryColor = {1, 0, 0, 1};
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 1, 0};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {216, 0, 9});
    Pixel(0, 0, {90, 207, 47});
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 1};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {216, 0, 9});
    Pixel(0, 0, {0, 0, 204});

    // Calibrated filmic neutral ramp and captured UE 5.8 color anchors.
    toneMap       = RenderToneMapMode::FILMIC_CALIBRATED;
    geometryColor = {1, 1, 1, 1};
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    const std::array calibratedSamples{Sample{.01f, 5},  Sample{.05f, 44}, Sample{.18f, 118},   Sample{.3f, 157},
                                       Sample{1.f, 221}, Sample{3.f, 245}, Sample{65536.f, 255}};
    for (const auto &sample : calibratedSamples) {
        SCOPED_TRACE(sample.luminance);
        exposure = std::log2(sample.luminance);
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        Pixel(4, 4, {sample.encoded, sample.encoded, sample.encoded});
        Pixel(0, 0, {0, 0, 0});
    }
    exposure        = 0.f;
    geometryVisible = false;
    struct ColorAnchor {
        Vector3            color;
        std::array<int, 3> encoded;
        int                tolerance;
    };
    const std::array anchors{ColorAnchor{{.18f, .05984136f, 0}, {109, 52, 0}, 2},
                             ColorAnchor{{1, .332452f, 0}, {233, 169, 0}, 2},
                             ColorAnchor{{3, .997356f, 0}, {255, 229, 24}, 2},
                             ColorAnchor{{1, 0, 0}, {237, 0, 8}, 2},
                             ColorAnchor{{0, 1, 0}, {0, 233, 0}, 2},
                             ColorAnchor{{0, 0, 1}, {0, 13, 222}, 7},
                             ColorAnchor{{0, 1, 1}, {96, 224, 222}, 2},
                             ColorAnchor{{1, 0, 1}, {242, 58, 224}, 2}};
    for (const auto &anchor : anchors) {
        SCOPED_TRACE(testing::Message() << anchor.color.x << ":" << anchor.color.y << ":" << anchor.color.z);
        settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = anchor.color;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto *read = Pixels({0, 1});
        for (size_t channel = 0; channel < 3; ++channel)
            EXPECT_NEAR(read->bytes[channel], anchor.encoded[channel], anchor.tolerance);
    }
    toneMap         = RenderToneMapMode::REINHARD;
    geometryVisible = true;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(4, 4, {188, 188, 188});
    Pixel(0, 0, {0, 0, 0});
}

TEST_F(EnvironmentPhysicsNativeTest, PhysicalAtmosphereClearVacuumAndTransmittance)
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
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
    Pixel(4, 4, {155, 100, 0});
    Pixel(0, 0, {0, 255, 0});

    // Clear medium preserves scene and uses physical background (and reverts to analytic when steps=0).
    double elapsed = 0;
    {
        EnvironmentSettings clear;
        clear.values.physical.steps             = 8;
        clear.values.physical.atmosphereDensity = 0.f;
        clear.values.sky.horizon = clear.values.sky.zenith = clear.values.sky.ground = {0.2f, 0.4f, 0.8f};
        for (const uint32_t path : {0u, 1u}) {
            referenceMedium = path;
            for (const float density : {1.e-8f, 0.f}) {
                clear.values.physical.atmosphereDensity = density;
                ASSERT_NO_FATAL_FAILURE(RenderNext(clear, true, elapsed));
                Pixel(4, 4, {255, 0, 0});
                Pixel(0, 0, {0, 0, 0});
            }
        }
        clear.values.physical.steps = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(clear, true, elapsed));
        Pixel(4, 4, {255, 0, 0});
        Pixel(0, 0, {51, 102, 204});
    }

    // Independent RGB transmittance and dense volume energy bound.
    referenceMedium = 1;
    geometryColor   = {1, 1, 1, 1};
    {
        EnvironmentSettings rgb;
        rgb.values.physical.steps             = 32;
        rgb.values.physical.atmosphereDensity = 100.f;
        rgb.values.physical.rayleigh          = {0.002f, 0.004f, 0.008f};
        rgb.values.physical.mieScattering = rgb.values.physical.mieAbsorption = 0.f;
        rgb.values.physical.rayleighHeight                                    = 100000.f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(rgb, true, elapsed));
        Pixel(4, 3, {231, 209, 171});
    }
    geometryColor = {1, 0, 0, 1};
    {
        EnvironmentSettings dense;
        dense.values.physical.steps             = 8;
        dense.values.physical.atmosphereDensity = 0.f;
        dense.values.physical.volumetricFog     = true;
        dense.values.physical.fogAlbedo         = 0.25f;
        dense.values.physical.ambient           = 1.f;
        dense.values.fog.extinction             = 1000.f;
        dense.values.fog.baseHeight             = 0.f;
        dense.values.fog.scaleHeight            = 1.e6f;
        dense.values.fog.color                  = {1, 1, 1};
        ASSERT_NO_FATAL_FAILURE(RenderNext(dense, true, elapsed));
        Pixel(4, 4, {64, 64, 64});
    }

    // Daylight Rayleigh scattering, planet horizon below horizontal, and no authored ground emission.
    geometryVisible = false;
    updateCamera    = true;
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    {
        EnvironmentSettings day;
        day.values.physical.steps  = 48;
        day.celestial.enabled      = true;
        day.celestial.latitude     = 45.f;
        day.celestial.sunIntensity = 5.f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(day, true, elapsed));
        const auto *pixels = Pixels({0, 1});
        const auto  i      = (4 * 8 + 4) * 4;
        EXPECT_GT(pixels->bytes[i + 2], pixels->bytes[i]);
        EXPECT_GT(pixels->bytes[i + 2], 10u);
    }
    {
        EnvironmentSettings horizon;
        horizon.values.physical.steps         = 16;
        horizon.values.physical.rayleigh      = {0, 0, 0};
        horizon.values.physical.mieScattering = 0.f;
        horizon.values.physical.mieAbsorption = 0.000001f;
        horizon.values.sky.horizon = horizon.values.sky.zenith = horizon.values.sky.ground = {0, 0, 1};
        const float s = std::sin(0.005f), c = std::cos(0.005f), height = 1000.f;
        viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, c, -s, 0}, {0, s, c, 0}, {0, -c * height, s * height, 1}};
        ASSERT_NO_FATAL_FAILURE(RenderNext(horizon, true, elapsed));
        Pixel(4, 4, {0, 0, 0});

        outputExtent = {64, 64};
        SetLandscapeCamera(10);
        horizon.values.physical.steps   = 8;
        horizon.values.physical.ambient = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(horizon, true, elapsed));
        Pixel(32, 48, {0, 0, 0});
    }
}

TEST_F(EnvironmentPhysicsNativeTest, AtmosphereIncidentLutAndMultipleScattering)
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
    settings.celestial.sunColor = settings.celestial.moonColor = {1, 1, 1};
    settings.celestial.sunIntensity                            = 1;
    settings.celestial.moonIntensity                           = 0;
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

    // Independent double-precision ground/zenith quadrature anchor.
    exposureMode                = RenderExposureMode::RELATIVE_STOPS;
    exposure                    = 0.f;
    lensTransmittance           = 0.65f;
    physical.rayleigh           = {0.0000058f, 0.0000135f, 0.0000331f};
    physical.rayleighHeight     = 8000;
    physical.mieScattering      = 0.000003f;
    physical.mieAbsorption      = 0.000001f;
    physical.mieHeight          = 1200;
    physical.planetRadius       = 6360000;
    physical.atmosphereHeight   = 80000;
    settings.celestial.sunIntensity = 10000;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    {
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

    // Tracks sun/moon reciprocity, density, and altitude.
    exposureMode                    = RenderExposureMode::EV100;
    exposure                        = 10;
    lensTransmittance               = 0.78f;
    settings                        = EnvironmentSettings{};
    settings.values.physical.steps  = 32;
    settings.values.physical.ambient = 0;
    settings.celestial.enabled       = true;
    settings.celestial.unit          = CelestialLightUnit::LUX;
    settings.celestial.latitude      = 0;
    settings.celestial.sunColor = settings.celestial.moonColor = {1, 1, 1};
    settings.celestial.sunIntensity                            = 1024;
    settings.celestial.moonIntensity                           = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto original = Pixels({0, 1})->bytes;
    const auto center   = (4 * 8 + 4) * 4;
    ASSERT_GT(original[center], 10u);
    ASSERT_LT(original[center + 2], 240u);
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

    // Quadratic thin limit of multiple scattering source.
    exposure            = 0;
    mediumLightingProbe = MediumLightingProbeInput{{0, 0, 0, 1.e9f}, 1};
    auto &thin          = settings.values.physical;
    thin.planetRadius   = 100000;
    thin.atmosphereHeight = 1000;
    thin.rayleighHeight   = 100000;
    thin.rayleigh         = {0.000001f, 0.000001f, 0.000001f};
    thin.mieScattering = thin.mieAbsorption = 0;
    settings.celestial.sunIntensity         = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto full = Pixels({0, 1})->bytes[center];
    ASSERT_GT(full, 30u);
    ASSERT_LT(full, 240u);
    thin.atmosphereDensity = 0.5f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto half = Pixels({0, 1})->bytes[center];
    ASSERT_GT(half, 8u);
    ASSERT_LT(half, full);
    EXPECT_NEAR(ExposedLinearFromReinhardByte(full) / ExposedLinearFromReinhardByte(half), 4.0, 0.45);
}

TEST_F(EnvironmentPhysicsNativeTest, CloudScatteringLookupsAndGroundReflection)
{
    auto settings       = CloudLightingProbeSettings();
    mediumLightingProbe = MediumLightingProbeInput{{0, 2000, 0, 1}, 20};
    ASSERT_NO_FATAL_FAILURE(Render(settings, false));
    double elapsed = 0;

    // 1. Cloud scattering LUT numerical anchors (modes 4, 5, 6).
    struct Anchor {
        uint32_t mode;
        float    optical, cosine, albedo, g;
        double   expected;
    };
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
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto &bytes = Pixels({0, 1})->bytes;
        ASSERT_GE(bytes.size(), 12u);
        for (size_t channel = 0; channel < 3; ++channel) {
            const float actual = DecodeProbeFloat(bytes.data() + channel * 4);
            ASSERT_TRUE(std::isfinite(actual));
            EXPECT_NEAR(actual, anchor.expected, (anchor.mode == 5 ? 2.e-11 : 2.e-5) + anchor.expected * .002);
        }
    }

    // 2. Vertical optical depth stops at ground and preserves thick columns.
    settings            = CloudLightingProbeSettings();
    mediumLightingProbe = MediumLightingProbeInput{{0, 2000, 0, 1}, 23};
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
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto      &bytes = Pixels({0, 1})->bytes;
        const std::array expected{column.expected.x, column.expected.y};
        for (size_t channel = 0; channel < expected.size(); ++channel)
            EXPECT_NEAR(DecodeProbeFloat(bytes.data() + channel * 4), expected[channel], .0001 + expected[channel] * .0001);
    }

    // 3. Analytic fog range does not change cloud surface lighting; distant cloud vertical profile.
    settings                       = CloudLightingProbeSettings();
    settings.values.fog.extinction = 0.001f;
    referenceMedium                = 0;
    mediumLightingProbe            = MediumLightingProbeInput{{0, 0, 0, 1}, 27};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto  fogRef       = Pixels({0, 1})->bytes;
    const float transmission = DecodeProbeFloat(fogRef.data());
    ASSERT_GT(transmission, 0.f);
    ASSERT_LT(transmission, 1.f);
    for (const float range : {1000.f, 2000.f, 3000.f}) {
        settings.values.fog.maxDistance = range;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        EXPECT_EQ(Pixels({0, 1})->bytes, fogRef);
    }
    settings.values.physical.volumetricFog = true;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_LT(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), transmission);

    referenceMedium     = 1;
    mediumLightingProbe = MediumLightingProbeInput{{0, 0, 0, 1}, 26, {0, 0, 1, 0}};
    {
        EnvironmentSettings distant;
        auto               &v        = distant.values;
        v.physical.steps             = 32;
        v.physical.atmosphereDensity = 0.f;
        v.physical.cloudThickness    = 1000.f;
        v.physical.cloudExtinction   = 0.0012f;
        v.physical.cloudAlbedo       = 0.f;
        v.physical.ambient           = 0.f;
        v.clouds.height              = 1500.f;
        v.clouds.coverage            = 1.f;
        v.fog.maxDistance            = 100000.f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(distant, true, elapsed));
        const double expected = std::exp(-0.0012 * 1000.0 * (1.0 - 0.15 / 2.0 - 0.20 / 2.0));
        EXPECT_NEAR(DecodeProbeFloat(Pixels({0, 1})->bytes.data()), expected, 1.0 / 255.0);
    }

    // 4. Azimuth redistribution preserves ring energy across 64 angles.
    updateCamera                 = true;
    outputExtent                 = {192, 1};
    settings                     = CloudLightingProbeSettings();
    settings.values.clouds.color = {1, .5f, .1f};
    mediumLightingProbe          = MediumLightingProbeInput{{0, 2000, 0, 1}, 24, {1.65f, .819152f, .325f, 0}};
    struct RingSample {
        float optical, lightCosine, viewCosine, g;
        bool  isotropic;
    };
    const std::array ringSamples{RingSample{1.65f, .819152f, .325f, .7f, false}, RingSample{1.65f, -.819152f, -.325f, .7f, false},
                                 RingSample{1.65f, .819152f, .325f, 0, true}, RingSample{1.65f, 1, .325f, .7f, true},
                                 RingSample{16, .01f, .01f, .95f, false}};
    for (const auto &sample : ringSamples) {
        mediumLightingProbe->opticalView         = {sample.optical, sample.lightCosine, sample.viewCosine, 0};
        settings.values.physical.cloudAnisotropy = sample.g;
        ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
        const auto *read = Pixels({0, 1});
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

    // 5. Cloud multiple scattering tracking, quadratic thin limit, and ground Lambert reflection + cloud shadow.
    outputExtent        = {8, 8};
    hdr                 = true;
    settings            = CloudLightingProbeSettings();
    mediumLightingProbe = MediumLightingProbeInput{{0, 2000, 0, 1000}, 2, {1, 1, 1, 0}};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto original = Pixels({0, 1})->bytes;
    const auto center   = (4 * 8 + 4) * 4;
    ASSERT_GT(original[center], 20u);
    ASSERT_LT(original[center], 240u);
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
    {
        const auto &colored = Pixels({0, 1})->bytes;
        EXPECT_GT(colored[center], colored[center + 1]);
        EXPECT_GT(colored[center + 1], 0u);
        EXPECT_EQ(colored[center + 2], 0u);
    }
    settings.values.clouds.color = {1, 1, 1};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(original, 0));

    settings                                 = CloudLightingProbeSettings();
    settings.values.physical.cloudExtinction = 1.e-10f;
    mediumLightingProbe                      = MediumLightingProbeInput{{0, 2000, 0, 1.e16f}, 2, {5.e-8f, 5.e-8f, 1, 0}};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto full = Pixels({0, 1})->bytes[center];
    ASSERT_GT(full, 15u);
    ASSERT_LT(full, 240u);
    settings.values.physical.cloudExtinction *= .5f;
    mediumLightingProbe->opticalView.x *= .5f;
    mediumLightingProbe->opticalView.y *= .5f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto half = Pixels({0, 1})->bytes[center];
    ASSERT_GT(half, 3u);
    ASSERT_LT(half, full);
    EXPECT_NEAR(ExposedLinearFromReinhardByte(full) / ExposedLinearFromReinhardByte(half), 4.0, .35);

    cloudMultipleScattering                  = 0;
    groundAlbedo                             = {.18f, .18f, .18f};
    settings                                 = CloudLightingProbeSettings();
    settings.values.physical.cloudAnisotropy = 0;
    settings.values.physical.cloudExtinction = 1.e-8f;
    mediumLightingProbe                      = MediumLightingProbeInput{{0, 1500, 0, 10}, 3, {0, 0, 1, 0}};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto lambertBytes = Pixels({0, 1})->bytes;
    const auto code         = lambertBytes[center];
    ASSERT_GT(code, 10u);
    ASSERT_LT(code, 240u);
    const double actual       = ExposedLinearFromReinhardByte(code);
    const double quantization = ExposedLinearFromReinhardByte(code + 1) - actual;
    EXPECT_NEAR(actual, 10.0 * .18 / (2.0 * 3.141592653589793), quantization + .001);
    settings.values.physical.cloudExtinction = .001f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto shadow = Pixels({0, 1})->bytes[center];
    ASSERT_GT(shadow, 1u);
    EXPECT_LT(shadow, code);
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
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(lambertBytes, 1));
    groundAlbedo = {};
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes[center], 0u);
    groundAlbedo                     = {.18f, .18f, .18f};
    settings.celestial.moonIntensity = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes[center], 0u);
}

TEST_F(EnvironmentPhysicsNativeTest, VolumeCloudVisibilityBoundsAndCameraMotion)
{
    // 1. Multiple scattering and ground albedo controls reach production transport.
    hdr                                      = true;
    cloudMultipleScattering                  = 0;
    auto settings                            = CloudLightingProbeSettings();
    settings.values.physical.cloudAnisotropy = 0;
    settings.celestial.latitude              = 45;
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {};
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    ASSERT_NO_FATAL_FAILURE(Render(settings, true));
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
    groundAlbedo            = {};
    cloudMultipleScattering = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(single, 0));

    // 2. Visible from below, inside (with geometry), and above + sample budget boundary continuity.
    hdr                     = false;
    cloudMultipleScattering = 1;
    updateCamera            = true;
    geometryVisible         = false;
    {
        EnvironmentSettings cloud;
        auto               &v        = cloud.values;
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
        ASSERT_NO_FATAL_FAILURE(RenderNext(cloud, true, elapsed));
        EXPECT_GT(Pixels({0, 1})->bytes[center], 150u);
        EXPECT_NEAR(Pixels({0, 1})->bytes[center + 2], Pixels({0, 1})->bytes[center], 1);

        // Above camera looking down.
        viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, -1, 0}, {0, 1, 0, 0}, {0, 0, 6, 1}};
        ASSERT_NO_FATAL_FAILURE(RenderNext(cloud, true, elapsed));
        EXPECT_GT(Pixels({0, 1})->bytes[center], 150u);
        EXPECT_NEAR(Pixels({0, 1})->bytes[center + 2], Pixels({0, 1})->bytes[center], 1);

        // Sample budget boundary does not jump.
        viewCamera.view          = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
        v.physical.steps         = 40;
        v.physical.ambient       = 0.5f;
        v.physical.cloudThickness = 1.99999f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(cloud, true, elapsed));
        const auto before         = Pixels({0, 1})->bytes;
        v.physical.cloudThickness = 2.00001f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(cloud, true, elapsed));
        EXPECT_EQ(Pixels({0, 1})->bytes, before);

        // Inside camera with foreground geometry.
        geometryVisible           = true;
        viewCamera.view           = RenderIdentityMatrix();
        v.physical.steps          = 32;
        v.physical.ambient        = 1.f;
        v.physical.cloudThickness = 4.f;
        v.clouds.height           = -2.f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(cloud, true, elapsed));
        Pixel(4, 4, {255, 100, 100});
    }

    // 3. Curved cloud horizon is independent of fog range.
    geometryVisible = false;
    outputExtent    = {64, 64};
    SetLandscapeCamera(100.f);
    {
        EnvironmentSettings horizon;
        auto               &v        = horizon.values;
        v.physical.steps             = 32;
        v.physical.atmosphereDensity = 0;
        v.physical.cloudExtinction   = 0.01f;
        v.physical.cloudAlbedo = v.physical.ambient = 1;
        v.clouds.coverage                           = 1;
        v.clouds.height                             = 1500;
        v.fog.maxDistance                           = 1000;
        v.sky.horizon = v.sky.zenith = v.sky.ground = {1, 1, 1};
        ASSERT_NO_FATAL_FAILURE(RenderNext(horizon, true, elapsed));
        EXPECT_GT(Pixels({0, 1})->bytes[(31 * 64 + 32) * 4], 150u);
        const auto original = Pixels({0, 1})->bytes;
        for (float range : {10000.f, 100000.f, 1000000.f}) {
            v.fog.maxDistance = range;
            ASSERT_NO_FATAL_FAILURE(RenderNext(horizon, true, elapsed));
            EXPECT_EQ(Pixels({0, 1})->bytes, original);
        }
    }

    // 4. Cloud interior uses remaining optical depth across reference and realtime paths.
    outputExtent = {1, 1};
    hdr          = true;
    exposureMode = RenderExposureMode::EV100;
    exposure     = 15;
    SetLandscapeCamera(2000);
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, -2000, 1}};
    {
        auto interior                              = PhysicalProfileSettings("cloud-low");
        interior.values.physical.lightSteps        = 16;
        interior.values.physical.atmosphereDensity = 0;
        interior.values.clouds.coverage            = 1;
        interior.values.sky.horizon = interior.values.sky.zenith = interior.values.sky.ground = {};
        interior.celestial.moonIntensity                                                      = 0;
        referenceMedium                                                                       = 1;
        ASSERT_NO_FATAL_FAILURE(RenderNext(interior, true, elapsed));
        const auto refBytes = Pixels({0, 1})->bytes;
        EXPECT_GT(refBytes[0], 5u);
        EXPECT_LT(refBytes[0], 250u);
        referenceMedium = 0;
        ASSERT_NO_FATAL_FAILURE(RenderNext(interior, true, elapsed));
        ASSERT_NO_FATAL_FAILURE(ExpectPixelsNear(refBytes, 3));
    }

    // 5. Camera crossings (below, base, interior, above), cuts, resize, time, and reference switch are reproducible.
    outputExtent    = {65, 49};
    referenceMedium = 0;
    SetLandscapeCamera(100);
    auto scene = PhysicalProfileSettings("cloud-low");
    ASSERT_NO_FATAL_FAILURE(RenderNext(scene, true, elapsed));
    const auto original = Pixels({0, 1})->bytes;
    for (const float height : {1500.f, 2200.f, 3300.f}) {
        SetLandscapeCamera(height);
        viewCamera.cameraPosition.x = height * 0.5f;
        viewCamera.view.v[12]       = -viewCamera.cameraPosition.x;
        ASSERT_NO_FATAL_FAILURE(RenderNext(scene, true, elapsed));
        const auto cut = Pixels({0, 1})->bytes;
        EXPECT_NE(cut, original);
        ASSERT_NO_FATAL_FAILURE(RenderNext(scene, true, elapsed));
        EXPECT_EQ(Pixels({0, 1})->bytes, cut);
    }
    outputExtent = {67, 51};
    SetLandscapeCamera(100);
    scene.celestial.hour = 17.5f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(scene, true, elapsed));
    ASSERT_EQ(Pixels({0, 1})->bytes.size(), 67u * 51u * 4u);
    const auto resized = Pixels({0, 1})->bytes;
    referenceMedium    = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(scene, true, elapsed));
    referenceMedium = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(scene, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes, resized);
    outputExtent         = {65, 49};
    scene.celestial.hour = 12;
    SetLandscapeCamera(100);
    ASSERT_NO_FATAL_FAILURE(RenderNext(scene, true, elapsed));
    EXPECT_EQ(Pixels({0, 1})->bytes, original);
}

TEST_F(EnvironmentPhysicsNativeTest, PhysicalSolarDiskAndSurfaceExposureReciprocity)
{
    outputExtent   = {257, 129};
    infiniteGround = litGround = productionGround = hdr = true;
    groundGrid                                          = false;
    groundTint                                          = {0.18f, 0.18f, 0.18f, 1.f};
    exposureMode                                        = RenderExposureMode::EV100;
    exposure                                            = 32;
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

    // Low sun preserves full-resolution disk between four integration samples.
    updateCamera = true;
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
    referenceMedium = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    const auto       lowSun = Pixels({0, 1})->bytes;
    constexpr size_t center = (63 * 255 + 127) * 4;
    EXPECT_GT(lowSun[center], 5u);
    EXPECT_LT(lowSun[center], 250u);
    referenceMedium = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    for (size_t channel = 0; channel < 3; ++channel)
        EXPECT_NEAR(Pixels({0, 1})->bytes[center + channel], lowSun[center + channel], 2);

    // Small angular radius and relative-stop HDR solar disk energy.
    outputExtent    = {1, 1};
    referenceMedium = 1;
    SetLandscapeCamera(0);
    viewCamera.view = Matrix4{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}};
    {
        EnvironmentSettings disk;
        disk.values.physical.steps             = 8;
        disk.values.physical.atmosphereDensity = 0;
        disk.values.physical.ambient           = 0;
        disk.values.sky.horizon = disk.values.sky.zenith = disk.values.sky.ground = {};
        disk.celestial.enabled                                                    = true;
        disk.celestial.unit                                                       = CelestialLightUnit::LUX;
        disk.celestial.latitude                                                   = 0;
        disk.celestial.sunColor                                                   = {1, 1, 1};
        disk.celestial.sunIntensity                                               = 120000;
        disk.celestial.moonIntensity                                              = 0;
        disk.celestial.sunRadius                                                  = 0.0001f;
        ASSERT_NO_FATAL_FAILURE(RenderNext(disk, true, elapsed));
        Pixel(0, 0, {255, 255, 255});

        exposureMode             = RenderExposureMode::RELATIVE_STOPS;
        exposure                 = -16;
        disk.celestial.sunRadius = EnvironmentSettings{}.celestial.sunRadius;
        disk.celestial.unit      = EnvironmentSettings{}.celestial.unit;
        disk.celestial.sunIntensity = 10.f;
        const auto checkDisk        = [&](double beam) {
            const double r        = disk.celestial.sunRadius;
            const double radiance = beam / (3.141592653589793 * std::sin(r) * std::sin(r));
            EXPECT_GT(radiance, 65504.0);
            const double expVal = radiance * std::exp2(-16.0);
            const double mapped = expVal / (1.0 + expVal);
            const int    expByte = static_cast<int>(std::lround(255.0 * (1.055 * std::pow(mapped, 1.0 / 2.4) - 0.055)));
            Pixel(0, 0, {expByte, expByte, expByte});
        };
        ASSERT_NO_FATAL_FAILURE(RenderNext(disk, true, elapsed));
        checkDisk(10.0);
        disk.celestial.unit         = CelestialLightUnit::LUX;
        disk.celestial.sunIntensity = 120000;
        ASSERT_NO_FATAL_FAILURE(RenderNext(disk, true, elapsed));
        checkDisk(120000.0 / 10000.0);
    }

    // Physical surface light and EV100 exposure reciprocity across reference and realtime paths.
    outputExtent = {64, 64};
    exposureMode = RenderExposureMode::EV100;
    exposure     = 15.f;
    SetLandscapeCamera(10.f);
    {
        EnvironmentSettings surf;
        surf.values.physical.steps             = 32;
        surf.values.physical.atmosphereDensity = 1;
        surf.values.physical.ambient           = 0;
        surf.celestial.enabled                 = true;
        surf.celestial.unit                    = CelestialLightUnit::LUX;
        surf.celestial.latitude                = 0;
        surf.celestial.sunColor                = {1, 1, 1};
        surf.celestial.sunIntensity            = 120000;
        surf.celestial.moonIntensity           = 0;
        referenceMedium                        = 1;
        ASSERT_NO_FATAL_FAILURE(RenderNext(surf, true, elapsed));
        const auto refImg = Pixels({0, 1})->bytes;
        EXPECT_GT(refImg[(48 * 64 + 32) * 4], 50u);
        EXPECT_LT(refImg[(48 * 64 + 32) * 4], 180u);
        for (const uint32_t path : {1u, 0u}) {
            SCOPED_TRACE(path);
            referenceMedium             = path;
            surf.celestial.sunIntensity = 120000;
            exposure                    = 15;
            ASSERT_NO_FATAL_FAILURE(RenderNext(surf, true, elapsed));
            const auto before = Pixels({0, 1})->bytes;
            surf.celestial.sunIntensity *= 2;
            exposure += 1;
            ASSERT_NO_FATAL_FAILURE(RenderNext(surf, true, elapsed));
            const auto &after          = Pixels({0, 1})->bytes;
            uint32_t    pathDifference = 0, reciprocityDifference = 0;
            for (uint32_t y = 40; y < 60; ++y)
                for (uint32_t x = 8; x < 56; ++x)
                    for (uint32_t c = 0; c < 3; ++c) {
                        const auto index      = (y * 64 + x) * 4 + c;
                        pathDifference        = std::max(pathDifference, static_cast<uint32_t>(std::abs(int(refImg[index]) - int(before[index]))));
                        reciprocityDifference = std::max(reciprocityDifference, static_cast<uint32_t>(std::abs(int(before[index]) - int(after[index]))));
                    }
            EXPECT_LE(pathDifference, 3u);
            EXPECT_LE(reciprocityDifference, 1u);
        }
    }
}

TEST_F(EnvironmentPhysicsNativeTest, GroundClippingAndReferenceFill)
{
    outputExtent   = {64, 64};
    infiniteGround = litGround = true;
    groundGrid                 = false;
    groundTint                 = {1, 0, 0, 1};
    groundSkyRadiance          = {1, 1, 1};
    SetLandscapeCamera(10.f);
    EnvironmentSettings settings;
    auto               &v             = settings.values;
    v.physical.steps                  = 32;
    v.physical.atmosphereDensity      = 0.f;
    v.fog.maxDistance                 = 1000.f;
    v.sky.horizon = v.sky.zenith = v.sky.ground = {0, 0, 1};
    settings.celestial.sunIntensity   = 0.f;
    settings.celestial.moonIntensity  = 0.f;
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

    // Ground reference tracks sun, moon, and sky fill without unnecessary material revision bumps.
    groundTint                    = {0.18f, 0.18f, 0.18f, 1.f};
    groundSkyRadiance             = {0.2f, 0.2f, 0.2f};
    settings                      = EnvironmentSettings{};
    settings.values.sky.horizon = settings.values.sky.zenith = settings.values.sky.ground = {0, 0, 0};
    settings.celestial.enabled                                                            = true;
    settings.celestial.latitude                                                           = 0.f;
    settings.celestial.sunColor = settings.celestial.moonColor = {1, 1, 1};
    settings.celestial.sunIntensity                            = 3.14159265f;
    settings.celestial.moonIntensity                           = 0.f;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    Pixel(32, 48, {55, 55, 55});
    const auto initialMaterialVersion = groundMaterial.resource.revision;
    settings.celestial.hour           = 0.f;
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

TEST_F(EnvironmentPhysicsNativeTest, CloudShadowedAirAvoidsCoherentBands)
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
}

TEST_F(EnvironmentLookupQualityNativeTest, UncachedLightingRetainsReducedIntegrationAndReferenceOverride)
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
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.integrate", 1));

    double elapsed  = 0;
    referenceMedium = 1;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectStageQuality(false, 1));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.cloudOpticalDepth = 0}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.integrate", 0));

    referenceMedium = 0;
    ASSERT_NO_FATAL_FAILURE(RenderNext(settings, true, elapsed));
    ASSERT_NO_FATAL_FAILURE(ExpectStageQuality(false, 3));
    ASSERT_NO_FATAL_FAILURE(ExpectLookupFrame({.cloudOpticalDepth = 0}));
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.integrate", 1));
}

TEST_F(EnvironmentLookupQualityNativeTest, CustomQualityUsesRequestedLookupsAndCacheBudgetWithFiniteLighting)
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
    ASSERT_NO_FATAL_FAILURE(ExpectProfilePasses("weather.volume.integrate", 0));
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

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new WeatherNativeTestEnvironment());
    return RUN_ALL_TESTS();
}
