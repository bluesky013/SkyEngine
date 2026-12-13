//
// Created by blues on 2025/2/21.
//

#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

#include <cmath>

namespace sky {

    void SimpleRotateComponent::Reflect(SerializationContext *context)
    {
        context->Register<SimpleRotateData>("SimpleRotateData")
            .Member<&SimpleRotateData::speed>("Speed")
            .Property(static_cast<uint32_t>(CommonPropertyKey::REPLICATED), Any(true));

        context->Register<SimpleRotateComponent>("SimpleRotateComponent");

        const bool persistent = ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<SimpleRotateComponent>::RegisteredId(), TypeInfoObj<SimpleRotateData>::Get()->RtInfo(),
            [](const void *value, std::vector<ComponentAssetReference> &, std::string &error) {
                if (!value || !std::isfinite(static_cast<const SimpleRotateData *>(value)->speed)) {
                    error = "SimpleRotate speed must be finite";
                    return false;
                }
                return true;
            });
        SKY_ASSERT(persistent);

        ComponentFactory::Get()->RegisterComponent<SimpleRotateComponent>(*context, "Base");
    }

    void SimpleRotateComponent::Tick(float time)
    {
        if (actor == nullptr || (actor->GetWorld() != nullptr && !actor->GetWorld()->IsSimulating())) {
            return;
        }
        angle += time * data.speed;

        auto *trans = actor->GetComponent<TransformComponent>();
        if (trans == nullptr) {
            return;
        }

        Quaternion quad;
        quad.FromEulerYZX(Vector3{0, angle, 0.f});
        trans->SetLocalRotation(quad);
    }

} // namespace sky
