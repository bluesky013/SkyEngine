#include <particle/render/ParticleRenderFeature.h>

#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <particle/render/ParticleRenderPayload.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>

namespace sky::particle {
    namespace {
        constexpr uint32_t kMaxAssetMeshVertices = 16380u; // multiple of 3 (triangles)

        std::vector<Vector4> ExtractMeshVertices(const aurora::SceneMeshResources &resources)
        {
            if (resources.parts.empty())
                return {};
            const auto &part = resources.parts.front();
            const auto  pIt  = std::ranges::find_if(resources.payloads,
                                                    [&](const auto &v) { return v && v->resource == part.mesh.resource && v->mesh; });
            if (pIt == resources.payloads.end())
                return {};
            const auto &payload = *(*pIt);
            const auto &mesh    = *payload.mesh;
            if (mesh.lods.empty())
                return {};

            const aurora::RasterVertexAttribute *posAttr  = nullptr;
            const aurora::RasterVertexAttribute *normAttr = nullptr;
            const aurora::RasterVertexAttribute *uvAttr   = nullptr;
            for (const auto &attr : mesh.attributes) {
                if (attr.semantic == "POSITION" && attr.semanticIndex == 0u && attr.format == aurora::Format::F_RGB32)
                    posAttr = &attr;
                else if (attr.semantic == "NORMAL" && attr.semanticIndex == 0u && attr.format == aurora::Format::F_RGB32)
                    normAttr = &attr;
                else if (attr.semantic == "TEXCOORD" && attr.semanticIndex == 0u && attr.format == aurora::Format::F_RG32)
                    uvAttr = &attr;
            }
            if (!posAttr || posAttr->binding >= mesh.streams.size())
                return {};
            const auto &posStream = mesh.streams[posAttr->binding];
            if (posStream.stride < 12u || posAttr->offset > posStream.stride - 12u || posStream.offset > payload.bytes.size() ||
                posStream.size > payload.bytes.size() - posStream.offset)
                return {};
            const uint32_t maxVerts = static_cast<uint32_t>(posStream.size / posStream.stride);
            if (maxVerts == 0u)
                return {};

            const auto readPos = [&](uint32_t vi) -> Vector3 {
                const size_t rel = static_cast<size_t>(vi) * posStream.stride + posAttr->offset;
                if (rel + 12u > posStream.size)
                    return {0.f, 0.f, 0.f};
                Vector3 p;
                std::memcpy(&p, payload.bytes.data() + posStream.offset + rel, 12u);
                return p;
            };
            const auto readNorm = [&](uint32_t vi, bool &ok) -> Vector3 {
                ok = false;
                if (!normAttr || normAttr->binding >= mesh.streams.size())
                    return {0.f, 1.f, 0.f};
                const auto &st = mesh.streams[normAttr->binding];
                if (st.stride < 12u || normAttr->offset > st.stride - 12u || st.offset > payload.bytes.size() ||
                    st.size > payload.bytes.size() - st.offset)
                    return {0.f, 1.f, 0.f};
                const size_t rel = static_cast<size_t>(vi) * st.stride + normAttr->offset;
                if (rel + 12u > st.size)
                    return {0.f, 1.f, 0.f};
                Vector3 n;
                std::memcpy(&n, payload.bytes.data() + st.offset + rel, 12u);
                ok = true;
                return n;
            };
            const auto readUv = [&](uint32_t vi) -> Vector2 {
                if (!uvAttr || uvAttr->binding >= mesh.streams.size())
                    return {0.f, 0.f};
                const auto &st = mesh.streams[uvAttr->binding];
                if (st.stride < 8u || uvAttr->offset > st.stride - 8u || st.offset > payload.bytes.size() ||
                    st.size > payload.bytes.size() - st.offset)
                    return {0.f, 0.f};
                const size_t rel = static_cast<size_t>(vi) * st.stride + uvAttr->offset;
                if (rel + 8u > st.size)
                    return {0.f, 0.f};
                Vector2 uv;
                std::memcpy(&uv, payload.bytes.data() + st.offset + rel, 8u);
                return uv;
            };

            const auto    &lod        = mesh.lods.front();
            const auto    &draw       = lod.sections.empty() ? lod.command : lod.sections.front();
            const uint32_t indexCount = std::min(draw.indexCount, kMaxAssetMeshVertices);
            const uint32_t triCount   = indexCount / 3u;
            if (triCount == 0u || lod.offset > payload.bytes.size() || lod.size > payload.bytes.size() - lod.offset)
                return {};

            const size_t indexStride = (lod.type == aurora::IndexType::U16) ? 2u : 4u;
            const auto   readIndex   = [&](uint32_t k) -> uint32_t {
                const size_t elemIdx = static_cast<size_t>(draw.firstIndex) + k;
                if (elemIdx >= lod.size / indexStride)
                    return 0u;
                const size_t off = static_cast<size_t>(lod.offset) + elemIdx * indexStride;
                int64_t      idx = 0;
                if (lod.type == aurora::IndexType::U16) {
                    uint16_t raw = 0u;
                    std::memcpy(&raw, payload.bytes.data() + off, 2u);
                    idx = static_cast<int64_t>(raw) + draw.vertexOffset;
                } else {
                    uint32_t raw = 0u;
                    std::memcpy(&raw, payload.bytes.data() + off, 4u);
                    idx = static_cast<int64_t>(raw) + draw.vertexOffset;
                }
                return (idx >= 0 && idx < static_cast<int64_t>(maxVerts)) ? static_cast<uint32_t>(idx) : 0u;
            };

            std::vector<Vector4> verts;
            verts.reserve(static_cast<size_t>(triCount) * 6u);
            for (uint32_t t = 0u; t < triCount; ++t) {
                const uint32_t i0 = readIndex(t * 3u + 0u);
                const uint32_t i1 = readIndex(t * 3u + 1u);
                const uint32_t i2 = readIndex(t * 3u + 2u);
                const Vector3  p0 = readPos(i0);
                const Vector3  p1 = readPos(i1);
                const Vector3  p2 = readPos(i2);
                bool           hasN0 = false, hasN1 = false, hasN2 = false;
                Vector3        n0 = readNorm(i0, hasN0);
                Vector3        n1 = readNorm(i1, hasN1);
                Vector3        n2 = readNorm(i2, hasN2);
                if (!hasN0 || !hasN1 || !hasN2) {
                    const Vector3 e1{p1.x - p0.x, p1.y - p0.y, p1.z - p0.z};
                    const Vector3 e2{p2.x - p0.x, p2.y - p0.y, p2.z - p0.z};
                    Vector3       fn{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
                    const float   l = std::sqrt(fn.x * fn.x + fn.y * fn.y + fn.z * fn.z);
                    fn              = (l > 1e-6f) ? Vector3{fn.x / l, fn.y / l, fn.z / l} : Vector3{0.f, 1.f, 0.f};
                    if (!hasN0) n0 = fn;
                    if (!hasN1) n1 = fn;
                    if (!hasN2) n2 = fn;
                }
                const Vector2 uv0 = readUv(i0);
                const Vector2 uv1 = readUv(i1);
                const Vector2 uv2 = readUv(i2);
                verts.push_back({p0.x, p0.y, p0.z, uv0.x});
                verts.push_back({n0.x, n0.y, n0.z, uv0.y});
                verts.push_back({p1.x, p1.y, p1.z, uv1.x});
                verts.push_back({n1.x, n1.y, n1.z, uv1.y});
                verts.push_back({p2.x, p2.y, p2.z, uv2.x});
                verts.push_back({n2.x, n2.y, n2.z, uv2.y});
            }
            return verts;
        }
    } // namespace

