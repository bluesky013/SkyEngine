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
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/ISkeletalRigSource.h>
#include <core/shapes/Bounds.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace sky::aurora {
    namespace {
        template <class Data>
        void RegisterPersistentComponent(const char                                 *name,
                                         ComponentFactory::PersistentReferenceCollector collect  = nullptr,
                                         ComponentFactory::PersistentDataValidator      validate = nullptr)
        {
            const bool registered = ComponentFactory::Get()->RegisterPersistentDataType(
                MakeComponentTypeId(name), TypeInfoObj<Data>::Get()->RtInfo(), collect, validate);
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
            .Enum(RenderLightUnit::LEGACY_RELATIVE, "Legacy Relative")
            .Enum(RenderLightUnit::PHOTOMETRIC, "Photometric (Directional Lux / Punctual Candela)");
        context->Register<RenderExposureMode>("RenderExposureMode")
            .EnumRange(RenderExposureMode::RELATIVE_STOPS, RenderExposureMode::END)
            .Enum(RenderExposureMode::RELATIVE_STOPS, "Relative")
            .Enum(RenderExposureMode::EV100, "EV100");
        context->Register<RenderToneMapMode>("RenderToneMapMode")
            .EnumRange(RenderToneMapMode::REINHARD, RenderToneMapMode::END)
            .Enum(RenderToneMapMode::REINHARD, "Reinhard")
            .Enum(RenderToneMapMode::ACES_FITTED, "Filmic (ACES fit)")
            .Enum(RenderToneMapMode::FILMIC_CALIBRATED, "Filmic (calibrated gray)");

        context->Register<SceneTsaaMode>("SceneTsaaMode")
            .EnumRange(SceneTsaaMode::NONE, SceneTsaaMode::END)
            .Enum(SceneTsaaMode::NONE, "None")
            .Enum(SceneTsaaMode::TSAA, "TSAA");
        context->Register<SceneTsaaDebug>("SceneTsaaDebug")
            .EnumRange(SceneTsaaDebug::COMPOSITE, SceneTsaaDebug::END)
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

        context->Register<SceneBloomSettings>("SceneBloomSettings")
            .Member<&SceneBloomSettings::SetEnabled, &SceneBloomSettings::GetEnabled>("enabled")
            .Member<&SceneBloomSettings::SetThreshold, &SceneBloomSettings::GetThreshold>("threshold")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(64.f))
            .Member<&SceneBloomSettings::SetSoftKnee, &SceneBloomSettings::GetSoftKnee>("softKnee")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(1.f))
            .Member<&SceneBloomSettings::SetIntensity, &SceneBloomSettings::GetIntensity>("intensity")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(8.f))
            .Member<&SceneBloomSettings::SetScatter, &SceneBloomSettings::GetScatter>("scatter")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.05f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(0.95f))
            .Member<&SceneBloomSettings::SetClamp, &SceneBloomSettings::GetClamp>("clamp")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(1024.f))
            .Member<&SceneBloomSettings::SetAnamorphicRatio, &SceneBloomSettings::GetAnamorphicRatio>("anamorphicRatio")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(1.f))
            .Member<&SceneBloomSettings::SetAnamorphicTint, &SceneBloomSettings::GetAnamorphicTint>("anamorphicTint")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(4.f));

        context->Register<SceneGiDebug>("SceneGiDebug")
            .EnumRange(SceneGiDebug::COMPOSITE, SceneGiDebug::END)
            .Enum(SceneGiDebug::COMPOSITE, "Composite")
            .Enum(SceneGiDebug::INDIRECT_ONLY, "Indirect Only");
        context->Register<SceneGiMethod>("SceneGiMethod")
            .EnumRange(SceneGiMethod::PROBES, SceneGiMethod::END)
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
        context->Register<SceneGtaoSettings>("SceneGtaoSettings")
            .Member<&SceneGtaoSettings::enabled>("enabled")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(false))
            .Member<&SceneGtaoSettings::radius>("radius")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(1.5f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.05f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(32.f))
            .Member<&SceneGtaoSettings::intensity>("intensity")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(1.0f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(4.f))
            .Member<&SceneGtaoSettings::falloff>("falloff")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(1.0f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.1f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(8.f))
            .Member<&SceneGtaoSettings::directions>("directions")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(uint32_t{4}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(uint32_t{1}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(uint32_t{8}))
            .Member<&SceneGtaoSettings::steps>("steps")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(uint32_t{4}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(uint32_t{1}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(uint32_t{8}))
            .Member<&SceneGtaoSettings::maxScreenRadius>("maxScreenRadius")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(32.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(4.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(128.f));
        context->Register<SceneSsrSettings>("SceneSsrSettings")
            .Member<&SceneSsrSettings::enabled>("enabled")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(false))
            .Member<&SceneSsrSettings::maxDistance>("maxDistance")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(80.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(1.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(500.f))
            .Member<&SceneSsrSettings::thickness>("thickness")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.35f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.01f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(10.f))
            .Member<&SceneSsrSettings::intensity>("intensity")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.85f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(1.f))
            .Member<&SceneSsrSettings::roughnessCutoff>("roughnessCutoff")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.65f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(1.f))
            .Member<&SceneSsrSettings::maxSteps>("maxSteps")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(uint32_t{32}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(uint32_t{4}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(uint32_t{64}));
        context->Register<ScenePostProcessSettings>("ScenePostProcessSettings")
            .Member<&ScenePostProcessSettings::gtao>("gtao")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(SceneGtaoSettings{}))
            .Member<&ScenePostProcessSettings::ssr>("ssr")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(SceneSsrSettings{}));
        context->Register<EnvironmentData>("EnvironmentData")
            .Member<&EnvironmentData::diffuseIrradiance>("diffuseIrradiance")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::Texture>::ASSET_TYPE))
            .Member<&EnvironmentData::specularEnvironment>("specularEnvironment")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::Texture>::ASSET_TYPE))
            .Member<&EnvironmentData::brdfIntegration>("brdfIntegration")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::Texture>::ASSET_TYPE))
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
            .Member<&EnvironmentData::bloom>("bloom")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(SceneBloomSettings{}))
            .Member<&EnvironmentData::gi>("gi")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(SceneGiSettings{}))
            .Member<&EnvironmentData::postProcess>("postProcess")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(ScenePostProcessSettings{}));
        context->Register<SkeletalPoseMode>("SkeletalPoseMode")
            .EnumRange(SkeletalPoseMode::ReferencePose, SkeletalPoseMode::END)
            .Enum(SkeletalPoseMode::ReferencePose, "ReferencePose")
            .Enum(SkeletalPoseMode::SameActorAnimation, "SameActorAnimation")
            .Enum(SkeletalPoseMode::FollowActorPose, "FollowActorPose");
        context->Register<SkeletalMeshComponentData>("SkeletalMeshComponentData")
            .Member<&SkeletalMeshComponentData::mesh>("mesh")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<Mesh>::ASSET_TYPE))
            .Member<&SkeletalMeshComponentData::skin>("skin")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<Skin>::ASSET_TYPE))
            .Member<&SkeletalMeshComponentData::skeleton>("skeleton")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(SKELETON_ASSET_TYPE))
            .Member<&SkeletalMeshComponentData::material>("material")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<Material>::ASSET_TYPE))
            .Member<&SkeletalMeshComponentData::pose>("pose")
            .Member<&SkeletalMeshComponentData::poseTargetActor>("poseTargetActor")
            .Member<&SkeletalMeshComponentData::castShadow>("castShadow")
            .Member<&SkeletalMeshComponentData::receiveShadow>("receiveShadow");
        context->Register<StaticMeshComponentData>("StaticMeshComponentData")
            .Member<&StaticMeshComponentData::mesh>("mesh")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::Mesh>::ASSET_TYPE))
            .Member<&StaticMeshComponentData::material>("material")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::Material>::ASSET_TYPE))
            .Member<&StaticMeshComponentData::castShadow>("castShadow")
            .Member<&StaticMeshComponentData::receiveShadow>("receiveShadow");
        context->Register<InstancedStaticMeshComponentData>("InstancedStaticMeshComponentData")
            .Member<&InstancedStaticMeshComponentData::mesh>("mesh")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::Mesh>::ASSET_TYPE))
            .Member<&InstancedStaticMeshComponentData::material>("material")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::Material>::ASSET_TYPE))
            .Member<&InstancedStaticMeshComponentData::transforms>("transforms")
            .Member<&InstancedStaticMeshComponentData::castShadow>("castShadow")
            .Member<&InstancedStaticMeshComponentData::receiveShadow>("receiveShadow")
            .Member<&InstancedStaticMeshComponentData::minDrawDistance>("minDrawDistance")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.f))
            .Member<&InstancedStaticMeshComponentData::maxDrawDistance>("maxDrawDistance")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.f));
        context->Register<LodGroupComponentData>("LodGroupComponentData")
            .Member<&LodGroupComponentData::lodGroup>("lodGroup")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<aurora::LodGroup>::ASSET_TYPE))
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
            .Member<&DirectLightData::castShadow>("castShadow")
            .Member<&DirectLightData::shadowDistance>("shadowDistance")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(600.f))
            .Member<&DirectLightData::shadowCascadeCount>("shadowCascadeCount")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(uint32_t{4}))
            .Member<&DirectLightData::shadowResolution>("shadowResolution")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(uint32_t{2048}))
            .Member<&DirectLightData::shadowSplitLambda>("shadowSplitLambda")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.75f))
            .Member<&DirectLightData::shadowTransitionFraction>("shadowTransitionFraction")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.10f))
            .Member<&DirectLightData::shadowFadeFraction>("shadowFadeFraction")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.15f))
            .Member<&DirectLightData::shadowDepthBias>("shadowDepthBias")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(0.5f))
            .Member<&DirectLightData::shadowSlopeBias>("shadowSlopeBias")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(1.5f))
            .Member<&DirectLightData::shadowNormalBias>("shadowNormalBias")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(1.5f));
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

        RegisterPersistentComponent<SkeletalMeshComponentData>("SkeletalMeshComponent");
        RegisterPersistentComponent<LodGroupComponentData>("LodGroupComponent");
        RegisterPersistentComponent<PointLightData>("PointLightComponent");
        RegisterPersistentComponent<SpotLightData>("SpotLightComponent");
        RegisterPersistentComponent<EnvironmentData>(
            "EnvironmentComponent", nullptr, [](const void *value, std::string &error) {
                if (!value) {
                    error = "Environment persistent data is missing";
                    return false;
                }
                const auto &data = *static_cast<const EnvironmentData *>(value);
                if (!std::isfinite(data.intensity) || data.intensity < 0.f || data.intensity > 64.f) {
                    error = "Environment intensity must be finite and between 0 and 64";
                    return false;
                }
                const SceneViewSettings viewSettings{.hdr                          = data.hdr ? 1u : 0u,
                                                     .exposure                     = data.exposure,
                                                     .environmentIntensity         = data.enabled ? data.intensity : 0.f,
                                                     .exposureMode                 = data.exposureMode,
                                                     .lensTransmittance            = data.lensTransmittance,
                                                     .toneMap                      = data.toneMap,
                                                     .atmosphereMultipleScattering = data.atmosphereMultipleScattering ? 1u : 0u,
                                                     .cloudMultipleScattering      = data.cloudMultipleScattering ? 1u : 0u,
                                                     .groundAlbedo                 = data.groundAlbedo,
                                                     .environmentEnabled           = data.enabled ? 1u : 0u,
                                                     .gi                           = data.gi,
                                                     .tsaa                         = data.tsaa,
                                                     .bloom                        = data.bloom};
                if (const auto issue = ValidateSceneExposure(viewSettings)) {
                    error = issue->message;
                    return false;
                }
                if (const auto issue = ValidateSceneGi(data.gi)) {
                    error = issue->message;
                    return false;
                }
                return true;
            });

        RegisterPersistentComponent<StaticMeshComponentData>("StaticMeshComponent",
                                                             [](const void *value, std::vector<ComponentAssetReference> &out, std::string &error) {
                                                                 if (!value) {
                                                                     error = "Static Mesh persistent data is missing";
                                                                     return false;
                                                                 }
                                                                 const auto &data = *static_cast<const StaticMeshComponentData *>(value);
                                                                 if (data.mesh) {
                                                                     out.push_back({data.mesh, std::string(AssetTraits<Mesh>::ASSET_TYPE)});
                                                                 }
                                                                 if (data.material) {
                                                                     out.push_back({data.material, std::string(AssetTraits<Material>::ASSET_TYPE)});
                                                                 }
                                                                 return true;
                                                             });
        RegisterPersistentComponent<InstancedStaticMeshComponentData>(
            "InstancedStaticMeshComponent", [](const void *value, std::vector<ComponentAssetReference> &out, std::string &error) {
                if (!value) {
                    error = "Instanced Static Mesh persistent data is missing";
                    return false;
                }
                const auto &data = *static_cast<const InstancedStaticMeshComponentData *>(value);
                if (data.mesh) {
                    out.push_back({data.mesh, std::string(AssetTraits<Mesh>::ASSET_TYPE)});
                }
                if (data.material) {
                    out.push_back({data.material, std::string(AssetTraits<Material>::ASSET_TYPE)});
                }
                return true;
            });
        RegisterPersistentComponent<CameraComponentData>(
            "CameraComponent", [](const void *value, std::vector<ComponentAssetReference> &, std::string &error) {
                if (!value) {
                    error = "Camera persistent data is missing";
                    return false;
                }
                const auto &data = *static_cast<const CameraComponentData *>(value);
                if (!std::isfinite(data.fov) || data.fov <= 0 || data.fov >= 3.14159265358979323846F || !std::isfinite(data.nearZ) ||
                    !std::isfinite(data.farZ) || data.nearZ <= 0 || data.farZ <= data.nearZ) {
                    error = "Camera persistent projection is invalid";
                    return false;
                }
                return true;
            });
        RegisterPersistentComponent<DirectLightData>(
            "DirectLightComponent", [](const void *value, std::vector<ComponentAssetReference> &, std::string &error) {
                if (!value) {
                    error = "Direct Light persistent data is missing";
                    return false;
                }
                const auto &data = *static_cast<const DirectLightData *>(value);
                if (!std::isfinite(data.intensity) || data.intensity < 0 || !std::isfinite(data.color.x) || !std::isfinite(data.color.y) ||
                    !std::isfinite(data.color.z) || data.color.x < 0 || data.color.y < 0 || data.color.z < 0) {
                    error = "Direct Light persistent color or intensity is invalid";
                    return false;
                }
                if (!std::isfinite(data.shadowDistance) || data.shadowDistance <= 0.f || !std::isfinite(data.shadowSplitLambda) ||
                    data.shadowSplitLambda < 0.f || data.shadowSplitLambda > 1.f || !std::isfinite(data.shadowTransitionFraction) ||
                    data.shadowTransitionFraction < 0.f || data.shadowTransitionFraction > 0.5f || !std::isfinite(data.shadowFadeFraction) ||
                    data.shadowFadeFraction < 0.f || data.shadowFadeFraction > 0.5f || !std::isfinite(data.shadowDepthBias) ||
                    data.shadowDepthBias < 0.f || !std::isfinite(data.shadowSlopeBias) || data.shadowSlopeBias < 0.f ||
                    !std::isfinite(data.shadowNormalBias) || data.shadowNormalBias < 0.f || data.shadowCascadeCount == 0 ||
                    data.shadowCascadeCount > 4 || data.shadowResolution < 128 || data.shadowResolution > 4096) {
                    error = "Direct Light shadow parameters are out of valid range";
                    return false;
                }
                return true;
            });
    }
} // namespace sky::aurora

