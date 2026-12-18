#include <animation/world/AnimationComponent.h>

#include <animation/core/AnimationMath.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

#include <cmath>

namespace sky::animation {

    namespace {

        bool CheckRawEnumFields(JsonInputArchive &ar, std::string &outError)
        {
            bool ok = true;
            ar.ForEachMember([&](const std::string &key, const JsonInputArchive::Value &val) {
                if (!ok) {
                    return;
                }
                auto checkU64 = [&](uint64_t exclusiveEnd, const char *label) {
                    if (!val.IsUint64() || val.GetUint64() >= exclusiveEnd) {
                        outError = std::string("AnimationComponent enum member ") + label + " out of range";
                        ok       = false;
                    }
                };
                if (key == "mode") {
                    checkU64(static_cast<uint64_t>(AnimationMode::END), "mode");
                } else if (key == "rootPolicy") {
                    checkU64(static_cast<uint64_t>(AnimationRootPolicy::END), "rootPolicy");
                } else if (key == "lodTier") {
                    checkU64(static_cast<uint64_t>(AnimLodTier::END), "lodTier");
                } else if (key == "parameters") {
                    if (!val.IsArray()) {
                        outError = "AnimationComponent parameters must be array";
                        ok       = false;
                        return;
                    }
                    for (const auto &elem : val.GetArray()) {
                        if (!elem.IsObject()) {
                            continue;
                        }
                        const auto kIt = elem.FindMember("kind");
                        if (kIt != elem.MemberEnd()) {
                            if (!kIt->value.IsUint64() ||
                                kIt->value.GetUint64() >= static_cast<uint64_t>(AnimationParamOverrideKind::END)) {
                                outError = "AnimationComponent parameter override kind out of range";
                                ok       = false;
                                return;
                            }
                        }
                    }
                }
            });
            return ok;
        }

        AnimationStatus ValidateData(const AnimationComponentData &cfg)
        {
            if (!IsValidAnimationMode(static_cast<uint32_t>(cfg.mode))) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, "AnimationComponent mode out of range");
            }
            if (!IsValidAnimationRootPolicy(static_cast<uint32_t>(cfg.rootPolicy))) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, "AnimationComponent rootPolicy out of range");
            }
            if (!IsValidAnimLodTier(static_cast<uint32_t>(cfg.lodTier))) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, "AnimationComponent lodTier out of range");
            }
            if (!std::isfinite(cfg.playRate) || cfg.playRate < 0.f) {
                return AnimationStatus::Error(AnimationError::InvalidPlayback, "AnimationComponent playRate must be finite and non-negative");
            }
            for (const auto &ov : cfg.parameters) {
                if (!IsValidAnimationParamOverrideKind(static_cast<uint32_t>(ov.kind))) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, "AnimationComponent parameter override kind out of range");
                }
                if (!std::isfinite(ov.floatValue) || !IsFiniteVec3(ov.vec3Value)) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, "AnimationComponent parameter override value must be finite");
                }
            }
            return AnimationStatus::Ok();
        }

    } // namespace

    void AnimationComponent::Reflect(SerializationContext *context)
    {
        context->Register<AnimationComponent>(kAnimationComponentName);
        ComponentFactory::Get()->RegisterComponent<AnimationComponent>(
            *context, ComponentFactory::ComponentRegistration{{Name("Animation")}, nullptr, "Animation"});
    }

    bool AnimationComponent::ValidatePersistentData(const void *candidate, std::string &error) const
    {
        if (candidate == nullptr) {
            error = "AnimationComponent candidate is null";
            return false;
        }
        const auto status = ValidateData(*static_cast<const AnimationComponentData *>(candidate));
        if (!status) {
            error = status.message;
            return false;
        }
        return true;
    }

    void AnimationComponent::LoadJson(JsonInputArchive &ar)
    {
        (void)TryLoadJson(ar);
    }

    AnimationStatus AnimationComponent::TryLoadJson(JsonInputArchive &ar)
    {
        std::string rawErr;
        if (ar.HasMember("elements")) {
            if (!ar.Start("elements")) {
                loadStatus = AnimationStatus::Error(AnimationError::InvalidAsset, "Invalid AnimationComponent elements object");
                return loadStatus;
            }
            const bool enumsOk = CheckRawEnumFields(ar, rawErr);
            ar.End();
            if (!enumsOk) {
                loadStatus = AnimationStatus::Error(AnimationError::InvalidAsset, rawErr);
                return loadStatus;
            }
            AnimationComponentData candidate{};
            ar.LoadValueObject(candidate);
            if (!ar.GetError().empty()) {
                loadStatus = AnimationStatus::Error(AnimationError::InvalidAsset, ar.GetError());
                return loadStatus;
            }
            const auto status = ValidateData(candidate);
            if (!status) {
                loadStatus = status;
                return loadStatus;
            }
            data       = std::move(candidate);
            loadStatus = AnimationStatus::Ok();
            return loadStatus;
        }

        if (!CheckRawEnumFields(ar, rawErr)) {
            loadStatus = AnimationStatus::Error(AnimationError::InvalidAsset, rawErr);
            return loadStatus;
        }
        AnimationComponentData backup = data;
        ComponentAdaptor<AnimationComponentData>::LoadJson(ar);
        if (!ar.GetError().empty()) {
            data       = std::move(backup);
            loadStatus = AnimationStatus::Error(AnimationError::InvalidAsset, ar.GetError());
            return loadStatus;
        }
        const auto status = ValidateData(data);
        if (!status) {
            data       = std::move(backup);
            loadStatus = status;
            return loadStatus;
        }
        loadStatus = AnimationStatus::Ok();
        return loadStatus;
    }

    bool AnimationComponent::TryAttachToWorld(std::string &error)
    {
        if (!loadStatus) {
            error = loadStatus.message;
            return false;
        }
        OnAttachToWorld();
        return true;
    }

    void AnimationComponent::OnAttachToWorld()
    {
        attachmentId = Uuid::Create();
    }

    void AnimationComponent::OnDetachFromWorld()
    {
        attachmentId = {};
    }

} // namespace sky::animation
