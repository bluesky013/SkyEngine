//
// Created on 2026/10/17.
//

#include "graph/FrameFeatureRegistry.h"
#include <algorithm>
#include <set>

namespace sky::aurora {
    std::optional<RendererError> FrameFeatureRegistry::Validate(const FramePacket &packet) const
    {
        if (packet.featureCommands.size() > 64 || packet.extensions.size() > 64)
            return RendererError{RendererErrorCode::INVALID_PACKET, "Feature packet budget exceeded"};
        std::map<uint32_t, Entry>          projectedStorage;
        std::map<uint32_t, ExtensionEntry> projectedExtStorage;
        const auto                        *activeEntries    = &entries;
        const auto                        *activeExtensions = &extensions;
        if (!packet.featureCommands.empty()) {
            projectedStorage    = entries;
            projectedExtStorage = extensions;
            auto &projected           = projectedStorage;
            auto &projectedExtensions = projectedExtStorage;
            activeEntries             = &projected;
            activeExtensions          = &projectedExtensions;
            const auto minGeneration  = [&](uint32_t index) -> uint32_t {
                uint32_t floor = 0;
                if (const auto it = retiredGenerations.find(index); it != retiredGenerations.end())
                    floor = std::max(floor, it->second);
                if (const auto it = projected.find(index); it != projected.end())
                    floor = std::max(floor, it->second.generation);
                if (const auto it = projectedExtensions.find(index); it != projectedExtensions.end())
                    floor = std::max(floor, it->second.generation);
                return floor;
            };
            std::set<uint32_t> changed;
            for (const auto &command : packet.featureCommands) {
                const auto id = std::visit([](const auto &value) { return value.id; }, command);
                if (!id.IsValid() || !changed.insert(id.index).second)
                    return RendererError{RendererErrorCode::INVALID_PACKET, "Feature requires a unique valid command per packet"};
                auto found = projected.find(id.index);
                if (const auto *add = std::get_if<RegisterSceneExtension>(&command)) {
                    if (!add->extension || add->extension->GetName().Empty() || !add->scene.IsValid())
                        return RendererError{RendererErrorCode::INVALID_PACKET, "Scene extension requires an identity and active scene"};
                    const auto scene = projected.find(add->scene.index);
                    if (scene == projected.end() || scene->second.generation != add->scene.generation || !scene->second.lease ||
                        scene->second.retiring || !scene->second.lease->registration.feature->SupportsSceneExtensions())
                        return RendererError{RendererErrorCode::INVALID_PACKET, "Scene extension target is unavailable"};
                    const auto existing = projectedExtensions.find(id.index);
                    if ((found != projected.end() && found->second.lease) ||
                        (existing != projectedExtensions.end() && existing->second.lease) || id.generation <= minGeneration(id.index) ||
                        std::any_of(projectedExtensions.begin(), projectedExtensions.end(),
                                    [&](const auto &entry) {
                                        return entry.second.lease &&
                                               (entry.second.lease->registration.extension == add->extension ||
                                                entry.second.lease->registration.extension->GetName() == add->extension->GetName());
                                    }) ||
                        std::any_of(projected.begin(), projected.end(), [&](const auto &entry) {
                            return entry.second.lease && entry.second.lease->registration.name == add->extension->GetName();
                        }))
                        return RendererError{RendererErrorCode::INVALID_PACKET, "Scene extension identity conflicts with an existing generation"};
                    const auto count = std::count_if(projectedExtensions.begin(), projectedExtensions.end(), [&](const auto &entry) {
                        return entry.second.lease && entry.second.lease->registration.scene == add->scene;
                    });
                    const auto totalActive = std::count_if(projectedExtensions.begin(), projectedExtensions.end(),
                                                           [](const auto &entry) { return bool(entry.second.lease); });
                    if (count >= 64 || totalActive >= 1024)
                        return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene extension capacity exceeded"};
                    projectedExtensions[id.index] = {id.generation, std::make_shared<SceneExtensionLease>(SceneExtensionLease{*add, scene->second.lease}),
                                                     false};
                } else if (const auto *retire = std::get_if<RetireSceneExtension>(&command)) {
                    const auto entry = projectedExtensions.find(id.index);
                    if (entry == projectedExtensions.end() || entry->second.generation != id.generation || !entry->second.lease ||
                        entry->second.retiring || entry->second.lease->registration.scene != retire->scene)
                        return RendererError{RendererErrorCode::STALE_HANDLE, "Scene extension generation is unavailable"};
                    entry->second.retiring = true;
                } else if (const auto *add = std::get_if<RegisterRenderFeature>(&command)) {
                    const auto existingExt = projectedExtensions.find(id.index);
                    if ((existingExt != projectedExtensions.end() && existingExt->second.lease) ||
                        std::any_of(projectedExtensions.begin(), projectedExtensions.end(),
                                    [&](const auto &entry) {
                                        return entry.second.lease && entry.second.lease->registration.extension->GetName() == add->name;
                                    }) ||
                        !add->feature || add->name.Empty() || add->feature->GetName() != add->name ||
                        (found != projected.end() && found->second.lease) || id.generation <= minGeneration(id.index) ||
                        std::any_of(projected.begin(), projected.end(), [&](const auto &entry) {
                            return entry.second.lease &&
                                   (entry.second.lease->registration.name == add->name || entry.second.lease->registration.feature == add->feature);
                        }))
                        return RendererError{RendererErrorCode::INVALID_PACKET, "Feature registration conflicts with an active or retiring generation"};
                    const auto activeFeatures =
                        std::count_if(projected.begin(), projected.end(), [](const auto &entry) { return bool(entry.second.lease); });
                    if (activeFeatures >= 1024)
                        return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Feature handle budget exceeded"};
                    projected[id.index] = {id.generation, std::make_shared<FrameFeatureLease>(FrameFeatureLease{*add}), false};
                } else {
                    if (found == projected.end() || found->second.generation != id.generation || !found->second.lease || found->second.retiring)
                        return RendererError{RendererErrorCode::STALE_HANDLE, "Feature generation is unavailable"};
                    if (const auto *enable = std::get_if<SetRenderFeatureEnabled>(&command);
                        enable && enable->enabled != found->second.lease->enabled && found->second.lease->activation == UINT64_MAX)
                        return RendererError{RendererErrorCode::INVALID_PACKET, "Feature activation counter exhausted; retire this generation"};
                    if (std::holds_alternative<RetireRenderFeature>(command)) {
                        found->second.retiring = true;
                        for (auto &[index, extension] : projectedExtensions)
                            if (extension.lease && extension.lease->registration.scene == id)
                                extension.retiring = true;
                    }
                }
            }
        }
        uint64_t bytes = 0;
        for (const auto &payload : packet.extensions) {
            bytes += payload.bytes.size();
            if (bytes > 16 * 1024 * 1024 || payload.outputs.size() > 64 || payload.resources.size() > 1024 ||
                std::any_of(payload.outputs.begin(), payload.outputs.end(), [](auto id) { return !id.IsValid(); }))
                return RendererError{RendererErrorCode::INVALID_PACKET, "Invalid feature payload budget or output"};
            const auto found = std::find_if(activeEntries->begin(), activeEntries->end(), [&](const auto &entry) {
                return entry.second.lease && !entry.second.retiring && entry.second.lease->registration.name == payload.feature;
            });
            if (found != activeEntries->end()) {
                if (auto error = found->second.lease->registration.feature->Validate(payload))
                    return error;
                continue;
            }
            const auto extension = std::find_if(activeExtensions->begin(), activeExtensions->end(), [&](const auto &entry) {
                return entry.second.lease && !entry.second.retiring && entry.second.lease->registration.extension->GetName() == payload.feature;
            });
            if (extension == activeExtensions->end())
                return RendererError{RendererErrorCode::INVALID_PACKET, "Extension requires an active registration"};
            if (auto error = extension->second.lease->registration.extension->Validate(payload))
                return error;
        }
        return {};
    }
    void FrameFeatureRegistry::Apply(FramePacket &packet)
    {
        if (packet.featureCommands.empty())
            return;
        for (auto &command : packet.featureCommands) {
            const auto id = std::visit([](const auto &value) { return value.id; }, command);
            if (auto *add = std::get_if<RegisterRenderFeature>(&command)) {
                entries[id.index] = {id.generation, std::make_shared<FrameFeatureLease>(FrameFeatureLease{std::move(*add)}), false};
                continue;
            }
            if (auto *add = std::get_if<RegisterSceneExtension>(&command)) {
                const auto sceneIt = entries.find(add->scene.index);
                if (sceneIt == entries.end() || !sceneIt->second.lease)
                    continue;
                auto scene           = sceneIt->second.lease;
                extensions[id.index] = {id.generation, std::make_shared<SceneExtensionLease>(SceneExtensionLease{std::move(*add), std::move(scene)}),
                                        false};
                continue;
            }
            if (const auto *retire = std::get_if<RetireSceneExtension>(&command)) {
                const auto extIt = extensions.find(retire->id.index);
                if (extIt == extensions.end() || !extIt->second.lease)
                    continue;
                extIt->second.lease->enabled = false;
                extIt->second.retiring       = true;
                continue;
            }
            const auto found = entries.find(id.index);
            if (found == entries.end() || !found->second.lease)
                continue;
            auto &entry = found->second;
            if (const auto *enable = std::get_if<SetRenderFeatureEnabled>(&command)) {
                if (entry.lease->enabled != enable->enabled) {
                    ++entry.lease->activation;
                    entry.lease->registration.feature->OnEnabledChanged(enable->enabled);
                }
                entry.lease->enabled = enable->enabled;
            } else if (std::holds_alternative<RetireRenderFeature>(command)) {
                entry.lease->enabled = false;
                entry.retiring       = true;
                for (auto &[index, extension] : extensions)
                    if (extension.lease && extension.lease->registration.scene == id) {
                        extension.lease->enabled = false;
                        extension.retiring       = true;
                    }
            }
        }
        extensionOrder.clear();
        for (const auto &[index, entry] : extensions)
            if (entry.lease && !entry.retiring)
                extensionOrder.push_back(index);
        std::sort(extensionOrder.begin(), extensionOrder.end(), [&](uint32_t a, uint32_t b) {
            const auto leftIt  = extensions.find(a);
            const auto rightIt = extensions.find(b);
            const bool lv      = leftIt != extensions.end() && leftIt->second.lease;
            const bool rv      = rightIt != extensions.end() && rightIt->second.lease;
            if (lv != rv)
                return lv;
            if (!lv)
                return a < b;
            const auto &left  = leftIt->second.lease->registration.extension;
            const auto &right = rightIt->second.lease->registration.extension;
            if (left->GetOrder() != right->GetOrder())
                return left->GetOrder() < right->GetOrder();
            return std::string_view(left->GetName().GetStr()) < std::string_view(right->GetName().GetStr());
        });
        packet.featureCommands.clear();
    }
    std::vector<FrameFeatureUse> FrameFeatureRegistry::Snapshot(bool includeDisabled) const
    {
        std::vector<FrameFeatureUse> result;
        for (const auto &[index, entry] : entries)
            if (entry.lease && (includeDisabled || entry.lease->enabled))
                result.push_back({entry.lease, entry.lease->activation});
        return result;
    }
    std::vector<SceneExtensionUse> FrameFeatureRegistry::SnapshotExtensions() const
    {
        std::vector<SceneExtensionUse> result;
        for (const auto index : extensionOrder) {
            const auto found = extensions.find(index);
            if (found != extensions.end() && found->second.lease && found->second.lease->enabled && found->second.lease->scene->enabled)
                result.push_back({found->second.lease, found->second.lease->scene->activation});
        }
        return result;
    }
    std::vector<RenderFeatureId> FrameFeatureRegistry::CollectRetired()
    {
        std::vector<RenderFeatureId> result;
        const auto                   recordRetired = [&](uint32_t index, uint32_t generation) {
            auto &floor = retiredGenerations[index];
            floor       = std::max(floor, generation);
            result.push_back({index, generation});
        };
        for (auto it = extensions.begin(); it != extensions.end();) {
            if (it->second.retiring && it->second.lease.use_count() == 1) {
                const uint32_t index      = it->first;
                const uint32_t generation = it->second.generation;
                it->second.lease->registration.extension->OnRetired();
                it = extensions.erase(it);
                recordRetired(index, generation);
            } else {
                ++it;
            }
        }
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->second.retiring && it->second.lease.use_count() == 1) {
                const uint32_t index      = it->first;
                const uint32_t generation = it->second.generation;
                it->second.lease->registration.feature->OnRetired();
                it = entries.erase(it);
                recordRetired(index, generation);
            } else {
                ++it;
            }
        }
        constexpr size_t kMaxRetiredGenerations = 4096;
        while (retiredGenerations.size() > kMaxRetiredGenerations)
            retiredGenerations.erase(retiredGenerations.begin());
        return result;
    }
    void FrameFeatureRegistry::Shutdown()
    {
        for (auto &[index, entry] : extensions)
            if (entry.lease) {
                entry.lease->enabled = false;
                entry.retiring       = true;
            }
        for (auto &[index, entry] : entries)
            if (entry.lease) {
                entry.lease->enabled = false;
                entry.retiring       = true;
            }
    }
} // namespace sky::aurora
