#pragma once

#include <animation/assets/AnimationComponentData.h>
#include <animation/core/AnimationStatus.h>
#include <framework/world/Component.h>

#include <cmath>
#include <string>
#include <vector>

namespace sky::animation {

    class AnimationComponent final : public ComponentAdaptor<AnimationComponentData> {
    public:
        AnimationComponent()           = default;
        ~AnimationComponent() override = default;

        static void Reflect(SerializationContext *context);
        COMPONENT_RUNTIME_INFO(AnimationComponent)

        bool            ValidatePersistentData(const void *candidate, std::string &error) const override;
        void            LoadJson(JsonInputArchive &ar) override;
        AnimationStatus TryLoadJson(JsonInputArchive &ar);
        bool            TryAttachToWorld(std::string &error) override;
        void            OnAttachToWorld() override;
        void            OnDetachFromWorld() override;

        const Uuid &GetAttachmentId() const noexcept { return attachmentId; }

        bool SetConfig(const AnimationComponentData &next)
        {
            std::string error;
            return ApplyPersistentData(&next, error);
        }

        bool SetMode(AnimationMode mode) noexcept
        {
            if (!IsValidAnimationMode(static_cast<uint32_t>(mode))) {
                return false;
            }
            data.mode = mode;
            NotifyDataChanged("mode");
            return true;
        }
        bool SetRootPolicy(AnimationRootPolicy policy) noexcept
        {
            if (!IsValidAnimationRootPolicy(static_cast<uint32_t>(policy))) {
                return false;
            }
            data.rootPolicy = policy;
            NotifyDataChanged("rootPolicy");
            return true;
        }
        bool SetLodTier(AnimLodTier tier) noexcept
        {
            if (!IsValidAnimLodTier(static_cast<uint32_t>(tier))) {
                return false;
            }
            data.lodTier = tier;
            NotifyDataChanged("lodTier");
            return true;
        }

        AnimationMode                                  GetMode() const noexcept { return data.mode; }
        AnimationRootPolicy                            GetRootPolicy() const noexcept { return data.rootPolicy; }
        AnimLodTier                                    GetLodTier() const noexcept { return data.lodTier; }
        const Uuid                                    &GetSkeletonUuid() const noexcept { return data.skeleton; }
        const Uuid                                    &GetClipUuid() const noexcept { return data.clip; }
        const Uuid                                    &GetGraphUuid() const noexcept { return data.graph; }
        bool                                           GetAutoplay() const noexcept { return data.autoplay; }
        bool                                           GetLoop() const noexcept { return data.loop; }
        float                                          GetPlayRate() const noexcept { return data.playRate; }
        const std::vector<AnimationParameterOverride> &GetParameters() const noexcept { return data.parameters; }

        void SetSkeletonUuid(const Uuid &id)
        {
            data.skeleton = id;
            NotifyDataChanged("skeleton");
        }
        void SetClipUuid(const Uuid &id)
        {
            data.clip = id;
            NotifyDataChanged("clip");
        }
        void SetGraphUuid(const Uuid &id)
        {
            data.graph = id;
            NotifyDataChanged("graph");
        }
        bool SetParameters(std::vector<AnimationParameterOverride> params)
        {
            for (const auto &ov : params) {
                if (!IsValidAnimationParamOverrideKind(static_cast<uint32_t>(ov.kind)) || !std::isfinite(ov.floatValue) ||
                    !std::isfinite(ov.vec3Value.x) || !std::isfinite(ov.vec3Value.y) || !std::isfinite(ov.vec3Value.z)) {
                    return false;
                }
            }
            data.parameters = std::move(params);
            NotifyDataChanged("parameters");
            return true;
        }
        void SetAutoplay(bool v) noexcept
        {
            data.autoplay = v;
            NotifyDataChanged("autoplay");
        }
        void SetLoop(bool v) noexcept
        {
            data.loop = v;
            NotifyDataChanged("loop");
        }
        bool SetPlayRate(float rate) noexcept
        {
            if (!std::isfinite(rate) || rate < 0.f) {
                return false;
            }
            data.playRate = rate;
            NotifyDataChanged("playRate");
            return true;
        }

    private:
        Uuid            attachmentId;
        AnimationStatus loadStatus;
    };

} // namespace sky::animation
