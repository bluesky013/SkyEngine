//
// Created on 2026/12/15.
//

#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <script/ScriptComponent.h>

namespace sky::script {

    // Process-unique metadata owner for ScriptComponentData, ScriptPropertyOverride, and ScriptComponent.
    class ScriptMetadataModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            ScriptComponent::Reflect(SerializationContext::Get());
        }
    };

} // namespace sky::script

REGISTER_MODULE_TAGGED(sky::script::ScriptMetadataModule)
