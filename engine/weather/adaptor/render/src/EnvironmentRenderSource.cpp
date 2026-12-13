//
// Created on 2026/11/10.
//
#include <weather/adaptor/EnvironmentRenderSource.h>

#include <algorithm>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <core/logger/Logger.h>
#include <iterator>
#include <weather/adaptor/EnvironmentFrameEvaluator.h>
#include <weather/render/EnvironmentRenderFeature.h>

namespace sky::weather {
    EnvironmentRenderSource::EnvironmentRenderSource(aurora::RenderFeatureId featureId, std::shared_ptr<EnvironmentFrameEvaluator> evaluation)
        : evaluator(evaluation ? std::move(evaluation) : std::make_shared<EnvironmentFrameEvaluator>()), id(featureId)
    {
    }

    void EnvironmentRenderSource::ReportIssues(std::vector<EnvironmentBindingIssue> next)
    {
        for (const auto &issue : next) {
            const bool known = std::any_of(issues.begin(), issues.end(), [&](const auto &old) {
                return old.world == issue.world && old.error.code == issue.error.code && old.error.message == issue.error.message &&
                       old.authoredFallback == issue.authoredFallback;
            });
            if (!known)
                LOG_W("Weather.Render", "World %s: %s%s", std::string(issue.world.ToString()).c_str(), issue.error.message.c_str(),
                      issue.authoredFallback ? "; using authored environment" : "");
        }
        issues = std::move(next);
    }

    std::optional<aurora::RendererError> EnvironmentRenderSource::Append(aurora::FramePacket                       &packet,
                                                                         const aurora::SceneExtensionSourceContext &context)
    {
        if (!id.IsValid() || !context.scene.IsValid() || !context.hostEpoch || !context.renderer.deviceEpoch)
            return aurora::RendererError{aurora::RendererErrorCode::NOT_READY, "Environment source requires an active renderer"};
        if (!context.shaders.sources)
            return aurora::RendererError{aurora::RendererErrorCode::NOT_READY, "Environment host shader resources are unavailable"};
        const bool newSession = registeredScene != context.scene || hostEpoch != context.hostEpoch || deviceEpoch != context.renderer.deviceEpoch;
        if (!newSession && (shaders.sources != context.shaders.sources || shaders.products.Get() != context.shaders.products.Get()))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, "Environment shader context changed within the host session"};
        const auto                                 candidate = newSession ? std::make_shared<EnvironmentRenderFeature>(context.shaders) : feature;
        std::vector<aurora::FrameExtensionPayload> additions;
        std::vector<EnvironmentBindingIssue>       nextIssues;
        std::unordered_map<Uuid, WorldFrame>       nextFrames;
        const auto                                 fail = [&](const Uuid &world, const WeatherError &error) -> std::optional<aurora::RendererError> {
            nextIssues.push_back({world, error, false});
            ReportIssues(std::move(nextIssues));
            const auto code = error.code == WeatherErrorCode::NOT_READY || error.code == WeatherErrorCode::STOPPED
                                                                  ? aurora::RendererErrorCode::NOT_READY
                                                                  : aurora::RendererErrorCode::INVALID_ARGUMENT;
            return aurora::RendererError{code, error.message};
        };
        for (const auto &view : context.views) {
            if (!view.world || !view.output.IsValid())
                return fail(view.world, {WeatherErrorCode::INVALID_ARGUMENT, "Invalid environment source view"});
            auto found = nextFrames.find(view.world);
            if (found == nextFrames.end()) {
                auto evaluated = evaluator->Evaluate(view.world, packet.timeSeconds);
                if (evaluated.authoredFallback)
                    nextIssues.push_back({view.world, *evaluated.authoredFallback, true});
                if (evaluated.error)
                    return fail(view.world, *evaluated.error);
                if (!evaluated.frame)
                    continue;
                auto       frame    = std::move(*evaluated.frame);
                const auto previous = worldFrames.find(view.world);
                if (previous != worldFrames.end() && previous->second.attachment == evaluated.attachment) {
                    if (auto error = ContinueEnvironmentMotion(frame, previous->second.frame))
                        return fail(view.world, *error);
                }
                found = nextFrames.emplace(view.world, WorldFrame{evaluated.attachment, std::move(frame)}).first;
            }
            const auto duplicate = [&](const auto &payload) {
                return payload.feature == candidate->GetName() &&
                       std::find(payload.outputs.begin(), payload.outputs.end(), view.output) != payload.outputs.end();
            };
            if (std::any_of(packet.extensions.begin(), packet.extensions.end(), duplicate) ||
                std::any_of(additions.begin(), additions.end(), duplicate))
                return fail(view.world, {WeatherErrorCode::INVALID_ARGUMENT, "Duplicate environment output"});
            auto encoded = EncodeEnvironment(found->second.frame, view.output);
            if (const auto *error = std::get_if<aurora::RendererError>(&encoded))
                return fail(view.world, {WeatherErrorCode::INVALID_ARGUMENT, error->message});
            additions.push_back(std::move(std::get<aurora::FrameExtensionPayload>(encoded)));
        }
        if (newSession)
            packet.featureCommands.push_back(aurora::RegisterSceneExtension{id, context.scene, candidate});
        packet.extensions.insert(packet.extensions.end(), std::make_move_iterator(additions.begin()), std::make_move_iterator(additions.end()));
        worldFrames = std::move(nextFrames);
        ReportIssues(std::move(nextIssues));
        if (newSession) {
            feature = candidate;
            shaders = context.shaders;
        }
        registeredScene = context.scene;
        hostEpoch       = context.hostEpoch;
        deviceEpoch     = context.renderer.deviceEpoch;
        return {};
    }
    void EnvironmentRenderSource::RequestRetire()
    {
        if (registeredScene.IsValid())
            aurora::SceneExtensionRetirementQueue::Get()->Request(id, registeredScene);
        registeredScene = {};
        hostEpoch = deviceEpoch = 0;
    }
} // namespace sky::weather