namespace sky {
    ProductStatus
    AssetTraits<aurora::Texture>::ValidateTransientMetadata(const DataType &data, uint64_t bulkSize, std::vector<AssetProductReference> &references)
    {
        using namespace aurora;
        if (data.version != ImageAssetData::CURRENT_VERSION || uint32_t(data.format) <= uint32_t(PixelFormat::UNDEFINED) ||
            uint32_t(data.format) >= uint32_t(PixelFormat::MAX) || uint32_t(data.type) >= uint32_t(ImageAssetType::END) || !data.width ||
            data.width > 65536 || !data.height || data.height > 65536 || !data.depth || data.depth > 65536 || !data.arrayLayers ||
            data.arrayLayers > 65536 || !data.mipLevels || data.mipLevels > std::bit_width(std::max({data.width, data.height, data.depth})) ||
            !data.rawData.empty() || !bulkSize || bulkSize > 512ULL * 1024 * 1024 || data.dataSize != bulkSize || data.slices.size() > 65536)
            return {ProductError::InvalidData, "Texture metadata or bulk size is invalid"};
        const auto &format = GetImageFormatInfo(data.format);
        if (format.hasDepth || format.hasStencil || !format.blockSize || !format.blockWidth || !format.blockHeight)
            return {ProductError::Unsupported, "Native texture assets require a supported color format"};
        switch (data.type) {
        case ImageAssetType::TEXTURE_2D:
            if (data.depth != 1 || data.arrayLayers != 1)
                return {ProductError::InvalidData, "2D texture dimensions are inconsistent"};
            break;
        case ImageAssetType::TEXTURE_2D_ARRAY:
            if (data.depth != 1)
                return {ProductError::InvalidData, "Array texture depth must be one"};
            break;
        case ImageAssetType::TEXTURE_CUBE:
            if (data.depth != 1 || data.arrayLayers != 6 || data.width != data.height)
                return {ProductError::InvalidData, "Cube texture requires six square faces"};
            break;
        case ImageAssetType::TEXTURE_3D:
            if (data.arrayLayers != 1)
                return {ProductError::InvalidData, "Volume texture cannot have array layers"};
            break;
        default: return {ProductError::Unsupported, "Unsupported native texture dimension"};
        }
        const uint64_t count = uint64_t(data.mipLevels) * data.arrayLayers;
        if (count > 65536)
            return {ProductError::InvalidData, "Texture subresource count exceeds its limit"};
        if (data.slices.empty()) {
            if (count != 1 || bulkSize != GetImageSlicePitch(data.format, data.width, data.height) * data.depth)
                return {ProductError::InvalidData, "Texture without slices requires one complete subresource"};
        } else {
            if (data.slices.size() != count)
                return {ProductError::InvalidData, "Texture slice table must cover every subresource"};
            std::vector<bool> used(static_cast<size_t>(count), false);
            uint64_t          end = 0;
            for (const auto &slice : data.slices) {
                if (slice.mipLevel >= data.mipLevels || slice.layer >= data.arrayLayers || slice.depth || slice.offset != end || !slice.size ||
                    slice.size > bulkSize - end)
                    return {ProductError::InvalidData, "Texture slice ranges or coordinates are invalid"};
                const auto index = size_t(slice.mipLevel) * data.arrayLayers + slice.layer;
                if (used[index])
                    return {ProductError::InvalidData, "Texture slice table duplicates a subresource"};
                used[index]       = true;
                const auto width  = std::max(1U, data.width >> slice.mipLevel);
                const auto height = std::max(1U, data.height >> slice.mipLevel);
                const auto depth  = data.type == ImageAssetType::TEXTURE_3D ? std::max(1U, data.depth >> slice.mipLevel) : 1U;
                if (slice.size != GetImageSlicePitch(data.format, width, height) * depth)
                    return {ProductError::InvalidData, "Texture slice byte count disagrees with its format and extent"};
                end += slice.size;
            }
            if (end != bulkSize)
                return {ProductError::InvalidData, "Texture slice table does not cover its bulk"};
        }
        references.clear();
        return {};
    }

    ProductStatus AssetTraits<aurora::Texture>::ValidateTransient(const DataType                     &data,
                                                                  std::span<const uint8_t>            bulk,
                                                                  std::vector<AssetProductReference> &references)
    {
        return ValidateTransientMetadata(data, bulk.size(), references);
    }
} // namespace sky