    void ParticleRenderSource::Submit(std::shared_ptr<const ParticleRenderFrame> frame)
    {
        if (!frame || !frame->world)
            return;
        auto &pending = pendingGpuByWorld[frame->world];
        for (const auto &gpu : frame->gpuFrames) {
            if (!gpu.instanceId)
                continue;
            auto &acc = pending[gpu.instanceId];
            if (gpu.resetRequested) {
                acc                = {};
                acc.resetRequested = true;
            }
            const uint32_t cap        = std::max(1u, gpu.frameHeader.capacity);
            const uint64_t summed     = static_cast<uint64_t>(acc.spawnCount) + gpu.frameHeader.spawnCount;
            acc.spawnCount            = static_cast<uint32_t>(std::min<uint64_t>(cap, summed));
            if (gpu.simulateThisFrame)
                acc.accumulatedDt = std::min(acc.accumulatedDt + std::max(0.f, gpu.frameHeader.emitterVelocityDt.w), 0.1f);
            acc.simulate = acc.simulate || gpu.simulateThisFrame;
            const auto sameRuleConfig = [](const GpuSubEmitterSpawnHeader &a, const GpuSubEmitterSpawnHeader &b) noexcept {
                return a.triggerFilter == b.triggerFilter && a.spawnPerEvent == b.spawnPerEvent && a.inheritColor == b.inheritColor &&
                       a.probability == b.probability && a.inheritVel == b.inheritVel && a.inheritSize == b.inheritSize;
            };
            for (const auto &link : gpu.incomingSubEmitters) {
                if (link.sourceInstanceId) {
                    // Deduplicate by logical link identity (excluding per-tick ruleSeed) so coalesced ticks never multiply GPU sub-emitter passes.
                    const auto it = std::find_if(acc.incomingSubEmitters.begin(), acc.incomingSubEmitters.end(), [&](const auto &ex) {
                        return ex.sourceInstanceId == link.sourceInstanceId && sameRuleConfig(ex.rule, link.rule);
                    });
                    if (it == acc.incomingSubEmitters.end())
                        acc.incomingSubEmitters.push_back(link);
                    else
                        it->rule = link.rule;
                } else if (!link.cpuEvents.empty()) {
                    const auto it = std::find_if(acc.incomingSubEmitters.begin(), acc.incomingSubEmitters.end(), [&](const auto &ex) {
                        return !ex.sourceInstanceId && sameRuleConfig(ex.rule, link.rule);
                    });
                    if (it == acc.incomingSubEmitters.end()) {
                        acc.incomingSubEmitters.push_back(link);
                    } else {
                        const size_t avail = (it->cpuEvents.size() < MAX_PARTICLE_EVENTS_PER_FRAME)
                                                 ? (MAX_PARTICLE_EVENTS_PER_FRAME - it->cpuEvents.size())
                                                 : 0u;
                        const size_t take  = std::min(avail, link.cpuEvents.size());
                        it->cpuEvents.insert(it->cpuEvents.end(), link.cpuEvents.begin(), link.cpuEvents.begin() + static_cast<ptrdiff_t>(take));
                        it->rule.eventCount = static_cast<uint32_t>(it->cpuEvents.size());
                    }
                }
            }
        }
        frames[frame->world] = std::move(frame);
    }

