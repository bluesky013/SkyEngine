//
// Created on 2026/09/21.
//

#include <editor/core/property/PropertyModel.h>
#include <string>
#include <utility>

namespace sky::editor {

    std::vector<PropertyDescriptor> PropertyModel::BuildDescriptors(void *object, const TypeNode *type)
    {
        return BuildDescriptors(PropertyObject{object, type});
    }

    std::vector<PropertyDescriptor> PropertyModel::BuildDescriptors(const PropertyObject &object)
    {
        std::vector<PropertyDescriptor> result;
        if (object.object == nullptr || object.type == nullptr) {
            return result;
        }

        const std::string category = !object.category.empty() ? object.category
                                     : (object.type->info != nullptr ? std::string(object.type->info->name) : std::string());
        const Uuid ownerTypeId     = object.type->info != nullptr ? object.type->info->registeredId : Uuid{};
        result.reserve(object.type->members.size());
        for (const auto &[memberName, memberNode] : object.type->members) {
            result.emplace_back(object.object, &memberNode, std::string(memberName), category, ownerTypeId, object.ownerTypeId);
        }
        return result;
    }

    PropertyModel::PropertyModel(void *object, const TypeNode *type)
        : object(object), type(type), descriptors(BuildDescriptors(object, type))
    {
    }

    PropertyModel::PropertyModel(const PropertyObject &object)
        : object(object.object), type(object.type), viewStorage(object.viewStorage), descriptors(BuildDescriptors(object))
    {
    }

    bool PropertyModel::Edit(const PropertyDescriptor &descriptor, Any value, CommandService &commands) const
    {
        if (!descriptor.CanEdit()) {
            return false;
        }
        return commands.Execute(descriptor.MakeEditCommand(std::move(value)));
    }

} // namespace sky::editor
