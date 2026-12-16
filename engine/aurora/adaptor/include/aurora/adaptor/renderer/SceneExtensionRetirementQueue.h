#pragma once

#include <aurora/renderer/RenderCommands.h>
#include <core/environment/Singleton.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace sky::aurora {

    struct SceneExtensionRetirement {
        RenderFeatureId extension;
        RenderFeatureId scene;
        uint64_t        hostEpoch   = 0;
        uint64_t        deviceEpoch = 0;
    };

    // Modules request retirement; the matching host session drains and appends commands on its next packet.
    class SceneExtensionRetirementQueue : public Singleton<SceneExtensionRetirementQueue> {
        friend class Singleton<SceneExtensionRetirementQueue>;

    public:
        // Process-wide monotonic host epoch prevents restarted hosts from colliding with orphaned retirements.
        uint64_t NextHostEpoch() noexcept
        {
            return nextHostEpoch.fetch_add(1, std::memory_order_relaxed);
        }

        void Request(RenderFeatureId extension, RenderFeatureId scene, uint64_t hostEpoch, uint64_t deviceEpoch)
        {
            if (!extension.IsValid() || !scene.IsValid() || hostEpoch == 0 || deviceEpoch == 0)
                return;
            std::lock_guard<std::mutex> lock(mutex);
            const bool                  duplicate = std::any_of(pending.begin(), pending.end(), [&](const SceneExtensionRetirement &item) {
                return item.extension == extension && item.scene == scene && item.hostEpoch == hostEpoch && item.deviceEpoch == deviceEpoch;
            });
            if (!duplicate)
                pending.push_back({extension, scene, hostEpoch, deviceEpoch});
        }

        void Drain(std::vector<SceneExtensionRetirement> &out)
        {
            std::lock_guard<std::mutex> lock(mutex);
            out.insert(out.end(), pending.begin(), pending.end());
            pending.clear();
        }

        // Single active host per scene feature ID: older host epochs for the same scene are orphaned and pruned.
        void DrainForSession(RenderFeatureId scene, uint64_t hostEpoch, uint64_t deviceEpoch, std::vector<SceneExtensionRetirement> &out)
        {
            if (!scene.IsValid() || hostEpoch == 0 || deviceEpoch == 0)
                return;
            std::lock_guard<std::mutex> lock(mutex);
            std::erase_if(pending, [&](const SceneExtensionRetirement &item) {
                if (item.scene != scene)
                    return false;
                if (item.hostEpoch == hostEpoch && item.deviceEpoch == deviceEpoch) {
                    out.push_back(item);
                    return true;
                }
                return item.hostEpoch < hostEpoch || (item.hostEpoch == hostEpoch && item.deviceEpoch != deviceEpoch);
            });
        }

        void ClearForSession(RenderFeatureId scene, uint64_t hostEpoch, uint64_t deviceEpoch)
        {
            if (!scene.IsValid())
                return;
            std::lock_guard<std::mutex> lock(mutex);
            std::erase_if(pending, [&](const SceneExtensionRetirement &item) {
                return item.scene == scene && (hostEpoch == 0 || item.hostEpoch == hostEpoch) &&
                       (deviceEpoch == 0 || item.deviceEpoch == deviceEpoch);
            });
        }

    private:
        SceneExtensionRetirementQueue() = default;
        std::atomic<uint64_t>                 nextHostEpoch{1};
        std::mutex                            mutex;
        std::vector<SceneExtensionRetirement> pending;
    };

} // namespace sky::aurora