    void ParticleRenderSource::RequestRetire()
    {
        views.clear();
        pendingGpuByWorld.clear();
        consumedGpuRevisionByWorld.clear();
        meshCache.clear();
        gpuCapsReady.store(false, std::memory_order_relaxed);
        if (registeredScene.IsValid())
            aurora::SceneExtensionRetirementQueue::Get()->Request(id, registeredScene);
    }

    void ParticleRenderSource::RemoveWorld(const Uuid &world)
    {
        frames.erase(world);
        pendingGpuByWorld.erase(world);
        consumedGpuRevisionByWorld.erase(world);
    }

    bool ParticleRenderSource::GetView(const Uuid &world, ParticleViewInfo &value) const
    {
        const auto found = views.find(world);
        if (found == views.end() || found->second.empty())
            return false;
        value = found->second.front().info;
        return value.valid;
    }

    std::vector<ParticleViewInfo> ParticleRenderSource::GetViews(const Uuid &world) const
    {
        std::vector<ParticleViewInfo> result;
        if (const auto found = views.find(world); found != views.end()) {
            for (const auto &binding : found->second)
                result.push_back(binding.info);
        }
        return result;
    }

    ParticleGpuCapabilities ParticleRenderSource::GetCapabilities() const noexcept
    {
        const bool ready = gpuCapsReady.load(std::memory_order_relaxed);
        return ParticleGpuCapabilities{ready, ready, ready, ready};
    }

