//
// Created on 2026/09/21.
//

#pragma once

#include <core/util/Uuid.h>
#include <cstdint>
#include <editor/core/command/UndoCommand.h>
#include <framework/serialization/Any.h>
#include <framework/serialization/SerializationFactory.h>
#include <memory>
#include <string>
#include <vector>

namespace sky {
    struct TypeInfoRT;
    struct TypeNode;
} // namespace sky

namespace sky::editor {

    // An object instance plus its reflected type; the unit a PropertyModel inspects.
    struct PropertyObject {
        void           *object = nullptr;
        const TypeNode *type   = nullptr;
        // Optional canonical component name (e.g. "TerrainComponent") and UI section title override.
        std::string           category;
        std::string           displayName;
        Uuid                  ownerTypeId;
        std::shared_ptr<void> viewStorage;
    };

    // A single editable reflected member, independent of any view.
    //
    // A top-level descriptor exposes a member of an object. A sequence-element
    // descriptor is read-only unless backed by a form-owned container snapshot.
    // Forms commit that snapshot through the top-level member's setter.
    class PropertyDescriptor {
    public:
        PropertyDescriptor() = default;
        PropertyDescriptor(void                            *object,
                           const serialize::TypeMemberNode *member,
                           std::string                      name,
                           std::string                      category,
                           Uuid                             ownerTypeId     = {},
                           Uuid                             componentTypeId = {});

        const std::string &GetName() const { return name; }
        const std::string &GetDisplayName() const { return displayName; }
        const std::string &GetCategory() const { return category; }
        const TypeInfoRT *GetType() const { return type; }
        const Uuid &GetOwnerTypeId() const { return ownerTypeId; }
        const Uuid &GetComponentTypeId() const { return componentTypeId; }
        const serialize::TypeMemberNode *GetMember() const { return member; }
        bool IsBoundTo(const void *value) const { return object == value; }

        bool IsValid() const { return object != nullptr && member != nullptr; }
        bool IsSequenceElement() const { return elementIndex >= 0; }
        bool CanEdit() const { return IsValid() && member->setterFn != nullptr &&
            (!IsSequenceElement() || (sequenceStorage && type && type->copy && type->destructor)); }

        Any GetValue() const;
        bool SetValue(const Any &value) const;

        bool IsSequence() const;
        uint32_t GetSequenceCount() const;
        const TypeNode *GetElementType() const;
        void BuildSequenceChildren(std::vector<PropertyDescriptor> &out, Any *storage = nullptr) const;

        bool IsStruct() const;
        const TypeNode *GetStructType() const;

        // Creates an undoable edit command for this property.
        UndoCommandPtr MakeEditCommand(Any value) const;
        // Creates an undoable command that appends an element to a sequence member.
        UndoCommandPtr MakeAddSequenceElementCommand() const;
        // Creates an undoable command that removes a sequence element by index.
        UndoCommandPtr MakeRemoveSequenceElementCommand(uint32_t index) const;

    private:
        PropertyDescriptor(void *object, const serialize::TypeMemberNode *member, int32_t elementIndex,
                           std::string name, std::string category);

        Any GetRawValue() const;
        void *GetSequenceElementPtr(Any &container, uint32_t index) const;

        void *object = nullptr;
        const serialize::TypeMemberNode *member = nullptr;
        const TypeInfoRT *type = nullptr;
        int32_t elementIndex = -1;
        Any *sequenceStorage = nullptr;
        std::string name;
        std::string displayName;
        std::string category;
        Uuid ownerTypeId;
        Uuid componentTypeId;
    };

} // namespace sky::editor
