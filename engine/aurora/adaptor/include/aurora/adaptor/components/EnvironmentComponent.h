#pragma once

#include <aurora/adaptor/components/AuroraComponentData.h>
#include <aurora/adaptor/renderer/SceneComponentEvent.h>

namespace sky::aurora {
    class EnvironmentComponent : public SceneComponentAdaptor<EnvironmentData> {
    public:
        COMPONENT_RUNTIME_INFO(EnvironmentComponent)
        static void Reflect(SerializationContext *context);
        void        LoadJson(JsonInputArchive &archive) override
        {
            EnvironmentData loaded{};
            archive.LoadValueObject(loaded);
            if (archive.GetError().empty())
                if (const auto error = ValidateSceneGi(loaded.gi))
                    archive.SetError(error->message);
            if (archive.GetError().empty())
                data = loaded;
        }
        void SetDiffuseIrradiance(const Uuid &value)
        {
            data.diffuseIrradiance = value;
        }
        void SetGiSettings(const SceneGiSettings &value)
        {
            data.gi = value;
        }
        const SceneGiSettings &GetGiSettings() const
        {
            return data.gi;
        }
        const Uuid &GetDiffuseIrradiance() const
        {
            return data.diffuseIrradiance;
        }
        void SetSpecularEnvironment(const Uuid &value)
        {
            data.specularEnvironment = value;
        }
        const Uuid &GetSpecularEnvironment() const
        {
            return data.specularEnvironment;
        }
        void SetBrdfIntegration(const Uuid &value)
        {
            data.brdfIntegration = value;
        }
        const Uuid &GetBrdfIntegration() const
        {
            return data.brdfIntegration;
        }
        void SetIntensity(float value)
        {
            data.intensity = value;
        }
        float GetIntensity() const
        {
            return data.intensity;
        }
        void SetExposure(float value)
        {
            data.exposure = value;
        }
        float GetExposure() const
        {
            return data.exposure;
        }
        void SetExposureMode(RenderExposureMode value)
        {
            data.exposureMode = value;
        }
        RenderExposureMode GetExposureMode() const
        {
            return data.exposureMode;
        }
        void SetLensTransmittance(float value)
        {
            data.lensTransmittance = value;
        }
        float GetLensTransmittance() const
        {
            return data.lensTransmittance;
        }
        void SetToneMap(RenderToneMapMode value)
        {
            data.toneMap = value;
        }
        RenderToneMapMode GetToneMap() const
        {
            return data.toneMap;
        }
        void SetAtmosphereMultipleScattering(bool value)
        {
            data.atmosphereMultipleScattering = value;
        }
        bool GetAtmosphereMultipleScattering() const
        {
            return data.atmosphereMultipleScattering;
        }
        void SetCloudMultipleScattering(bool value)
        {
            data.cloudMultipleScattering = value;
        }
        bool GetCloudMultipleScattering() const
        {
            return data.cloudMultipleScattering;
        }
        void SetGroundAlbedo(const Vector3 &value)
        {
            data.groundAlbedo = value;
        }
        const Vector3 &GetGroundAlbedo() const
        {
            return data.groundAlbedo;
        }
        void SetEnabled(bool value)
        {
            data.enabled = value;
        }
        bool GetEnabled() const
        {
            return data.enabled;
        }
        void SetHdr(bool value)
        {
            data.hdr = value;
        }
        bool GetHdr() const
        {
            return data.hdr;
        }
    };
} // namespace sky::aurora
