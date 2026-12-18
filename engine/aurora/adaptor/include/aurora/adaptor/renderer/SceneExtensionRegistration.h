#pragma once

#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

namespace sky::aurora {

    // Transactional session/retirement state shared by ISceneRenderExtensionSource implementations.
    template <typename Feature>
    class SceneExtensionRegistration {
    public:
        struct Prepared {
            std::shared_ptr<Feature> feature;
            bool                     newSession = false;
            bool                     deferred   = false;
        };

        explicit SceneExtensionRegistration(RenderFeatureId featureId) : id(featureId)
        {
        }

        bool Matches(const SceneExtensionSourceContext &context) const noexcept
        {
            return registeredScene == context.scene && hostEpoch == context.hostEpoch && deviceEpoch == context.renderer.deviceEpoch;
        }

        std::variant<RendererError, Prepared> Prepare(const SceneExtensionSourceContext &context, std::string_view label) const
        {
            if (!id.IsValid() || !context.scene.IsValid() || context.hostEpoch == 0 || context.renderer.deviceEpoch == 0)
                return RendererError{RendererErrorCode::NOT_READY, std::string(label) + " requires an active renderer"};
            if (!context.shaders.IsReady())
                return RendererError{RendererErrorCode::NOT_READY, std::string(label) + " host shader resources are unavailable"};
            const bool newSession = !Matches(context);
            if (newSession &&
                std::find(context.retiringExtensions.begin(), context.retiringExtensions.end(), id.index) != context.retiringExtensions.end())
                return Prepared{.deferred = true};
            if (!newSession && !shaders.HasSameProviders(context.shaders))
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, std::string(label) + " shader context changed within the host session"};
            return Prepared{.feature = newSession ? std::make_shared<Feature>(context.shaders) : feature, .newSession = newSession, .deferred = false};
        }

        void Commit(FramePacket &packet, const SceneExtensionSourceContext &context, const Prepared &prepared)
        {
            if (prepared.newSession) {
                packet.featureCommands.push_back(RegisterSceneExtension{id, context.scene, prepared.feature});
                feature = prepared.feature;
                shaders = context.shaders;
            }
            registeredScene = context.scene;
            hostEpoch       = context.hostEpoch;
            deviceEpoch     = context.renderer.deviceEpoch;
        }

        void RequestRetire()
        {
            if (registeredScene.IsValid())
                SceneExtensionRetirementQueue::Get()->Request(id, registeredScene, hostEpoch, deviceEpoch);
            registeredScene = {};
            hostEpoch       = 0;
            deviceEpoch     = 0;
            feature.reset();
            shaders = {};
        }

    private:
        RenderFeatureId          id;
        RenderFeatureId          registeredScene;
        uint64_t                 hostEpoch   = 0;
        uint64_t                 deviceEpoch = 0;
        std::shared_ptr<Feature> feature;
        ShaderResources          shaders;
    };

} // namespace sky::aurora
