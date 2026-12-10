//
// Created on 2026/11/15.
//

#include <aurora/adaptor/assets/AuroraAssetReflection.h>

#include <aurora/adaptor/assets/ImageAsset.h>
#include <aurora/adaptor/assets/LodGroupAsset.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <aurora/adaptor/assets/MaterialReflection.h>
#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/adaptor/assets/SkinAsset.h>
#include <aurora/adaptor/components/AuroraComponentData.h>
#include <core/hash/Fnv1a.h>
#include <core/shapes/Bounds.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

namespace sky::aurora {
    namespace {
        template <typename T>
        void LoadLightingEnum(T &value, JsonInputArchive &archive)
        {
            uint64_t raw = 0;
            if (!archive.TryLoadUint64(raw))
                return;
            if (raw >= static_cast<uint64_t>(T::END)) {
                archive.SetError("Invalid physical lighting unit, exposure mode or tone map mode");
                return;
            }
            value = static_cast<T>(raw);
        }

        template <class Data>
        void RegisterPersistentComponent(const char *name)
        {
            const bool registered =
                ComponentFactory::Get()->RegisterPersistentDataType(Uuid::CreateWithSeed(Fnv1a32(name)), TypeInfoObj<Data>::Get()->RtInfo());
            SKY_ASSERT(registered);
        }
    } // namespace

    void RegisterAuroraAssetTypes(SerializationContext *context)
    {
        context->Register<BoundingBoxSphere>("BoundingBoxSphere")
            .Member<&BoundingBoxSphere::center>("center")
            .Member<&BoundingBoxSphere::extent>("extent")
            .Member<&BoundingBoxSphere::radius>("radius");

        context->Register<sky::aurora::MeshAssetData>("MeshAssetData")
            .BinLoad<&sky::aurora::MeshAssetData::Load>()
            .BinSave<&sky::aurora::MeshAssetData::Save>();

        context->Register<sky::aurora::SkinAssetData>("SkinAssetData")
            .BinLoad<&sky::aurora::SkinAssetData::Load>()
            .BinSave<&sky::aurora::SkinAssetData::Save>();

        sky::aurora::RegisterMaterialReflection(context);

        context->Register<sky::aurora::MaterialInstanceAssetData>("MaterialInstanceAssetData")
            .BinLoad<&sky::aurora::MaterialInstanceAssetData::Load>()
            .BinSave<&sky::aurora::MaterialInstanceAssetData::Save>();

        context->Register<sky::aurora::ImageAssetData>("ImageAssetData")
            .BinLoad<&sky::aurora::ImageAssetData::Load>()
            .BinSave<&sky::aurora::ImageAssetData::Save>();

        context->Register<sky::aurora::LodGroupAssetData>("LodGroupAssetData")
            .BinLoad<&sky::aurora::LodGroupAssetData::Load>()
            .BinSave<&sky::aurora::LodGroupAssetData::Save>();

        auto *manager = AssetManager::Get();
        manager->RegisterAssetHandler<sky::aurora::Mesh>();
        manager->RegisterAssetHandler<sky::aurora::Skin>();
        manager->RegisterAssetHandler<sky::aurora::Material>();
        manager->RegisterAssetHandler<sky::aurora::MaterialInstance>();
        manager->RegisterAssetHandler<sky::aurora::Texture>();
        manager->RegisterAssetHandler<sky::aurora::LodGroup>();

        context->Register<RenderLightUnit>("RenderLightUnit")
            .EnumRange(RenderLightUnit::LEGACY_RELATIVE, RenderLightUnit::END)
            .JsonLoad<&LoadLightingEnum<RenderLightUnit>>()
            .Enum(RenderLightUnit::LEGACY_RELATIVE, "Legacy Relative")
            .Enum(RenderLightUnit::PHOTOMETRIC, "Photometric (Directional Lux / Punctual Candela)");
        context->Register<RenderExposureMode>("RenderExposureMode")
            .EnumRange(RenderExposureMode::RELATIVE_STOPS, RenderExposureMode::END)
            .JsonLoad<&LoadLightingEnum<RenderExposureMode>>()
            .Enum(RenderExposureMode::RELATIVE_STOPS, "Relative")
            .Enum(RenderExposureMode::EV100, "EV100");
        context->Register<RenderToneMapMode>("RenderToneMapMode")
            .EnumRange(RenderToneMapMode::REINHARD, RenderToneMapMode::END)
            .JsonLoad<&LoadLightingEnum<RenderToneMapMode>>()
            .Enum(RenderToneMapMode::REINHARD, "Reinhard")
            .Enum(RenderToneMapMode::ACES_FITTED, "Filmic (ACES fit)")
            .Enum(RenderToneMapMode::FILMIC_CALIBRATED, "Filmic (calibrated gray)");

        context->Register<SceneTsaaMode>("SceneTsaaMode")
            .EnumRange(SceneTsaaMode::NONE, SceneTsaaMode::END)
            .JsonLoad<&LoadLightingEnum<SceneTsaaMode>>()
            .Enum(SceneTsaaMode::NONE, "None")
            .Enum(SceneTsaaMode::TSAA, "TSAA");
        context->Register<SceneTsaaDebug>("SceneTsaaDebug")
            .EnumRange(SceneTsaaDebug::COMPOSITE, SceneTsaaDebug::END)
            .JsonLoad<&LoadLightingEnum<SceneTsaaDebug>>()
            .Enum(SceneTsaaDebug::COMPOSITE, "Composite")
            .Enum(SceneTsaaDebug::MOTION, "Motion")
            .Enum(SceneTsaaDebug::VALIDITY, "Motion Validity")
            .Enum(SceneTsaaDebug::REACTIVE, "Reactive Response")
            .Enum(SceneTsaaDebug::HISTORY_WEIGHT, "History Weight")
            .Enum(SceneTsaaDebug::RESET, "History Reset")
            .Enum(SceneTsaaDebug::JITTER_PHASE, "Jitter Phase")
            .Enum(SceneTsaaDebug::REJECTION_REASON, "Rejection Reason");
        context->Register<SceneTsaaSettings>("SceneTsaaSettings")
            .Member<&SceneTsaaSettings::SetMode, &SceneTsaaSettings::GetMode>("mode")
            .Member<&SceneTsaaSettings::SetHistoryWeight, &SceneTsaaSettings::GetHistoryWeight>("historyWeight")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(.97f))
            .Member<&SceneTsaaSettings::SetVarianceGamma, &SceneTsaaSettings::GetVarianceGamma>("varianceGamma")
            .Property(CommonPropertyKey::RANGE_MIN, Any(.5f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(2.f))
            .Member<&SceneTsaaSettings::SetSharpen, &SceneTsaaSettings::GetSharpen>("sharpen")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(1.f))
            .Member<&SceneTsaaSettings::SetDebug, &SceneTsaaSettings::GetDebug>("debug")
            .Member<&SceneTsaaSettings::SetStatistics, &SceneTsaaSettings::GetStatistics>("statistics");

