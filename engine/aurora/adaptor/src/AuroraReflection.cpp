//
// Runtime component registration; persistent schemas are owned by Aurora.Metadata
// and editor UI metadata is registered by Aurora.Render.Editor.
//

#include <aurora/adaptor/AuroraReflection.h>

#include <aurora/adaptor/components/CameraComponent.h>
#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/components/InstancedStaticMeshComponent.h>
#include <aurora/adaptor/components/LodGroupComponent.h>
#include <aurora/adaptor/components/PointLightComponent.h>
#include <aurora/adaptor/components/SkeletalMeshComponent.h>
#include <aurora/adaptor/components/SpotLightComponent.h>
#include <aurora/adaptor/components/StaticMeshComponent.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

#include <string>

namespace sky {
    void aurora::EnvironmentComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::EnvironmentComponent>("EnvironmentComponent");
    }

    void aurora::SkeletalMeshComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::SkeletalMeshComponent>("SkeletalMeshComponent");
    }

    void aurora::StaticMeshComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::StaticMeshComponent>("StaticMeshComponent");
    }

    void aurora::InstancedStaticMeshComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::InstancedStaticMeshComponent>("InstancedStaticMeshComponent");
    }

    void aurora::LodGroupComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::LodGroupComponent>("LodGroupComponent");
    }

    void aurora::CameraComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::CameraComponent>("CameraComponent");
    }

    void aurora::DirectLightComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::DirectLightComponent>("DirectLightComponent");
    }

    void aurora::PointLightComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::PointLightComponent>("PointLightComponent");
    }

    void aurora::SpotLightComponent::Reflect(SerializationContext *context)
    {
        context->Register<aurora::SpotLightComponent>("SpotLightComponent");
    }

    namespace aurora {

        static void RegisterComponents()
        {
            auto             *factory = ComponentFactory::Get();
            const std::string group   = "Aurora";
            factory->RegisterComponent<sky::aurora::StaticMeshComponent>(group);
            factory->RegisterComponent<sky::aurora::InstancedStaticMeshComponent>(group);
            factory->RegisterComponent<sky::aurora::SkeletalMeshComponent>(group);
            factory->RegisterComponent<sky::aurora::LodGroupComponent>(group);
            factory->RegisterComponent<sky::aurora::DirectLightComponent>(group);
            factory->RegisterComponent<sky::aurora::EnvironmentComponent>(group);
            factory->RegisterComponent<sky::aurora::PointLightComponent>(group);
            factory->RegisterComponent<sky::aurora::SpotLightComponent>(group);
            factory->RegisterComponent<sky::aurora::CameraComponent>(group);
        }

        void RegisterAuroraRuntimeTypes(sky::SerializationContext *context)
        {
            sky::aurora::StaticMeshComponent::Reflect(context);
            sky::aurora::InstancedStaticMeshComponent::Reflect(context);
            sky::aurora::SkeletalMeshComponent::Reflect(context);
            sky::aurora::LodGroupComponent::Reflect(context);
            sky::aurora::DirectLightComponent::Reflect(context);
            sky::aurora::EnvironmentComponent::Reflect(context);
            sky::aurora::PointLightComponent::Reflect(context);
            sky::aurora::SpotLightComponent::Reflect(context);
            sky::aurora::CameraComponent::Reflect(context);
            RegisterComponents();
        }

    } // namespace aurora
} // namespace sky
