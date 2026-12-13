#include <content/assets/ContentReflection.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::content {
    class ContentMetadata final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterContentAssets(SerializationContext::Get());
        }
    };
} // namespace sky::content

REGISTER_MODULE_TAGGED(sky::content::ContentMetadata)
