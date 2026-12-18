//
// Point light component. Position comes from the entity transform.
//

#pragma once

#include <aurora/adaptor/components/AuroraComponentData.h>
#include <aurora/adaptor/renderer/SceneComponentEvent.h>

namespace sky::aurora {

    class PointLightComponent : public SceneComponentAdaptor<PointLightData> {
    public:
        PointLightComponent()           = default;
        ~PointLightComponent() override = default;

        COMPONENT_RUNTIME_INFO(PointLightComponent)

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

        void SetRange(float value)
        {
            data.range = value;
            OnDataChanged("range");
        }
        float GetRange() const
        {
            return data.range;
        }
    };

} // namespace sky::aurora
