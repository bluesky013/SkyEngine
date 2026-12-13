#include <animation/assets/AnimationComponentData.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/WorldSubSystemRegistry.h>

namespace sky::animation {
    void RegisterAnimationComponentData(SerializationContext *context)
    {
        context->Register<AnimationMode>("AnimationMode")
            .Enum(AnimationMode::Clip, "Clip")
            .Enum(AnimationMode::Graph, "Graph")
            .Enum(AnimationMode::ReferencePose, "ReferencePose");
        context->Register<AnimationRootPolicy>("AnimationRootPolicy")
            .Enum(AnimationRootPolicy::KeepInPose, "KeepInPose")
            .Enum(AnimationRootPolicy::LockToReference, "LockToReference");
        context->Register<AnimationParameterOverride>("AnimationParameterOverride")
            .Member<&AnimationParameterOverride::parameter>("parameter")
            .Member<&AnimationParameterOverride::isBoolean>("isBoolean")
            .Member<&AnimationParameterOverride::booleanValue>("booleanValue")
            .Member<&AnimationParameterOverride::floatValue>("floatValue");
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
            .Member<&AnimationComponentData::rootPolicy>("rootPolicy");
        const bool registered = ComponentFactory::Get()->RegisterPersistentDataType<AnimationComponentData>(kAnimationComponentName);
        SKY_ASSERT(registered);
        const bool subsystem = WorldSubSystemRegistry::Get().RegisterPersistentSchema(Name("Animation"), {});
        SKY_ASSERT(subsystem);
    }
} // namespace sky::animation
