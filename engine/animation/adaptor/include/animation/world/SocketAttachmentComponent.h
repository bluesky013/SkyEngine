#pragma once

#include <animation/assets/AnimationComponentData.h>
#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationStatus.h>
#include <framework/world/Component.h>

#include <string>

namespace sky::animation {

    // Drives an actor's TransformComponent from a target actor's Skeleton Socket or Bone each frame.
    class SocketAttachmentComponent final : public ComponentAdaptor<SocketAttachmentComponentData> {
    public:
        SocketAttachmentComponent()           = default;
        ~SocketAttachmentComponent() override = default;

        static void Reflect(SerializationContext *context);
        COMPONENT_RUNTIME_INFO(SocketAttachmentComponent)

        bool            ValidatePersistentData(const void *candidate, std::string &error) const override;
        void            LoadJson(JsonInputArchive &ar) override;
        AnimationStatus TryLoadJson(JsonInputArchive &ar);
        bool            TryAttachToWorld(std::string &error) override;
        void            OnAttachToWorld() override;
        void            OnDetachFromWorld() override;

        const Uuid &GetAttachmentId() const noexcept { return attachmentId; }

        bool SetConfig(const SocketAttachmentComponentData &next)
        {
            std::string error;
            return ApplyPersistentData(&next, error);
        }

        void SetTargetActor(const Uuid &id)
        {
            data.targetActor = id;
            NotifyDataChanged("targetActor");
        }
        bool SetTargetKind(AttachmentTargetKind kind) noexcept
        {
            if (!IsValidAttachmentTargetKind(static_cast<uint32_t>(kind))) {
                return false;
            }
            data.targetKind = kind;
            NotifyDataChanged("targetKind");
            return true;
        }
        void SetTargetName(std::string name)
        {
            data.targetName = std::move(name);
            NotifyDataChanged("targetName");
        }
        bool SetLocalOffset(const Transform &offset)
        {
            if (!IsFiniteTransform(offset)) {
                return false;
            }
            data.localOffset = offset;
            NotifyDataChanged("localOffset");
            return true;
        }
        bool SetScaleRule(SocketScaleRule rule) noexcept
        {
            if (!IsValidSocketScaleRule(static_cast<uint32_t>(rule))) {
                return false;
            }
            data.scaleRule = rule;
            NotifyDataChanged("scaleRule");
            return true;
        }
        bool SetMissingPolicy(AttachmentMissingPolicy policy) noexcept
        {
            if (!IsValidAttachmentMissingPolicy(static_cast<uint32_t>(policy))) {
                return false;
            }
            data.missingPolicy = policy;
            NotifyDataChanged("missingPolicy");
            return true;
        }
        void SetEnabled(bool v) noexcept
        {
            data.enabled = v;
            NotifyDataChanged("enabled");
        }

        const Uuid             &GetTargetActor() const noexcept { return data.targetActor; }
        AttachmentTargetKind    GetTargetKind() const noexcept { return data.targetKind; }
        const std::string      &GetTargetName() const noexcept { return data.targetName; }
        const Transform        &GetLocalOffset() const noexcept { return data.localOffset; }
        SocketScaleRule         GetScaleRule() const noexcept { return data.scaleRule; }
        AttachmentMissingPolicy GetMissingPolicy() const noexcept { return data.missingPolicy; }
        bool                    IsEnabled() const noexcept { return data.enabled; }

        // Last resolution diagnostic published by SocketAttachmentResolver (non-serialized).
        const AnimationStatus &GetLastDiagnostic() const noexcept { return lastDiagnostic; }
        void                   SetLastDiagnostic(AnimationStatus s) { lastDiagnostic = std::move(s); }

    private:
        Uuid            attachmentId;
        AnimationStatus loadStatus;
        AnimationStatus lastDiagnostic;
    };

} // namespace sky::animation
