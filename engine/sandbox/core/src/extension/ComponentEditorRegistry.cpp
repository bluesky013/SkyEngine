#include <editor/core/extension/ComponentEditorRegistry.h>

#include <core/logger/Logger.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>

namespace sky::editor {

    bool ComponentEditorRegistry::Register(ComponentEditorDescriptor descriptor)
    {
        if (!descriptor.componentTypeId) {
            return false;
        }
        return descriptors.emplace(descriptor.componentTypeId, std::move(descriptor)).second;
    }

    bool ComponentEditorRegistry::Unregister(const Uuid &componentTypeId)
    {
        return descriptors.erase(componentTypeId) > 0;
    }

    const ComponentEditorDescriptor *ComponentEditorRegistry::Find(const Uuid &componentTypeId) const
    {
        const auto iter = descriptors.find(componentTypeId);
        return iter == descriptors.end() ? nullptr : &iter->second;
    }

    std::vector<const ComponentEditorDescriptor *> ComponentEditorRegistry::ListAll() const
    {
        std::vector<const ComponentEditorDescriptor *> result;
        result.reserve(descriptors.size());
        for (const auto &[id, desc] : descriptors) {
            result.push_back(&desc);
        }
        return result;
    }

    bool ComponentEditorRegistry::AllowsEditorAdd(const Uuid &componentTypeId) const
    {
        const auto *desc = Find(componentTypeId);
        return desc == nullptr || desc->allowEditorAdd;
    }

    bool ComponentEditorRegistry::AllowsEditorRemove(const Uuid &componentTypeId) const
    {
        const auto *desc = Find(componentTypeId);
        return desc == nullptr || desc->allowEditorRemove;
    }

    bool ComponentEditorRegistry::IsHiddenInInspector(const Uuid &componentTypeId) const
    {
        const auto *desc = Find(componentTypeId);
        return desc != nullptr && desc->hiddenInInspector;
    }

    EditorEditResult ComponentEditorRegistry::PrepareComponentAddition(Actor &actor, ComponentBase &component) const
    {
        const auto *desc = Find(component.GetTypeId());
        if (desc == nullptr || !desc->prepareAdd) {
            return {};
        }
        return desc->prepareAdd(actor, component);
    }

    EditorEditResult ComponentEditorRegistry::MakePropertyEdit(Actor &actor,
                                                               ComponentBase &component,
                                                               const PropertyDescriptor &property,
                                                               const Any &value) const
    {
        const auto *desc = Find(component.GetTypeId());
        if (desc == nullptr) {
            return {};
        }
        if (desc->makePropertyEdit) {
            auto result = desc->makePropertyEdit(actor, component, property, value);
            if (result.state != EditorEditState::Unhandled) {
                return result;
            }
        }
        if (desc->propertyProjection) {
            return desc->propertyProjection->MakePropertyEdit(actor, component, property, value);
        }
        return {};
    }

    bool ComponentEditorRegistry::ResolveComponentPropertyObject(const Actor &actor, ComponentBase &component, PropertyObject &out) const
    {
        const Uuid  typeId = component.GetTypeId();
        const auto *desc   = Find(typeId);
        if (desc != nullptr && desc->hiddenInInspector) {
            return false;
        }

        const auto *factoryInfo  = ComponentFactory::Get()->Find(typeId);
        const auto *compTypeNode = GetTypeNode(typeId);
        std::string componentName;
        if (factoryInfo != nullptr && !factoryInfo->name.empty()) {
            componentName = factoryInfo->name;
        } else if (compTypeNode != nullptr && compTypeNode->info != nullptr) {
            componentName = std::string(compTypeNode->info->name);
        }

        const std::string displayName = (desc != nullptr && !desc->displayName.empty()) ? desc->displayName : componentName;

        if (desc != nullptr && desc->propertyProjection) {
            PropertyObject projected;
            if (!desc->propertyProjection->Resolve(actor, component, projected) || projected.object == nullptr || projected.type == nullptr) {
                return false;
            }
            if (projected.category.empty()) {
                projected.category = componentName;
            }
            if (projected.displayName.empty()) {
                projected.displayName = displayName;
            }
            if (!projected.ownerTypeId) {
                projected.ownerTypeId = typeId;
            }
            out = std::move(projected);
            return true;
        }

        if (compTypeNode != nullptr && !compTypeNode->members.empty()) {
            if (void *reflected = component.GetReflectedObject(); reflected != nullptr) {
                out = PropertyObject{reflected, compTypeNode, componentName, displayName, typeId, {}};
                return true;
            }
        }

        const auto *dataType = component.GetPersistentDataType();
        void       *dataPtr  = component.GetPersistentData();
        if (dataType != nullptr && dataPtr != nullptr) {
            if (const auto *dataNode = GetTypeNode(dataType->registeredId); dataNode != nullptr && !dataNode->members.empty()) {
                out = PropertyObject{dataPtr, dataNode, componentName, displayName, typeId, {}};
                return true;
            }
        }

        return false;
    }

    UndoCommandPtr MakePersistentDataEditCommand(ComponentBase &component, const PropertyDescriptor &property, const Any &value)
    {
        const auto *dataType = component.GetPersistentDataType();
        if (!dataType || !component.GetPersistentData() || !property.GetMember() || !property.GetMember()->setterFn || !value.Data()) {
            return {};
        }
        Any before = Any::Create(dataType, component.GetPersistentData());
        Any after  = Any::Create(dataType, component.GetPersistentData());
        if (!before || !after || !property.GetMember()->setterFn(after.Data(), value.Data())) {
            return {};
        }
        std::string error;
        if (!component.ValidatePersistentData(after.Data(), error)) {
            LOG_E("ComponentEditor", "%s", error.c_str());
            return {};
        }
        class PersistentDataEditCommand final : public UndoCommand {
        public:
            PersistentDataEditCommand(ComponentBase *comp, std::string field, Any beforeVal, Any afterVal)
                : UndoCommand("Edit " + field), comp(comp), field(std::move(field)), beforeVal(std::move(beforeVal)), afterVal(std::move(afterVal))
            {
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                TryUndo();
            }
            bool TryDo() override
            {
                std::string err;
                return comp->ApplyPersistentData(afterVal.Data(), err, field);
            }
            bool TryUndo() override
            {
                std::string err;
                return comp->ApplyPersistentData(beforeVal.Data(), err, field);
            }

        private:
            ComponentBase *comp = nullptr;
            std::string    field;
            Any            beforeVal;
            Any            afterVal;
        };
        return std::make_unique<PersistentDataEditCommand>(&component, property.GetName(), std::move(before), std::move(after));
    }

} // namespace sky::editor
