#include "RendererRuntimeTestSupport.h"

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

INSTANTIATE_TEST_SUITE_P(WindowsBenchmark, RendererRuntimeBenchmarkTest, testing::Values(0u, 1u, 2u));
