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
                if (const auto error = ValidateSceneTsaa(loaded.tsaa))
                    archive.SetError(error->message);
            if (archive.GetError().empty())
                if (const auto error = ValidateScenePostProcessSettings(loaded.postProcess))
                    archive.SetError(error->message);
            if (archive.GetError().empty() && loaded.tsaa.mode != SceneTsaaMode::NONE && !loaded.hdr)
                archive.SetError("TSAA requires HDR scene rendering");
            if (archive.GetError().empty())
                if (const auto error = ValidateSceneBloom(loaded.bloom))
                    archive.SetError(error->message);
            if (archive.GetError().empty() && loaded.bloom.enabled && !loaded.hdr)
                archive.SetError("Bloom requires HDR scene rendering");
            if (archive.GetError().empty()) {
                data = loaded;
                OnDataChanged({});
            }
        }
        bool SetBloomSettings(const SceneBloomSettings &value)
        {
            if (ValidateSceneBloom(value) || (value.enabled && !data.hdr))
                return false;
            data.bloom = value;
            OnDataChanged("bloom");
            return true;
        }
        const SceneBloomSettings &GetBloomSettings() const
        {
            return data.bloom;
        }
        bool SetTsaaSettings(const SceneTsaaSettings &value)
        {
            if (ValidateSceneTsaa(value) || (value.mode != SceneTsaaMode::NONE && !data.hdr))
                return false;
            data.tsaa = value;
            OnDataChanged("tsaa");
            return true;
        }
        const SceneTsaaSettings &GetTsaaSettings() const
        {
            return data.tsaa;
        }
        void SetDiffuseIrradiance(const Uuid &value)
        {
            data.diffuseIrradiance = value;
            OnDataChanged("diffuseIrradiance");
        }
        void SetGiSettings(const SceneGiSettings &value)
        {
            data.gi = value;
            OnDataChanged("gi");
        }
        const SceneGiSettings &GetGiSettings() const
        {
            return data.gi;
        }
        bool SetPostProcessSettings(const ScenePostProcessSettings &value)
        {
            if (ValidateScenePostProcessSettings(value))
                return false;
            data.postProcess = value;
            OnDataChanged("postProcess");
            return true;
        }
        const ScenePostProcessSettings &GetPostProcessSettings() const
        {
            return data.postProcess;
        }
        const Uuid &GetDiffuseIrradiance() const
        {
            return data.diffuseIrradiance;
        }
        void SetSpecularEnvironment(const Uuid &value)
        {
            data.specularEnvironment = value;
            OnDataChanged("specularEnvironment");
        }
        const Uuid &GetSpecularEnvironment() const
        {
            return data.specularEnvironment;
        }
        void SetBrdfIntegration(const Uuid &value)
        {
            data.brdfIntegration = value;
            OnDataChanged("brdfIntegration");
        }
        const Uuid &GetBrdfIntegration() const
        {
            return data.brdfIntegration;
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
        void SetExposure(float value)
        {
            data.exposure = value;
            OnDataChanged("exposure");
        }
        float GetExposure() const
        {
            return data.exposure;
        }
        void SetExposureMode(RenderExposureMode value)
        {
            data.exposureMode = value;
            OnDataChanged("exposureMode");
        }
        RenderExposureMode GetExposureMode() const
        {
            return data.exposureMode;
        }
        void SetLensTransmittance(float value)
        {
            data.lensTransmittance = value;
            OnDataChanged("lensTransmittance");
        }
        float GetLensTransmittance() const
        {
            return data.lensTransmittance;
        }
        void SetToneMap(RenderToneMapMode value)
        {
            data.toneMap = value;
            OnDataChanged("toneMap");
        }
        RenderToneMapMode GetToneMap() const
        {
            return data.toneMap;
        }
        void SetAtmosphereMultipleScattering(bool value)
        {
            data.atmosphereMultipleScattering = value;
            OnDataChanged("atmosphereMultipleScattering");
        }
        bool GetAtmosphereMultipleScattering() const
        {
            return data.atmosphereMultipleScattering;
        }
        void SetCloudMultipleScattering(bool value)
        {
            data.cloudMultipleScattering = value;
            OnDataChanged("cloudMultipleScattering");
        }
        bool GetCloudMultipleScattering() const
        {
            return data.cloudMultipleScattering;
        }
        void SetGroundAlbedo(const Vector3 &value)
        {
            data.groundAlbedo = value;
            OnDataChanged("groundAlbedo");
        }
        const Vector3 &GetGroundAlbedo() const
        {
            return data.groundAlbedo;
        }
        void SetEnabled(bool value)
        {
            data.enabled = value;
            OnDataChanged("enabled");
        }
        bool GetEnabled() const
        {
            return data.enabled;
        }
        bool SetHdr(bool value)
        {
            if (!value && (data.tsaa.mode != SceneTsaaMode::NONE || data.bloom.enabled))
                return false;
            data.hdr = value;
            OnDataChanged("hdr");
            return true;
        }
        bool GetHdr() const
        {
            return data.hdr;
        }
    };
} // namespace sky::aurora
