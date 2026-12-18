//
// Created on 2026/11/10.
//
#include <weather/adaptor/EnvironmentRenderSource.h>

#include <algorithm>
#include <core/logger/Logger.h>
#include <iterator>
#include <weather/adaptor/EnvironmentFrameEvaluator.h>
#include <weather/render/EnvironmentRenderFeature.h>

namespace sky::weather {
    EnvironmentRenderSource::EnvironmentRenderSource(aurora::RenderFeatureId featureId, std::shared_ptr<EnvironmentFrameEvaluator> evaluation)
        : evaluator(evaluation ? std::move(evaluation) : std::make_shared<EnvironmentFrameEvaluator>()), registration(featureId)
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
        auto preparedResult = registration.Prepare(context, "Environment source");
        if (const auto *error = std::get_if<aurora::RendererError>(&preparedResult))
            return *error;
        const auto &prepared = std::get<aurora::SceneExtensionRegistration<EnvironmentRenderFeature>::Prepared>(preparedResult);
        if (prepared.deferred)
            return {};
        const auto                                 &candidate = prepared.feature;
        std::vector<aurora::FrameExtensionPayload>  additions;
        std::vector<EnvironmentBindingIssue>        nextIssues;
        std::unordered_map<Uuid, WorldFrame>        nextFrames;
        const auto                                  fail = [&](const Uuid &world, WeatherError error) {
            nextIssues.push_back({world, error});
            ReportIssues(std::move(nextIssues));
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, std::move(error.message)};
        };
        for (const auto &view : context.views) {
            if (!view.output.IsValid() || !view.world)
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
        registration.Commit(packet, context, prepared);
        packet.extensions.insert(packet.extensions.end(), std::make_move_iterator(additions.begin()), std::make_move_iterator(additions.end()));
        worldFrames = std::move(nextFrames);
        ReportIssues(std::move(nextIssues));
        return {};
    }

    void EnvironmentRenderSource::RequestRetire()
    {
        registration.RequestRetire();
    }
} // namespace sky::weather