    std::optional<aurora::RendererError> ParticleRenderSource::BuildAdditions(const aurora::SceneExtensionSourceContext          &context,
                                                                              std::span<const aurora::RenderResourceKey>          previous,
                                                                              aurora::FramePacket                                &additions,
                                                                              std::unordered_map<Uuid, std::vector<ViewBinding>> &nextViews,
                                                                              std::vector<aurora::RenderResourceKey>             &used,
                                                                              std::unordered_map<Uuid, std::vector<Uuid>>        &emittedGpuByWorld,
                                                                              std::vector<Uuid>                                  &usedMeshIds)
    {
        std::vector<ParticleRenderTexture> textures;
        std::vector<ParticleRenderMesh>    meshes;

        const auto ensureTexture = [&](const Uuid &texId) -> std::optional<aurora::RendererError> {
            if (std::any_of(textures.begin(), textures.end(), [&](const auto &e) { return e.id == texId; }))
                return {};
            std::shared_ptr<const aurora::RenderResourcePayload> payload;
            if (texId) {
                if (!context.resources)
                    return aurora::RendererError{aurora::RendererErrorCode::NOT_READY, "Particle image source is unavailable"};
                const auto resolved = context.resources->ResolveImage(texId, context.renderer, aurora::SceneImageUsage::MATERIAL);
                if (const auto *error = std::get_if<aurora::RendererError>(&resolved))
                    return *error;
                const auto *ready = std::get_if<std::shared_ptr<const aurora::RenderResourcePayload>>(&resolved);
                if (!ready || !*ready)
                    return {};
                payload = *ready;
            } else {
                if (!whitePayload || whiteDeviceEpoch != context.renderer.deviceEpoch) {
                    const auto white      = std::make_shared<aurora::RenderResourcePayload>();
                    white->resource       = {whiteId, 1, 3, context.renderer.deviceEpoch};
                    white->format         = Name("material-image");
                    white->metadata.image = {1, 1, 1, 1, aurora::RenderImageFormat::RGBA8_UNORM};
                    white->bytes          = {255, 255, 255, 255};
                    whitePayload          = white;
                    whiteDeviceEpoch      = context.renderer.deviceEpoch;
                }
                payload = whitePayload;
            }
            textures.push_back({texId, payload->resource});
            if (std::find(used.begin(), used.end(), payload->resource) == used.end()) {
                used.push_back(payload->resource);
                if (std::find(previous.begin(), previous.end(), payload->resource) == previous.end())
                    additions.commands.push_back(aurora::ResourceCpuReady{*payload});
            }
            return {};
        };

        const auto ensureMesh = [&](const Uuid &meshId) -> std::optional<aurora::RendererError> {
            if (!meshId || std::any_of(meshes.begin(), meshes.end(), [&](const auto &m) { return m.id == meshId; }))
                return {};
            if (!context.resources)
                return {};
            const auto resolved = context.resources->ResolveMesh(meshId, Uuid{}, context.renderer);
            if (const auto *error = std::get_if<aurora::RendererError>(&resolved))
                return *error;
            const auto *ready = std::get_if<std::shared_ptr<const aurora::SceneMeshResources>>(&resolved);
            if (!ready || !*ready || (*ready)->parts.empty())
                return {};
            const uint64_t rev = (*ready)->parts.front().mesh.resource.revision;
            auto          &ent = meshCache[meshId];
            if (ent.revision != rev || ent.vertices.empty()) {
                ent.vertices = ExtractMeshVertices(*(*ready));
                ent.revision = rev;
            }
            if (!ent.vertices.empty()) {
                meshes.push_back({meshId, ent.vertices});
                if (std::find(usedMeshIds.begin(), usedMeshIds.end(), meshId) == usedMeshIds.end())
                    usedMeshIds.push_back(meshId);
            }
            return {};
        };

        for (const auto &view : context.views) {
            if (!view.world || !view.output.IsValid() || !std::isfinite(view.cameraPosition.x) || !std::isfinite(view.cameraPosition.y) ||
                !std::isfinite(view.cameraPosition.z))
                return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, "Particle source view is invalid"};
            auto &worldViews = nextViews[view.world];
            if (worldViews.size() >= MAX_PARTICLE_VIEWS_PER_WORLD ||
                std::any_of(worldViews.begin(), worldViews.end(), [&](const auto &item) { return item.output == view.output; }))
                return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, "Duplicate or excessive Particle views"};

            Uuid identity;
            if (context.scene == registeredScene && context.hostEpoch == registeredEpoch && context.renderer.deviceEpoch == registeredDeviceEpoch) {
                if (const auto old = views.find(view.world); old != views.end()) {
                    const auto binding =
                        std::find_if(old->second.begin(), old->second.end(), [&](const auto &item) { return item.output == view.output; });
                    if (binding != old->second.end())
                        identity = binding->info.id;
                }
            }
            if (!identity)
                identity = Uuid::Create();
            worldViews.push_back({view.output, {view.cameraPosition, true, identity}});

            const auto found = frames.find(view.world);
            if (found == frames.end())
                continue;

