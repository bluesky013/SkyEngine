#pragma once

#include <aurora/renderer/RenderCommands.h>
#include <core/ecs/Dependency.h>

namespace sky::aurora {

    struct PrepareOrigin {
        SystemId system  = 0;
        size_t   chunk   = 0;
        size_t   ordinal = 0;
    };

    using DeferredEntityAction = std::variant<CreateRenderEntity,
                                              SetRenderTransform,
                                              SetRenderVisibility,
                                              SetRenderMesh,
                                              RemoveRenderMesh,
                                              SetRenderSkinning,
                                              RemoveRenderSkinning,
                                              SetRenderInstances,
                                              RemoveRenderInstances,
                                              SetRenderLight,
                                              RemoveRenderLight,
                                              DestroyRenderEntity>;

    template <typename T>
    inline bool IsValidRenderEntityCommand(const T &cmd)
    {
        if (!cmd.id.scene.IsValid() || !cmd.id.entity.IsValid())
            return false;
        if constexpr (requires { cmd.revision; }) {
            if (cmd.revision == 0)
                return false;
        }
        if constexpr (std::is_same_v<T, CreateRenderEntity>) {
            return IsValidCreateRenderEntity(cmd);
        } else if constexpr (std::is_same_v<T, SetRenderTransform>) {
            return IsValidRenderTransform(cmd.world);
        } else if constexpr (std::is_same_v<T, SetRenderVisibility>) {
            return IsValidRenderVisibility(cmd.visibility);
        } else if constexpr (std::is_same_v<T, SetRenderSkinning>) {
            return cmd.skinning != nullptr && IsValidRenderSkinning(*cmd.skinning);
        } else if constexpr (std::is_same_v<T, SetRenderInstances>) {
            return cmd.instances != nullptr && IsValidRenderInstances(*cmd.instances);
        } else if constexpr (std::is_same_v<T, SetRenderLight>) {
            return IsValidRenderLight(cmd.light);
        }
        return true;
    }
    struct DeferredEntityCommand {
        PrepareOrigin           origin;
        DeferredEntityAction    action;
        std::optional<uint64_t> expectedRevision;
    };
    struct DeferredSceneBatch {
        uint64_t                           sourceSequence = 0;
        std::vector<DeferredEntityCommand> commands;
    };

} // namespace sky::aurora
