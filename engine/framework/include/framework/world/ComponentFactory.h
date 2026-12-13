//
// Created by blues on 2024/4/19.
//

#pragma once

#include <core/environment/Singleton.h>
#include <core/name/Name.h>
#include <core/util/Uuid.h>
#include <framework/world/Component.h>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace sky {
    class ComponentFactory : public Singleton<ComponentFactory> {
    public:
        ComponentFactory()           = default;
        ~ComponentFactory() override = default;

        // Receives an object of the registered persistence type, without constructing a runtime component.
        using PersistentDataValidator      = bool (*)(const void *, std::string &);
        using PersistentReferenceCollector = bool (*)(const void *, std::vector<ComponentAssetReference> &, std::string &);

        struct ComponentInfo {
            Uuid        typeId;
            std::string name;
            std::unique_ptr<ComponentBase> (*create)() = nullptr;
            const TypeInfoRT *(*queryDataType)()       = nullptr;
            std::vector<Name>       requiredSubSystems;
            PersistentDataValidator validateData = nullptr;
        };

        template <typename T>
        void RegisterComponent(const std::string &group, std::vector<Name> requiredSubSystems = {}, PersistentDataValidator validateData = nullptr)
        {
            RegisterComponent<T>(*SerializationContext::Get(), group, std::move(requiredSubSystems), validateData);
        }

        // Core metadata bootstrap uses its constructing context without reentering the singleton.
        template <typename T>
        void RegisterComponent(SerializationContext   &context,
                               const std::string      &group,
                               std::vector<Name>       requiredSubSystems = {},
                               PersistentDataValidator validateData       = nullptr)
        {
            static_assert(std::is_base_of_v<ComponentBase, T>);

            const auto *info = TypeInfoObj<T>::Get()->RtInfo();
            SKY_ASSERT(Find(info->registeredId) == nullptr)
            if constexpr (requires { typename T::PersistentDataType; }) {
                const auto schema = persistentSchemas.find(info->registeredId);
                SKY_ASSERT(schema == persistentSchemas.end() || schema->second.type == TypeInfoObj<typename T::PersistentDataType>::Get()->RtInfo())
            }
            componentTypes[group].push_back({
                info->registeredId,
                std::string(info->name),
                []() -> std::unique_ptr<ComponentBase> {
                    if constexpr (std::is_default_constructible_v<T>) {
                        return std::make_unique<T>();
                    }
                    return {};
                },
                []() -> const TypeInfoRT * {
                    if constexpr (requires { typename T::PersistentDataType; }) {
                        return TypeInfoObj<typename T::PersistentDataType>::Get()->RtInfo();
                    }
                    return nullptr;
                },
                std::move(requiredSubSystems),
                validateData,
            });
        }

        const ComponentInfo *Find(const Uuid &id) const
        {
            for (const auto &[group, types] : componentTypes) {
                for (const auto &type : types) {
                    if (type.typeId == id) {
                        return &type;
                    }
                }
            }
            return nullptr;
        }

        std::unique_ptr<ComponentBase> Create(const Uuid &id) const
        {
            const auto *info = Find(id);
            return info && info->create ? info->create() : nullptr;
        }

        const TypeInfoRT *GetPersistentDataType(const Uuid &id) const
        {
            const auto schema = persistentSchemas.find(id);
            if (schema != persistentSchemas.end())
                return schema->second.type;
            const auto *info = Find(id);
            return info && info->queryDataType ? info->queryDataType() : nullptr;
        }

        PersistentReferenceCollector GetPersistentAssetReferences(const Uuid &component) const
        {
            const auto found = persistentSchemas.find(component);
            return found == persistentSchemas.end() ? nullptr : found->second.collect;
        }

        // Metadata owners publish persistence without loading runtime component factories into cook tools.
        bool RegisterPersistentDataType(const Uuid &component, const TypeInfoRT *data, PersistentDataValidator validateData = nullptr)
        {
            return RegisterPersistentSchema(component, data, validateData, nullptr);
        }

        // A missing collector explicitly leaves transient admission unsupported; schema and collector have one registration owner.
        bool RegisterPersistentDataType(const Uuid                  &component,
                                        const TypeInfoRT            *data,
                                        PersistentReferenceCollector collect,
                                        PersistentDataValidator      validateData = nullptr)
        {
            return RegisterPersistentSchema(component, data, validateData, collect);
        }

        PersistentDataValidator GetPersistentDataValidator(const Uuid &component) const
        {
            const auto schema = persistentSchemas.find(component);
            if (schema != persistentSchemas.end() && schema->second.validateData)
                return schema->second.validateData;
            const auto *runtime = Find(component);
            return runtime ? runtime->validateData : nullptr;
        }

        const std::unordered_map<std::string, std::vector<ComponentInfo>> &GetTypes() const
        {
            return componentTypes;
        }

    private:
        struct PersistentSchema {
            const TypeInfoRT            *type         = nullptr;
            PersistentDataValidator      validateData = nullptr;
            PersistentReferenceCollector collect      = nullptr;
        };

        bool RegisterPersistentSchema(const Uuid                  &component,
                                      const TypeInfoRT            *data,
                                      PersistentDataValidator      validateData,
                                      PersistentReferenceCollector collect)
        {
            if (!component || !data || !data->registeredId)
                return false;
            const auto *runtime = Find(component);
            if (runtime && runtime->queryDataType && runtime->queryDataType() != data)
                return false;
            return persistentSchemas.emplace(component, PersistentSchema{data, validateData, collect}).second;
        }
        std::unordered_map<std::string, std::vector<ComponentInfo>> componentTypes;
        std::unordered_map<Uuid, PersistentSchema>                  persistentSchemas;
    };

} // namespace sky