            const auto prepareRenderers = [&](const std::vector<CompiledRenderer> &renderers) -> std::optional<aurora::RendererError> {
                for (const auto &r : renderers) {
                    if (r.type != ParticleRendererType::SPRITE && r.type != ParticleRendererType::RIBBON && r.type != ParticleRendererType::MESH)
                        continue;
                    if (auto err = ensureTexture(r.texture))
                        return err;
                    if (r.type == ParticleRendererType::MESH) {
                        if (auto err = ensureTexture(Uuid{}))
                            return err;
                        if (r.mesh) {
                            if (auto err = ensureMesh(r.mesh))
                                return err;
                        }
                    }
                }
                return {};
            };

            for (const auto &cpu : found->second->cpuFrames) {
                if ((cpu.view && cpu.view != identity) || cpu.states.empty())
                    continue;
                if (auto err = prepareRenderers(cpu.renderers))
                    return err;
            }
            for (const auto &gpu : found->second->gpuFrames) {
                if ((gpu.view && gpu.view != identity) || !gpu.instanceId)
                    continue;
                if (auto err = prepareRenderers(gpu.renderers))
                    return err;
            }

            const ParticleRenderFrame *frameToEncode = found->second.get();
            ParticleRenderFrame        mergedFrame;
            const auto                 pendIt     = pendingGpuByWorld.find(view.world);
            const auto                 consumedIt = consumedGpuRevisionByWorld.find(view.world);
            auto                      &emittedIds = emittedGpuByWorld[view.world];
            if (!frameToEncode->gpuFrames.empty()) {
                mergedFrame = *frameToEncode;
                const bool hasPending = (pendIt != pendingGpuByWorld.end() && !pendIt->second.empty());
                const bool alreadyConsumed =
                    (!hasPending && consumedIt != consumedGpuRevisionByWorld.end() && consumedIt->second == frameToEncode->revision);
                for (auto &gpu : mergedFrame.gpuFrames) {
                    const bool emittedInPriorView =
                        std::find(emittedIds.begin(), emittedIds.end(), gpu.instanceId) != emittedIds.end();
                    if (emittedInPriorView || alreadyConsumed) {
                        // Prevent multi-viewport or paused frames from re-triggering one-shot GPU resets, spawns, or sub-emitter bursts.
                        gpu.resetRequested                  = false;
                        gpu.simulateThisFrame               = false;
                        gpu.frameHeader.spawnCount          = 0u;
                        gpu.frameHeader.emitterVelocityDt.w = 0.f;
                        gpu.incomingSubEmitters.clear();
                    } else if (hasPending) {
                        const auto accIt = pendIt->second.find(gpu.instanceId);
                        if (accIt != pendIt->second.end()) {
                            gpu.frameHeader.spawnCount          = accIt->second.spawnCount;
                            gpu.frameHeader.emitterVelocityDt.w = accIt->second.accumulatedDt;
                            gpu.resetRequested                  = gpu.resetRequested || accIt->second.resetRequested;
                            gpu.simulateThisFrame               = gpu.simulateThisFrame || accIt->second.simulate;
                            if (!accIt->second.incomingSubEmitters.empty())
                                gpu.incomingSubEmitters = accIt->second.incomingSubEmitters;
                        }
                    }
                }
                frameToEncode = &mergedFrame;
            }

