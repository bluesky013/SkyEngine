#pragma once

#include <core/environment/Singleton.h>
#include <core/type/TypeInfo.h>
#include <core/util/Uuid.h>
#include <editor/core/property/PropertyEditor.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sky::editor {

    // Editor-only UI metadata overlay for a reflected member, registered by *.Editor modules
    // without polluting core/runtime data reflection.
    struct PropertyUiMeta {
        std::optional<bool>               visible;
        std::optional<bool>               readOnly;
        std::optional<bool>               multiline;
        std::optional<bool>               enumFlags;
        std::optional<std::string>        label;
        std::optional<std::string>        tooltip;
        std::optional<std::string>        category;
        std::optional<std::string>        editorHint;
        std::optional<std::string>        assetType;
        std::optional<std::string>        colorSpace;
        std::optional<int32_t>            order;
        std::optional<double>             rangeMin;
        std::optional<double>             rangeMax;
        std::optional<double>             rangeStep;
        std::optional<PropertyEditorKind> kindOverride;
    };

    void ApplyPropertyUiMeta(PropertyAttributes &attrs, const PropertyUiMeta &overlay);

    class PropertyUiMetaRegistry : public Singleton<PropertyUiMetaRegistry> {
        friend class Singleton<PropertyUiMetaRegistry>;

    public:
        class TypeBuilder {
        public:
            TypeBuilder(PropertyUiMetaRegistry &inRegistry, Uuid inTypeId) : registry(inRegistry), typeId(inTypeId)
            {
            }

            TypeBuilder &Member(std::string memberName, PropertyUiMeta meta)
            {
                registry.Register(typeId, std::move(memberName), std::move(meta));
                return *this;
            }

        private:
            PropertyUiMetaRegistry &registry;
            Uuid                    typeId;
        };

        void Register(const Uuid &typeId, std::string memberName, PropertyUiMeta meta);
        bool Unregister(const Uuid &typeId, std::string_view memberName);
        void UnregisterType(const Uuid &typeId);

        const PropertyUiMeta *Find(const Uuid &typeId, std::string_view memberName) const;

        TypeBuilder ForType(const Uuid &typeId)
        {
            return TypeBuilder(*this, typeId);
        }

        template <typename T>
        TypeBuilder ForType()
        {
            return TypeBuilder(*this, TypeInfo<T>::RegisteredId());
        }

    private:
        PropertyUiMetaRegistry()           = default;
        ~PropertyUiMetaRegistry() override = default;

        std::unordered_map<Uuid, std::unordered_map<std::string, PropertyUiMeta>> entries;
    };

} // namespace sky::editor
