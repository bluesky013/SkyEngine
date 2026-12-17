#pragma once

#include <core/math/Vector3.h>
#include <core/name/Name.h>
#include <core/util/Uuid.h>
#include <framework/world/Component.h>
#include <particle/ParticleTypes.h>

#include <string_view>
#include <vector>

namespace sky::particle {

    inline constexpr std::string_view kParticleComponentName = "ParticleComponent";

    struct ParticleComponentData {
        Uuid                                effect;
        bool                                autoplay       = true;
        bool                                loop           = true;
        bool                                visible        = true;
        float                               rateScale      = 1.f;
        uint32_t                            budget         = 0u;
        bool                                externalInputs = false;
        bool                                cameraRelative = false;
        Vector3                             cameraOffset{0.f, 10.f, 0.f};
        Vector3                             spawnHalfExtent{10.f, 5.f, 10.f};
        Name                                soloEmitter;
        std::vector<ParticleUserParamValue> userParamOverrides;

        bool operator==(const ParticleComponentData &) const = default;
    };

    class ParticleComponent final : public ComponentAdaptor<ParticleComponentData> {
    public:
        COMPONENT_RUNTIME_INFO(ParticleComponent)
        static void Reflect(SerializationContext *context);

        void OnAttachToWorld() override
        {
            attachment = Uuid::Create();
        }
        void OnDetachFromWorld() override
        {
            attachment = {};
        }

        void SetEffect(const Uuid &value)
        {
            data.effect = value;
        }
        const Uuid &GetEffect() const
        {
            return data.effect;
        }
        void SetAutoplay(bool value)
        {
            data.autoplay = value;
        }
        bool GetAutoplay() const
        {
            return data.autoplay;
        }
        void SetLoop(bool value)
        {
            data.loop = value;
        }
        bool GetLoop() const
        {
            return data.loop;
        }
        void SetVisible(bool value)
        {
            data.visible = value;
        }
        bool GetVisible() const
        {
            return data.visible;
        }
        void SetRateScale(float value)
        {
            data.rateScale = value;
        }
        float GetRateScale() const
        {
            return data.rateScale;
        }
        void SetBudget(uint32_t value)
        {
            data.budget = value;
        }
        uint32_t GetBudget() const
        {
            return data.budget;
        }
        const Uuid &GetAttachment() const
        {
            return attachment;
        }
        void SetExternalInputs(bool value)
        {
            data.externalInputs = value;
        }
        bool GetExternalInputs() const
        {
            return data.externalInputs;
        }
        void SetCameraRelative(bool value)
        {
            data.cameraRelative = value;
        }
        bool GetCameraRelative() const
        {
            return data.cameraRelative;
        }
        void SetCameraOffset(const Vector3 &value)
        {
            data.cameraOffset = value;
        }
        const Vector3 &GetCameraOffset() const
        {
            return data.cameraOffset;
        }
        void SetSpawnHalfExtent(const Vector3 &value)
        {
            data.spawnHalfExtent = value;
        }
        const Vector3 &GetSpawnHalfExtent() const
        {
            return data.spawnHalfExtent;
        }
        void SetSoloEmitter(Name value)
        {
            data.soloEmitter = value;
        }
        Name GetSoloEmitter() const
        {
            return data.soloEmitter;
        }
        void SetUserParamOverrides(std::vector<ParticleUserParamValue> value)
        {
            data.userParamOverrides = std::move(value);
        }
        const std::vector<ParticleUserParamValue> &GetUserParamOverrides() const
        {
            return data.userParamOverrides;
        }

    private:
        Uuid attachment;
    };

} // namespace sky::particle
