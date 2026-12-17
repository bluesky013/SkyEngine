#include <particle/render/ParticleRenderFeature.h>

#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <particle/render/ParticleRenderPayload.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>

namespace sky::particle {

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
            const uint32_t cap = std::max(1u, gpu.frameHeader.capacity);
            acc.spawnCount     = std::min<uint32_t>(cap, acc.spawnCount + gpu.frameHeader.spawnCount);
            if (gpu.simulateThisFrame)
                acc.accumulatedDt += std::max(0.f, gpu.frameHeader.emitterVelocityDt.w);
            acc.simulate = acc.simulate || gpu.simulateThisFrame;
        }
        frames[frame->world] = std::move(frame);
    }

    void ParticleRenderSource::RequestRetire()
    {
        views.clear();
        pendingGpuByWorld.clear();
        consumedGpuRevisionByWorld.clear();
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
        return ParticleGpuCapabilities{ready, ready, ready, ready, false};
    }

    std::optional<aurora::RendererError> ParticleRenderSource::BuildAdditions(const aurora::SceneExtensionSourceContext          &context,
                                                                              std::span<const aurora::RenderResourceKey>          previous,
                                                                              aurora::FramePacket                                &additions,
                                                                              std::unordered_map<Uuid, std::vector<ViewBinding>> &nextViews,
                                                                              std::vector<aurora::RenderResourceKey>             &used)
    {
        std::vector<ParticleRenderTexture> textures;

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

            for (const auto &cpu : found->second->cpuFrames) {
                if ((cpu.view && cpu.view != identity) || cpu.states.empty())
                    continue;
                for (const auto &r : cpu.renderers) {
                    if (r.type != ParticleRendererType::SPRITE && r.type != ParticleRendererType::RIBBON)
                        continue;
                    if (auto err = ensureTexture(r.texture))
                        return err;
                }
            }
            for (const auto &gpu : found->second->gpuFrames) {
                if ((gpu.view && gpu.view != identity) || !gpu.instanceId)
                    continue;
                for (const auto &r : gpu.renderers) {
                    if (r.type != ParticleRendererType::SPRITE && r.type != ParticleRendererType::RIBBON)
                        continue;
                    if (auto err = ensureTexture(r.texture))
                        return err;
                }
            }

            const ParticleRenderFrame *frameToEncode = found->second.get();
            ParticleRenderFrame        mergedFrame;
            const auto                 pendIt     = pendingGpuByWorld.find(view.world);
            const auto                 consumedIt = consumedGpuRevisionByWorld.find(view.world);
            if (!frameToEncode->gpuFrames.empty()) {
                if (pendIt != pendingGpuByWorld.end() && !pendIt->second.empty()) {
                    mergedFrame = *frameToEncode;
                    for (auto &gpu : mergedFrame.gpuFrames) {
                        const auto accIt = pendIt->second.find(gpu.instanceId);
                        if (accIt == pendIt->second.end())
                            continue;
                        gpu.frameHeader.spawnCount          = accIt->second.spawnCount;
                        gpu.frameHeader.emitterVelocityDt.w = accIt->second.accumulatedDt;
                        gpu.resetRequested                  = gpu.resetRequested || accIt->second.resetRequested;
                        gpu.simulateThisFrame               = gpu.simulateThisFrame || accIt->second.simulate;
                    }
                    frameToEncode = &mergedFrame;
                } else if (consumedIt != consumedGpuRevisionByWorld.end() && consumedIt->second == frameToEncode->revision) {
                    // Prevent cached paused frames from re-triggering one-shot GPU resets or spawns.
                    mergedFrame = *frameToEncode;
                    for (auto &gpu : mergedFrame.gpuFrames) {
                        gpu.resetRequested                  = false;
                        gpu.simulateThisFrame               = false;
                        gpu.frameHeader.spawnCount          = 0u;
                        gpu.frameHeader.emitterVelocityDt.w = 0.f;
                    }
                    frameToEncode = &mergedFrame;
                }
            }

            auto encoded = EncodeParticleRenderFrame(*frameToEncode, view.output, textures, identity);
            if (const auto *error = std::get_if<aurora::RendererError>(&encoded))
                return *error;
            auto payload = std::move(std::get<aurora::FrameExtensionPayload>(encoded));
            if (!payload.resources.empty())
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
        if (!context.shaders.sources)
            return aurora::RendererError{aurora::RendererErrorCode::NOT_READY, "Particle host shader resources are unavailable"};

        const bool newSession =
            context.scene != registeredScene || context.hostEpoch != registeredEpoch || context.renderer.deviceEpoch != registeredDeviceEpoch;
        if (!newSession && (shaders.sources != context.shaders.sources || shaders.products.Get() != context.shaders.products.Get()))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, "Particle shader context changed within the host session"};

        const auto                                       candidate = newSession ? std::make_shared<ParticleRenderFeature>(context.shaders) : feature;
        const std::span<const aurora::RenderResourceKey> previous  = newSession ? std::span<const aurora::RenderResourceKey>{} : published;
        aurora::FramePacket                              additions;
        if (newSession)
            additions.featureCommands.push_back(aurora::RegisterSceneExtension{id, context.scene, candidate});

        std::unordered_map<Uuid, std::vector<ViewBinding>> nextViews;
        std::vector<aurora::RenderResourceKey>             used;
        if (auto error = BuildAdditions(context, previous, additions, nextViews, used))
            return error;

        for (const auto &key : previous) {
            if (std::find(used.begin(), used.end(), key) == used.end())
                additions.releasedResources.push_back(key);
        }
        MergeAdditions(packet, std::move(additions));
        for (const auto &[worldId, worldViews] : nextViews) {
            if (!worldViews.empty()) {
                pendingGpuByWorld.erase(worldId);
                if (const auto frameIt = frames.find(worldId); frameIt != frames.end() && frameIt->second)
                    consumedGpuRevisionByWorld[worldId] = frameIt->second->revision;
            }
        }
        if (newSession) {
            feature = candidate;
            shaders = context.shaders;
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
