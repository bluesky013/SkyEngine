#include <animation/world/SocketAttachmentComponent.h>

#include <animation/core/AnimationMath.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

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
                        outError = std::string("SocketAttachmentComponent enum member ") + label + " out of range";
                        ok       = false;
                    }
                };
                if (key == "targetKind") {
                    checkU64(static_cast<uint64_t>(AttachmentTargetKind::END), "targetKind");
                } else if (key == "scaleRule") {
                    checkU64(static_cast<uint64_t>(SocketScaleRule::END), "scaleRule");
                } else if (key == "missingPolicy") {
                    checkU64(static_cast<uint64_t>(AttachmentMissingPolicy::END), "missingPolicy");
                }
            });
            return ok;
        }

        AnimationStatus ValidateData(const SocketAttachmentComponentData &cfg)
        {
            if (!IsValidAttachmentTargetKind(static_cast<uint32_t>(cfg.targetKind))) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "SocketAttachmentComponent targetKind out of range");
            }
            if (!IsValidSocketScaleRule(static_cast<uint32_t>(cfg.scaleRule))) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "SocketAttachmentComponent scaleRule out of range");
            }
            if (!IsValidAttachmentMissingPolicy(static_cast<uint32_t>(cfg.missingPolicy))) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "SocketAttachmentComponent missingPolicy out of range");
            }
            if (!IsFiniteTransform(cfg.localOffset)) {
                return AnimationStatus::Error(AnimationError::InvalidSocket, "SocketAttachmentComponent localOffset must be finite");
            }
            return AnimationStatus::Ok();
        }

    } // namespace

    void SocketAttachmentComponent::Reflect(SerializationContext *context)
    {
        context->Register<SocketAttachmentComponent>(kSocketAttachmentComponentName);
        ComponentFactory::Get()->RegisterComponent<SocketAttachmentComponent>(
            *context, ComponentFactory::ComponentRegistration{{Name("Animation")}, nullptr, "Animation"});
    }

    bool SocketAttachmentComponent::ValidatePersistentData(const void *candidate, std::string &error) const
    {
        if (candidate == nullptr) {
            error = "SocketAttachmentComponent candidate is null";
            return false;
        }
        const auto status = ValidateData(*static_cast<const SocketAttachmentComponentData *>(candidate));
        if (!status) {
            error = status.message;
            return false;
        }
        return true;
    }

    void SocketAttachmentComponent::LoadJson(JsonInputArchive &ar)
    {
        (void)TryLoadJson(ar);
    }

    AnimationStatus SocketAttachmentComponent::TryLoadJson(JsonInputArchive &ar)
    {
        std::string rawErr;
        if (ar.HasMember("elements")) {
            if (!ar.Start("elements")) {
                loadStatus = AnimationStatus::Error(AnimationError::InvalidSocket, "Invalid SocketAttachmentComponent elements object");
                return loadStatus;
            }
            const bool enumsOk = CheckRawEnumFields(ar, rawErr);
            ar.End();
            if (!enumsOk) {
                loadStatus = AnimationStatus::Error(AnimationError::InvalidSocket, rawErr);
                return loadStatus;
            }
            SocketAttachmentComponentData candidate{};
            ar.LoadValueObject(candidate);
            if (!ar.GetError().empty()) {
                loadStatus = AnimationStatus::Error(AnimationError::InvalidSocket, ar.GetError());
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
            loadStatus = AnimationStatus::Error(AnimationError::InvalidSocket, rawErr);
            return loadStatus;
        }
        SocketAttachmentComponentData backup = data;
        ComponentAdaptor<SocketAttachmentComponentData>::LoadJson(ar);
        if (!ar.GetError().empty()) {
            data       = std::move(backup);
            loadStatus = AnimationStatus::Error(AnimationError::InvalidSocket, ar.GetError());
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

    bool SocketAttachmentComponent::TryAttachToWorld(std::string &error)
    {
        if (!loadStatus) {
            error = loadStatus.message;
            return false;
        }
        OnAttachToWorld();
        return true;
    }

    void SocketAttachmentComponent::OnAttachToWorld()
    {
        attachmentId   = Uuid::Create();
        lastDiagnostic = AnimationStatus::Ok();
    }

    void SocketAttachmentComponent::OnDetachFromWorld()
    {
        attachmentId   = {};
        lastDiagnostic = AnimationStatus::Ok();
    }

} // namespace sky::animation
