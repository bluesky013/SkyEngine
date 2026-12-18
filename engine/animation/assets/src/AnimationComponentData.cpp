#include <animation/assets/AnimationComponentData.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/WorldSubSystemRegistry.h>

namespace sky::animation {

    bool ValidateAnimationWorldConfig(const AnimationWorldConfig &value, std::string &error)
    {
        if (value.serialThreshold > 4096u) {
            error = "Animation serialThreshold must be <= 4096";
            return false;
        }
        if (value.itemsPerChunk == 0u || value.itemsPerChunk > 1024u) {
            error = "Animation itemsPerChunk must be between 1 and 1024";
            return false;
        }
        error.clear();
        return true;
    }

    void RegisterAnimationComponentData(SerializationContext *context)
    {
        context->Register<AnimationMode>("AnimationMode")
            .Enum(AnimationMode::Clip, "Clip")
            .Enum(AnimationMode::Graph, "Graph")
            .Enum(AnimationMode::ReferencePose, "ReferencePose");
        context->Register<AnimationRootPolicy>("AnimationRootPolicy")
            .Enum(AnimationRootPolicy::KeepInPose, "KeepInPose")
            .Enum(AnimationRootPolicy::LockToReference, "LockToReference")
            .Enum(AnimationRootPolicy::ExtractDelta, "ExtractDelta");
        context->Register<AnimLodTier>("AnimLodTier")
            .Enum(AnimLodTier::Full, "Full")
            .Enum(AnimLodTier::ReducedRate, "ReducedRate")
            .Enum(AnimLodTier::ClockOnly, "ClockOnly");
        context->Register<AnimationParamOverrideKind>("AnimationParamOverrideKind")
            .Enum(AnimationParamOverrideKind::Bool, "Bool")
            .Enum(AnimationParamOverrideKind::Int, "Int")
            .Enum(AnimationParamOverrideKind::Float, "Float")
            .Enum(AnimationParamOverrideKind::Vec3, "Vec3");
        context->Register<AnimationParameterOverride>("AnimationParameterOverride")
            .Member<&AnimationParameterOverride::parameter>("parameter")
            .Member<&AnimationParameterOverride::kind>("kind")
            .Member<&AnimationParameterOverride::booleanValue>("booleanValue")
            .Member<&AnimationParameterOverride::intValue>("intValue")
            .Member<&AnimationParameterOverride::floatValue>("floatValue")
            .Member<&AnimationParameterOverride::vec3Value>("vec3Value");

        context->Register<AnimationComponentData>("AnimationComponentData")
            .Member<&AnimationComponentData::parameters>("parameters")
            .Member<&AnimationComponentData::mode>("mode")
            .Member<&AnimationComponentData::skeleton>("skeleton")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("AuroraSkeleton")))
            .Member<&AnimationComponentData::clip>("clip")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("AnimationClip")))
            .Member<&AnimationComponentData::graph>("graph")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("AnimationGraph")))
            .Member<&AnimationComponentData::autoplay>("autoplay")
            .Member<&AnimationComponentData::loop>("loop")
            .Member<&AnimationComponentData::playRate>("playRate")
            .Member<&AnimationComponentData::rootPolicy>("rootPolicy")
            .Member<&AnimationComponentData::lodTier>("lodTier");

        context->Register<SocketScaleRule>("SocketScaleRule")
            .Enum(SocketScaleRule::InheritBone, "InheritBone")
            .Enum(SocketScaleRule::IgnoreBoneScale, "IgnoreBoneScale")
            .Enum(SocketScaleRule::UnitScale, "UnitScale");
        context->Register<AttachmentTargetKind>("AttachmentTargetKind")
            .Enum(AttachmentTargetKind::Socket, "Socket")
            .Enum(AttachmentTargetKind::Bone, "Bone");
        context->Register<AttachmentMissingPolicy>("AttachmentMissingPolicy")
            .Enum(AttachmentMissingPolicy::KeepLocal, "KeepLocal")
            .Enum(AttachmentMissingPolicy::SnapToTargetRoot, "SnapToTargetRoot")
            .Enum(AttachmentMissingPolicy::HideAndWarn, "HideAndWarn");

        context->Register<SocketAttachmentComponentData>("SocketAttachmentComponentData")
            .Member<&SocketAttachmentComponentData::targetActor>("targetActor")
            .Member<&SocketAttachmentComponentData::targetKind>("targetKind")
            .Member<&SocketAttachmentComponentData::targetName>("targetName")
            .Member<&SocketAttachmentComponentData::localOffset>("localOffset")
            .Member<&SocketAttachmentComponentData::scaleRule>("scaleRule")
            .Member<&SocketAttachmentComponentData::missingPolicy>("missingPolicy")
            .Member<&SocketAttachmentComponentData::enabled>("enabled");

        context->Register<AnimationWorldConfig>("AnimationWorldConfig")
            .Member<&AnimationWorldConfig::parallelEval>("parallelEval")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Parallel Evaluation")))
            .Member<&AnimationWorldConfig::serialThreshold>("serialThreshold")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Serial Threshold")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(uint32_t{0u}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(uint32_t{4096u}))
            .Member<&AnimationWorldConfig::itemsPerChunk>("itemsPerChunk")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Items Per Chunk")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(uint32_t{1u}))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(uint32_t{1024u}))
            .VerifyAllMembersRegistered();

        const bool animReg = ComponentFactory::Get()->RegisterPersistentDataType<AnimationComponentData>(kAnimationComponentName);
        SKY_ASSERT(animReg);
        const bool sockReg =
            ComponentFactory::Get()->RegisterPersistentDataType<SocketAttachmentComponentData>(kSocketAttachmentComponentName);
        SKY_ASSERT(sockReg);

        WorldSubSystemRegistration schema;
        schema.configType        = TypeInfoObj<AnimationWorldConfig>::Get()->RtInfo();
        schema.makeDefaultConfig = [] { return Any(std::in_place_type<AnimationWorldConfig>); };
        schema.validate          = [](const Any &config, std::string &error) {
            const auto *value = config.GetAsConst<AnimationWorldConfig>();
            if (!value) {
                error = "Animation World config requires AnimationWorldConfig";
                return false;
            }
            return ValidateAnimationWorldConfig(*value, error);
        };
        schema.collectAssetReferences = [](const Any &config, std::vector<AssetProductReference> &out, std::string &error) {
            const auto *value = config.GetAsConst<AnimationWorldConfig>();
            if (!value) {
                error = "Animation World config requires AnimationWorldConfig";
                return false;
            }
            if (!ValidateAnimationWorldConfig(*value, error)) {
                return false;
            }
            out.clear();
            return true;
        };
        const bool subsystem = WorldSubSystemRegistry::Get().RegisterPersistentSchema(Name("Animation"), std::move(schema));
        SKY_ASSERT(subsystem);
    }

} // namespace sky::animation
