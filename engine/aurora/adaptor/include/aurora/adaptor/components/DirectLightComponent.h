//
// Directional light component. Direction comes from the entity transform.
//

#pragma once

#include <aurora/adaptor/components/AuroraComponentData.h>
#include <aurora/adaptor/renderer/SceneComponentEvent.h>

namespace sky::aurora {

    class DirectLightComponent : public SceneComponentAdaptor<DirectLightData> {
    public:
        DirectLightComponent()           = default;
        ~DirectLightComponent() override = default;

        COMPONENT_RUNTIME_INFO(DirectLightComponent)

        static void Reflect(SerializationContext *context);

        void SetColor(const Vector3 &value)
        {
            data.color = value;
            OnDataChanged("color");
        }
        const Vector3 &GetColor() const
        {
            return data.color;
        }

        void SetIntensity(float value)
        {
            data.intensity = value;
            OnDataChanged("intensity");
        }
        float GetIntensity() const
        {
            return data.intensity;
        }

        void SetUnit(RenderLightUnit value)
        {
            data.unit = value;
            OnDataChanged("unit");
        }
        RenderLightUnit GetUnit() const
        {
            return data.unit;
        }

        void SetCastShadow(bool value)
        {
            data.castShadow = value;
            OnDataChanged("castShadow");
        }
        bool GetCastShadow() const
        {
            return data.castShadow;
        }

        void SetShadowDistance(float value)
        {
            data.shadowDistance = value;
            OnDataChanged("shadowDistance");
        }
        float GetShadowDistance() const
        {
            return data.shadowDistance;
        }

        void SetShadowCascadeCount(uint32_t value)
        {
            data.shadowCascadeCount = value;
            OnDataChanged("shadowCascadeCount");
        }
        uint32_t GetShadowCascadeCount() const
        {
            return data.shadowCascadeCount;
        }

        void SetShadowResolution(uint32_t value)
        {
            data.shadowResolution = value;
            OnDataChanged("shadowResolution");
        }
        uint32_t GetShadowResolution() const
        {
            return data.shadowResolution;
        }

        void SetShadowSplitLambda(float value)
        {
            data.shadowSplitLambda = value;
            OnDataChanged("shadowSplitLambda");
        }
        float GetShadowSplitLambda() const
        {
            return data.shadowSplitLambda;
        }

        void SetShadowTransitionFraction(float value)
        {
            data.shadowTransitionFraction = value;
            OnDataChanged("shadowTransitionFraction");
        }
        float GetShadowTransitionFraction() const
        {
            return data.shadowTransitionFraction;
        }

        void SetShadowFadeFraction(float value)
        {
            data.shadowFadeFraction = value;
            OnDataChanged("shadowFadeFraction");
        }
        float GetShadowFadeFraction() const
        {
            return data.shadowFadeFraction;
        }

        void SetShadowDepthBias(float value)
        {
            data.shadowDepthBias = value;
            OnDataChanged("shadowDepthBias");
        }
        float GetShadowDepthBias() const
        {
            return data.shadowDepthBias;
        }

        void SetShadowSlopeBias(float value)
        {
            data.shadowSlopeBias = value;
            OnDataChanged("shadowSlopeBias");
        }
        float GetShadowSlopeBias() const
        {
            return data.shadowSlopeBias;
        }

        void SetShadowNormalBias(float value)
        {
            data.shadowNormalBias = value;
            OnDataChanged("shadowNormalBias");
        }
        float GetShadowNormalBias() const
        {
            return data.shadowNormalBias;
        }
    };

} // namespace sky::aurora
