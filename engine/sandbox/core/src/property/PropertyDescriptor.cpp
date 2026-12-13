//
// Created on 2026/09/21.
//

#include <core/type/TypeInfo.h>
#include <editor/core/command/PropertyEditCommand.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/serialization/SerializationContext.h>
#include <utility>

namespace sky::editor {

    PropertyDescriptor::PropertyDescriptor(void                            *object,
                                           const serialize::TypeMemberNode *member,
                                           std::string                      name,
                                           std::string                      category,
                                           Uuid                             ownerTypeId,
                                           Uuid                             componentTypeId)
        : object(object)
        , member(member)
        , type(member != nullptr ? member->info : nullptr)
        , elementIndex(-1)
        , name(std::move(name))
        , displayName(this->name)
        , category(std::move(category))
        , ownerTypeId(ownerTypeId)
        , componentTypeId(componentTypeId)
    {
        displayName = this->name;
    }

    PropertyDescriptor::PropertyDescriptor(
        void *object, const serialize::TypeMemberNode *member, int32_t elementIndex, std::string name, std::string category)
        : object(object)
        , member(member)
        , type(member != nullptr ? member->info : nullptr)
        , elementIndex(elementIndex)
        , name(std::move(name))
        , displayName(this->name)
        , category(std::move(category))
    {
        displayName = this->name;
        // The member describes the container; editors need the selected
        // element's value type when choosing its read-only row control.
        const TypeNode *elementType = GetElementType();
        type                        = elementType != nullptr ? elementType->info : nullptr;
    }

    Any PropertyDescriptor::GetRawValue() const
    {
        if (!IsValid()) {
            return {};
        }
        if (member->getterFn != nullptr) {
            return member->getterFn(object);
        }
        if (member->getterConstFn != nullptr) {
            return member->getterConstFn(object);
        }
        return {};
    }

    void *PropertyDescriptor::GetSequenceElementPtr(Any &container, uint32_t index) const
    {
        if (member == nullptr || member->info == nullptr || member->info->containerInfo == nullptr) {
            return nullptr;
        }
        auto *seq = member->info->containerInfo->sequenceView;
        if (seq == nullptr || index >= seq->Count(container.Data())) {
            return nullptr;
        }
        return seq->GetByIndex(container.Data(), index);
    }

    Any PropertyDescriptor::GetValue() const
    {
        if (!IsValid()) {
            return {};
        }

        if (IsSequenceElement()) {
            Any             container   = sequenceStorage ? Any{} : GetRawValue();
            void           *elementPtr  = GetSequenceElementPtr(sequenceStorage ? *sequenceStorage : container, static_cast<uint32_t>(elementIndex));
            const TypeNode *elementType = GetElementType();
            if (elementPtr == nullptr || elementType == nullptr || elementType->info == nullptr) {
                return {};
            }
            return Any::Create(elementType->info, elementPtr);
        }

        return GetRawValue();
    }

    bool PropertyDescriptor::SetValue(const Any &value) const
    {
        if (!CanEdit()) {
            return false;
        }
        if (IsSequenceElement()) {
            auto *element = GetSequenceElementPtr(*sequenceStorage, static_cast<uint32_t>(elementIndex));
            if (!element || !value.Info() || !detail::SameTypeInfo(value.Info(), type)) {
                return false;
            }
            if (type->copyAssign != nullptr) {
                type->copyAssign(value.Data(), element);
            } else if (type->copy != nullptr) {
                if (type->destructor != nullptr) {
                    type->destructor(element);
                }
                type->copy(value.Data(), element);
            } else {
                return false;
            }
            return true;
        }
        if (!value || !detail::SameTypeInfo(value.Info(), member->info)) {
            return false;
        }
        if (!member->setterFn(object, value.Data())) {
            return false;
        }
        if (member->valueChangedFn != nullptr) {
            member->valueChangedFn(object);
        }
        return true;
    }

    bool PropertyDescriptor::IsSequence() const
    {
        if (IsSequenceElement() || member == nullptr || member->info == nullptr || member->info->containerInfo == nullptr) {
            return false;
        }
        return member->info->containerInfo->sequenceView != nullptr;
    }

    uint32_t PropertyDescriptor::GetSequenceCount() const
    {
        if (IsSequenceElement() || !IsSequence()) {
            return 0;
        }
        if (member->addressFn != nullptr) {
            return static_cast<uint32_t>(member->info->containerInfo->sequenceView->Count(member->addressFn(object)));
        }
        Any container = GetRawValue();
        return static_cast<uint32_t>(member->info->containerInfo->sequenceView->Count(container.Data()));
    }

    const TypeNode *PropertyDescriptor::GetElementType() const
    {
        if (member == nullptr || member->info == nullptr || member->info->containerInfo == nullptr) {
            return nullptr;
        }
        return GetTypeNode(member->info->containerInfo->GetValueTypeId());
    }

    void PropertyDescriptor::BuildSequenceChildren(std::vector<PropertyDescriptor> &out, Any *storage) const
    {
        if (IsSequenceElement() || !IsSequence()) {
            return;
        }

        const uint32_t count = GetSequenceCount();
        out.reserve(out.size() + count);
        for (uint32_t i = 0; i < count; ++i) {
            out.emplace_back(PropertyDescriptor(object, member, static_cast<int32_t>(i), name + "[" + std::to_string(i) + "]", category));
            out.back().sequenceStorage = storage;
        }
    }

    const TypeNode *PropertyDescriptor::GetStructType() const
    {
        if (member == nullptr || member->info == nullptr) {
            return nullptr;
        }
        const TypeNode *node = IsSequenceElement() ? GetElementType() : GetTypeNode(member->info);
        if (node == nullptr || node->members.empty()) {
            return nullptr;
        }
        return node;
    }

    bool PropertyDescriptor::IsStruct() const
    {
        return GetStructType() != nullptr;
    }

    UndoCommandPtr PropertyDescriptor::MakeEditCommand(Any value) const
    {
        if (!CanEdit() || IsSequenceElement()) {
            return nullptr;
        }
        return std::make_unique<PropertyEditCommand>(object, member, std::move(value), name);
    }

    UndoCommandPtr PropertyDescriptor::MakeAddSequenceElementCommand() const
    {
        if (!CanEdit() || !IsSequence()) {
            return nullptr;
        }
        Any   container = GetRawValue();
        auto *seq       = member->info->containerInfo->sequenceView;
        if (seq == nullptr) {
            return nullptr;
        }
        seq->Emplace(container.Data());
        return std::make_unique<PropertyEditCommand>(object, member, std::move(container), name + " add");
    }

    UndoCommandPtr PropertyDescriptor::MakeRemoveSequenceElementCommand(uint32_t index) const
    {
        if (!CanEdit() || !IsSequence() || index >= GetSequenceCount()) {
            return nullptr;
        }
        Any   container = GetRawValue();
        auto *seq       = member->info->containerInfo->sequenceView;
        if (seq == nullptr) {
            return nullptr;
        }
        seq->EraseByIndex(container.Data(), index);
        return std::make_unique<PropertyEditCommand>(object, member, std::move(container), name + " remove");
    }

} // namespace sky::editor
