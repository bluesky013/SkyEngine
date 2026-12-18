//
// Created on 2026/12/15.
//

#include <network/world/NetIdentityComponent.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

namespace sky::net {

    void NetIdentityComponent::Reflect(SerializationContext *context)
    {
        if (context == nullptr) {
            return;
        }
        context->Register<NetIdentityData>("NetIdentityData")
            .Member<&NetIdentityData::ownerSession>("ownerSession")
            SET_REPLICATED()
            .Member<&NetIdentityData::archetypeTag>("archetypeTag")
            SET_REPLICATED()
            // netRole is peer-local (Authority vs AutonomousProxy/SimulatedProxy) and never replicated verbatim.
            .Member<&NetIdentityData::netRole>("netRole");

        context->Register<NetIdentityComponent>("NetIdentityComponent");

        const bool persistent = ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<NetIdentityComponent>::RegisteredId(), TypeInfoObj<NetIdentityData>::Get()->RtInfo());
        SKY_ASSERT(persistent);
        (void)persistent;

        ComponentFactory::Get()->RegisterComponent<NetIdentityComponent>(*context, "Network");
    }

} // namespace sky::net