        context->Register<SceneGiDebug>("SceneGiDebug")
            .EnumRange(SceneGiDebug::COMPOSITE, SceneGiDebug::END)
            .JsonLoad<&LoadLightingEnum<SceneGiDebug>>()
            .Enum(SceneGiDebug::COMPOSITE, "Composite")
            .Enum(SceneGiDebug::INDIRECT_ONLY, "Indirect Only");
        context->Register<SceneGiMethod>("SceneGiMethod")
            .EnumRange(SceneGiMethod::PROBES, SceneGiMethod::END)
            .JsonLoad<&LoadLightingEnum<SceneGiMethod>>()
            .Enum(SceneGiMethod::PROBES, "Probes")
            .Enum(SceneGiMethod::VCT, "VCT Prototype")
            .Enum(SceneGiMethod::VCT_PROBES, "VCT Probe Cache Prototype");
        context->Register<SceneGiSettings>("SceneGiSettings")
            .Member<&SceneGiSettings::method>("method")
            .Member<&SceneGiSettings::vctConeCount>("vctConeCount")
            .Property(CommonPropertyKey::RANGE_MIN, Any(4u))
            .Property(CommonPropertyKey::RANGE_MAX, Any(7u))
            .Property(CommonPropertyKey::RANGE_STEP, Any(3u))
            .Member<&SceneGiSettings::vctResolution>("vctResolution")
            .Property(CommonPropertyKey::RANGE_MIN, Any(32u))
            .Property(CommonPropertyKey::RANGE_MAX, Any(64u))
            .Property(CommonPropertyKey::RANGE_STEP, Any(32u))
            .Member<&SceneGiSettings::vctForceFullUpdate>("vctForceFullUpdate")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0u))
            .Property(CommonPropertyKey::RANGE_MAX, Any(1u))
            .Member<&SceneGiSettings::SetEnabled, &SceneGiSettings::IsEnabled>("enabled")
            .Member<&SceneGiSettings::origin>("origin")
            .Member<&SceneGiSettings::spacing>("spacing")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.05f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(1000.f))
            .Member<&SceneGiSettings::countX>("countX")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(2u))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(32u))
            .Member<&SceneGiSettings::countY>("countY")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(2u))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(32u))
            .Member<&SceneGiSettings::countZ>("countZ")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(2u))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(32u))
            .Member<&SceneGiSettings::raysPerProbe>("raysPerProbe")
            .Member<&SceneGiSettings::probesPerFrame>("probesPerFrame")
            .Member<&SceneGiSettings::maxDistance>("maxDistance")
            .Member<&SceneGiSettings::normalBias>("normalBias")
            .Member<&SceneGiSettings::historyWeight>("historyWeight")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(0.99f))
            .Member<&SceneGiSettings::strength>("strength")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(8.f))
            .Member<&SceneGiSettings::debug>("debug");
        context->Register<EnvironmentData>("EnvironmentData")
            .Member<&EnvironmentData::diffuseIrradiance>("diffuseIrradiance")
            .Member<&EnvironmentData::specularEnvironment>("specularEnvironment")
            .Member<&EnvironmentData::brdfIntegration>("brdfIntegration")
            .Member<&EnvironmentData::intensity>("intensity")
            .Member<&EnvironmentData::exposure>("exposure")
            .Member<&EnvironmentData::exposureMode>("exposureMode")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(RenderExposureMode::RELATIVE_STOPS))
            .Member<&EnvironmentData::lensTransmittance>("lensTransmittance")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.65f))
            .Member<&EnvironmentData::toneMap>("toneMap")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(RenderToneMapMode::REINHARD))
            .Member<&EnvironmentData::atmosphereMultipleScattering>("atmosphereMultipleScattering")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(true))
            .Member<&EnvironmentData::cloudMultipleScattering>("cloudMultipleScattering")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(true))
            .Member<&EnvironmentData::groundAlbedo>("groundAlbedo")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(Vector3{}))
            .Member<&EnvironmentData::enabled>("enabled")
            .Member<&EnvironmentData::hdr>("hdr")
            .Member<&EnvironmentData::tsaa>("tsaa")
            .Member<&EnvironmentData::gi>("gi")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(SceneGiSettings{}));
        context->Register<SkeletalPoseMode>("SkeletalPoseMode")
            .Enum(SkeletalPoseMode::ReferencePose, "ReferencePose")
            .Enum(SkeletalPoseMode::SameActorAnimation, "SameActorAnimation");
        context->Register<SkeletalMeshComponentData>("SkeletalMeshComponentData")
            .Member<&SkeletalMeshComponentData::mesh>("mesh")
            .Member<&SkeletalMeshComponentData::skin>("skin")
            .Member<&SkeletalMeshComponentData::skeleton>("skeleton")
            .Member<&SkeletalMeshComponentData::material>("material")
            .Member<&SkeletalMeshComponentData::pose>("pose")
            .Member<&SkeletalMeshComponentData::castShadow>("castShadow")
            .Member<&SkeletalMeshComponentData::receiveShadow>("receiveShadow");
        context->Register<StaticMeshComponentData>("StaticMeshComponentData")
            .Member<&StaticMeshComponentData::mesh>("mesh")
            .Member<&StaticMeshComponentData::material>("material")
            .Member<&StaticMeshComponentData::castShadow>("castShadow")
            .Member<&StaticMeshComponentData::receiveShadow>("receiveShadow");
        context->Register<LodGroupComponentData>("LodGroupComponentData")
            .Member<&LodGroupComponentData::lodGroup>("lodGroup")
            .Member<&LodGroupComponentData::castShadow>("castShadow")
            .Member<&LodGroupComponentData::receiveShadow>("receiveShadow");
        context->Register<CameraComponentData>("CameraComponentData")
            .Member<&CameraComponentData::fov>("fov")
            .Member<&CameraComponentData::nearZ>("nearZ")
            .Member<&CameraComponentData::farZ>("farZ");
        context->Register<DirectLightData>("DirectLightData")
            .Member<&DirectLightData::color>("color")
            .Member<&DirectLightData::intensity>("intensity")
            .Member<&DirectLightData::unit>("unit")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(RenderLightUnit::LEGACY_RELATIVE))
            .Member<&DirectLightData::castShadow>("castShadow");
        context->Register<PointLightData>("PointLightData")
            .Member<&PointLightData::color>("color")
            .Member<&PointLightData::intensity>("intensity")
            .Member<&PointLightData::unit>("unit")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(RenderLightUnit::LEGACY_RELATIVE))
            .Member<&PointLightData::range>("range");
        context->Register<SpotLightData>("SpotLightData")
            .Member<&SpotLightData::color>("color")
            .Member<&SpotLightData::intensity>("intensity")
            .Member<&SpotLightData::unit>("unit")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(RenderLightUnit::LEGACY_RELATIVE))
            .Member<&SpotLightData::range>("range")
            .Member<&SpotLightData::innerConeAngle>("innerConeAngle")
            .Member<&SpotLightData::outerConeAngle>("outerConeAngle");

        RegisterPersistentComponent<StaticMeshComponentData>("StaticMeshComponent");
        RegisterPersistentComponent<SkeletalMeshComponentData>("SkeletalMeshComponent");
        RegisterPersistentComponent<LodGroupComponentData>("LodGroupComponent");
        RegisterPersistentComponent<CameraComponentData>("CameraComponent");
        RegisterPersistentComponent<DirectLightData>("DirectLightComponent");
        RegisterPersistentComponent<PointLightData>("PointLightComponent");
        RegisterPersistentComponent<SpotLightData>("SpotLightComponent");
        RegisterPersistentComponent<EnvironmentData>("EnvironmentComponent");
    }
} // namespace sky::aurora