            auto encoded = EncodeParticleRenderFrame(*frameToEncode, view.output, textures, identity, meshes);
            if (const auto *error = std::get_if<aurora::RendererError>(&encoded))
                return *error;
            auto                        payload = std::move(std::get<aurora::FrameExtensionPayload>(encoded));
            ParticleRenderPayloadReader checkReader(std::as_bytes(std::span{payload.bytes}));
            const uint32_t              cpuCnt = checkReader.CpuCount();
            const uint32_t              gpuCnt = checkReader.GpuCount();
            if (gpuCnt > 0u) {
                DecodedCpuEmitterRecord cpuSkip;
                while (checkReader.NextCpu(cpuSkip)) {
                }
                DecodedGpuEmitterRecord gpuRec;
                while (checkReader.NextGpu(gpuRec)) {
                    if (std::find(emittedIds.begin(), emittedIds.end(), gpuRec.instanceId) == emittedIds.end())
                        emittedIds.push_back(gpuRec.instanceId);
                }
            }
            if (cpuCnt > 0u || gpuCnt > 0u)
                additions.extensions.push_back(std::move(payload));
        }
        return {};
    }

    void ParticleRenderSource::MergeAdditions(aurora::FramePacket &packet, aurora::FramePacket &&additions)
    {
        packet.commands.insert(packet.commands.end(), std::make_move_iterator(additions.commands.begin()),
                               std::make_move_iterator(additions.commands.end()));
        packet.extensions.insert(packet.extensions.end(), std::make_move_iterator(additions.extensions.begin()),
                                 std::make_move_iterator(additions.extensions.end()));
        packet.featureCommands.insert(packet.featureCommands.end(), std::make_move_iterator(additions.featureCommands.begin()),
                                      std::make_move_iterator(additions.featureCommands.end()));
        packet.releasedResources.insert(packet.releasedResources.end(), additions.releasedResources.begin(), additions.releasedResources.end());
    }

    std::optional<aurora::RendererError> ParticleRenderSource::Append(aurora::FramePacket &packet, const aurora::SceneExtensionSourceContext &context)
    {
        if (!id.IsValid() || !context.renderer.deviceEpoch || !context.hostEpoch || !context.scene.IsValid())
            return aurora::RendererError{aurora::RendererErrorCode::NOT_READY, "Particle scene source requires an active renderer"};
        const bool shadersReady = (context.shaders.mode == aurora::ShaderResourceMode::DEVELOPMENT)
                                      ? (context.shaders.sources != nullptr)
                                      : (context.shaders.products.Get() != nullptr);
        if (!shadersReady)
            return aurora::RendererError{aurora::RendererErrorCode::NOT_READY, "Particle host shader resources are unavailable"};

        const bool newSession =
            context.scene != registeredScene || context.hostEpoch != registeredEpoch || context.renderer.deviceEpoch != registeredDeviceEpoch;
        if (!newSession && (shaders.mode != context.shaders.mode || shaders.sources != context.shaders.sources ||
                            shaders.products.Get() != context.shaders.products.Get()))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, "Particle shader context changed within the host session"};

        const auto                                       candidate = newSession ? std::make_shared<ParticleRenderFeature>(context.shaders) : feature;
        const std::span<const aurora::RenderResourceKey> previous  = newSession ? std::span<const aurora::RenderResourceKey>{} : published;
        aurora::FramePacket                              additions;
        if (newSession)
            additions.featureCommands.push_back(aurora::RegisterSceneExtension{id, context.scene, candidate});

        std::unordered_map<Uuid, std::vector<ViewBinding>> nextViews;
        std::vector<aurora::RenderResourceKey>             used;
        std::unordered_map<Uuid, std::vector<Uuid>>        emittedGpuByWorld;
        std::vector<Uuid>                                  usedMeshIds;
        if (auto error = BuildAdditions(context, previous, additions, nextViews, used, emittedGpuByWorld, usedMeshIds))
            return error;

        for (const auto &key : previous) {
            if (std::find(used.begin(), used.end(), key) == used.end())
                additions.releasedResources.push_back(key);
        }
        MergeAdditions(packet, std::move(additions));
        for (const auto &[worldId, worldViews] : nextViews) {
            if (worldViews.empty())
                continue;
            const auto emIt = emittedGpuByWorld.find(worldId);
            if (const auto pendIt = pendingGpuByWorld.find(worldId); pendIt != pendingGpuByWorld.end() && emIt != emittedGpuByWorld.end()) {
                for (const Uuid &instId : emIt->second)
                    pendIt->second.erase(instId);
                if (pendIt->second.empty())
                    pendingGpuByWorld.erase(pendIt);
            }
            if (const auto frameIt = frames.find(worldId);
                frameIt != frames.end() && frameIt->second && !pendingGpuByWorld.contains(worldId))
                consumedGpuRevisionByWorld[worldId] = frameIt->second->revision;
        }
        std::erase_if(meshCache, [&](const auto &kv) {
            return std::find(usedMeshIds.begin(), usedMeshIds.end(), kv.first) == usedMeshIds.end();
        });
        if (newSession) {
            feature = candidate;
            shaders = context.shaders;
            meshCache.clear();
        }
        const bool backendSupportsGpu = (context.renderer.backend == aurora::API::VULKAN || context.renderer.backend == aurora::API::DX12 ||
                                         context.renderer.backend == aurora::API::METAL);
        gpuCapsReady.store(backendSupportsGpu, std::memory_order_relaxed);

        views                 = std::move(nextViews);
        published             = std::move(used);
        registeredScene       = context.scene;
        registeredEpoch       = context.hostEpoch;
        registeredDeviceEpoch = context.renderer.deviceEpoch;
        return {};
    }

} // namespace sky::particle
