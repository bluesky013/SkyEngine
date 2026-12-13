//
// Created on 2026/10/04.
//

#include <editor/core/property/ReflectedForm.h>

#include <algorithm>
#include <core/type/TypeInfo.h>
#include <cstring>
#include <editor/core/property/PropertyDefaults.h>
#include <utility>

namespace sky::editor {

    namespace {

        struct StagedFieldValues {
            std::weak_ptr<void>                generation;
            std::vector<std::pair<Any *, Any>> snapshots;
            bool                               committed = false;

            ~StagedFieldValues()
            {
                if (committed || generation.expired()) {
                    return;
                }
                // Preserve backing addresses: child descriptors borrow inline and heap Any storage.
                for (auto &[target, original] : snapshots) {
                    const auto *type = original.Info();
                    if (type->destructor != nullptr) {
                        type->destructor(target->Data());
                    }
                    type->copy(original.Data(), target->Data());
                }
            }
        };

        std::pair<int, bool> EffectiveOrder(const serialize::TypeMemberNode &member, const MemberAppearance *appearance)
        {
            if (appearance != nullptr && appearance->hasOrder) {
                return {appearance->order, true};
            }
            const auto attributes = ReadPropertyAttributes(member);
            return {attributes.order, attributes.hasOrder};
        }

        // Sort reflection metadata before constructing fields. Moving/sorting a
        // built field also moves an inline Any, invalidating child descriptors
        // bound to that Any's old address even if parent pointers are repaired.
        std::vector<const serialize::MemberMap::value_type *>
        OrderedMembers(const TypeNode &node, const PropertyEditorRegistry &registry, bool visibleOnly)
        {
            std::vector<const serialize::MemberMap::value_type *> members;
            members.reserve(node.members.size());
            for (const auto &entry : node.members) {
                if (!visibleOnly || ReadPropertyAttributes(entry.second).visible) {
                    members.push_back(&entry);
                }
            }
            const Uuid ownerTypeId = node.info != nullptr ? node.info->registeredId : Uuid{};
            const auto order       = [&](const auto *entry) {
                const auto *appearance = registry.GetMemberAppearance(ownerTypeId, std::string(entry->first));
                return EffectiveOrder(entry->second, appearance).first;
            };
            // Equal/default order retains reflection iteration order (currently
            // MemberMap's lexical order), not registration call order.
            std::stable_sort(members.begin(), members.end(), [&](const auto *a, const auto *b) { return order(a) < order(b); });
            return members;
        }

        bool AnyBytesEqual(const Any &a, const Any &b)
        {
            const TypeInfoRT *ia = a.Info();
            const TypeInfoRT *ib = b.Info();
            if (ia == nullptr || ib == nullptr || ia->staticInfo == nullptr || ib->staticInfo == nullptr) {
                return false;
            }
            if (a.Data() == nullptr || b.Data() == nullptr) {
                return a.Data() == b.Data();
            }
            if (ia->registeredId != ib->registeredId) {
                return false;
            }
            if (ia->registeredId == TypeInfo<std::string>::RegisteredId()) {
                const std::string *sa = a.GetAsConst<std::string>();
                const std::string *sb = b.GetAsConst<std::string>();
                return sa != nullptr && sb != nullptr && *sa == *sb;
            }
            const size_t size = ia->staticInfo->size;
            return size > 0 && std::memcmp(a.Data(), b.Data(), size) == 0;
        }

    } // namespace

    void ReflectedForm::Build(const PropertyObject &object, const PropertyEditorRegistry &inRegistry, const PropertyObject *baseline)
    {
        bindingGeneration.reset();
        roots.clear();
        registry = &inRegistry;
        defaults.clear();
        AddRoot(object, baseline, {});
        Rebuild();
    }

    void ReflectedForm::BuildGroups(std::span<const PropertyObject> objects, const PropertyEditorRegistry &inRegistry)
    {
        bindingGeneration.reset();
        roots.clear();
        roots.reserve(objects.size());
        registry = &inRegistry;
        defaults.clear();
        for (size_t i = 0; i < objects.size(); ++i) {
            AddRoot(objects[i], nullptr, "[" + std::to_string(i) + "].");
        }
        Rebuild();
    }

    void ReflectedForm::AddRoot(const PropertyObject &object, const PropertyObject *baseline, std::string prefix)
    {
        if (object.object == nullptr || object.type == nullptr) {
            return;
        }
        roots.push_back({object, prefix});

        // Capture defaults before constructing live fields, including nested inline Any values.
        PropertyObject        base;
        DefaultPropertyObject typeDefault{nullptr, nullptr};
        if (baseline != nullptr && baseline->object != nullptr && baseline->type != nullptr) {
            base = *baseline;
        } else {
            const sky::TypeInfoRT *info = (object.type != nullptr) ? object.type->info : nullptr;
            typeDefault                 = MakeDefaultObject(info);
            if (typeDefault.get() != nullptr && typeDefault.get() != object.object) {
                base = PropertyObject{typeDefault.get(), object.type};
            }
        }

        if (base.object != nullptr && base.object != object.object) {
            ReflectedForm scratch;
            scratch.roots.push_back({base, std::move(prefix)});
            scratch.registry = registry;
            scratch.Rebuild();
            defaults.merge(scratch.defaults);
        }
    }

    void ReflectedForm::Rebuild()
    {
        bindingGeneration = std::make_shared<int>(0);
        sections.clear();
        if (!IsValid() || registry == nullptr) {
            return;
        }

        sections.reserve(roots.size());
        for (const auto &binding : roots) {
            const auto &root = binding.object;
            sections.emplace_back();
            FormSection &section = sections.back();
            if (root.type->info != nullptr) {
                section.title = std::string(root.type->info->name);
            }

            const Uuid ownerTypeId = (root.type->info != nullptr) ? root.type->info->registeredId : Uuid{};
            const auto members     = OrderedMembers(*root.type, *registry, true);
            section.fields.reserve(members.size());
            for (const auto *entry : members) {
                PropertyDescriptor descriptor(root.object, &entry->second, std::string(entry->first), section.title);
                section.fields.emplace_back();
                PropertyField &field  = section.fields.back();
                const bool     denied = editPermission && !editPermission(descriptor);
                BuildField(std::move(descriptor), *registry, binding.prefix + std::string(entry->first), field, denied);
                ApplyAppearance(field, ownerTypeId, std::string(entry->first));
            }

            for (auto &field : section.fields) {
                AssignDefaults(field);
            }
        }
    }

    void ReflectedForm::BuildField(
        PropertyDescriptor descriptor, const PropertyEditorRegistry &inRegistry, const std::string &path, PropertyField &out, bool readOnly)
    {
        out.descriptor       = std::move(descriptor);
        out.control          = inRegistry.Resolve(out.descriptor);
        out.control.readOnly = out.control.readOnly || readOnly;
        out.kind             = out.control.kind;
        out.path             = path;
        out.label            = out.control.label.empty() ? out.descriptor.GetDisplayName() : out.control.label;

        if (out.kind == PropertyEditorKind::Sequence) {
            out.isSequence = true;
            out.ownedValue = out.descriptor.GetValue();
            std::vector<PropertyDescriptor> elements;
            out.descriptor.BuildSequenceChildren(elements, &out.ownedValue);
            out.children.reserve(elements.size());
            for (size_t i = 0; i < elements.size(); ++i) {
                out.children.emplace_back();
                PropertyField &child = out.children.back();
                child.parent         = &out;
                BuildField(std::move(elements[i]), inRegistry, path + "[" + std::to_string(i) + "]", child, out.control.readOnly);
            }
            return;
        }

        if (out.kind == PropertyEditorKind::Struct) {
            out.isStruct   = true;
            out.ownedValue = out.descriptor.GetValue();
            if (const TypeNode *node = out.descriptor.GetStructType(); node != nullptr) {
                const Uuid ownerTypeId = (node->info != nullptr) ? node->info->registeredId : Uuid{};
                const auto members     = OrderedMembers(*node, inRegistry, true);
                out.children.reserve(members.size());
                for (const auto *entry : members) {
                    PropertyDescriptor child(out.ownedValue.Data(), &entry->second, std::string(entry->first), out.descriptor.GetCategory());
                    out.children.emplace_back();
                    PropertyField &childField = out.children.back();
                    childField.parent         = &out;
                    BuildField(std::move(child), inRegistry, path + "." + std::string(entry->first), childField, out.control.readOnly);
                    ApplyAppearance(childField, ownerTypeId, std::string(entry->first));
                }
            }
        }
    }

    void ReflectedForm::ApplyAppearance(PropertyField &field, const Uuid &ownerTypeId, const std::string &memberName)
    {
        if (registry == nullptr) {
            return;
        }
        const auto *appearance = registry->GetMemberAppearance(ownerTypeId, memberName);
        const auto  order      = EffectiveOrder(*field.descriptor.GetMember(), appearance);
        field.order            = order.first;
        field.hasOrder         = order.second;
        if (appearance != nullptr) {
            if (!appearance->label.empty()) {
                field.label = appearance->label;
            }
        }
    }

    void ReflectedForm::AssignDefaults(PropertyField &node)
    {
        const auto iter = defaults.find(node.path);
        if (iter != defaults.end()) {
            node.hasDefault   = true;
            node.defaultValue = iter->second;
        } else {
            node.hasDefault   = true;
            node.defaultValue = node.descriptor.GetValue();
            defaults.emplace(node.path, node.defaultValue);
        }
        for (auto &child : node.children) {
            AssignDefaults(child);
        }
    }

    bool ReflectedForm::IsModified(const PropertyField &field) const
    {
        if (!field.hasDefault) {
            return false;
        }
        return !AnyBytesEqual(field.descriptor.GetValue(), field.defaultValue);
    }

    bool ReflectedForm::ResetToDefault(PropertyField &field, CommandService &commands)
    {
        if (!field.hasDefault) {
            return false;
        }
        return Edit(field, field.defaultValue, commands);
    }

    CommandSubmission ReflectedForm::RequestResetToDefault(PropertyField &field, CommandService &commands)
    {
        return field.hasDefault ? RequestEdit(field, field.defaultValue, commands) : CommandSubmission::REJECTED;
    }

    bool ReflectedForm::AddSequenceElement(PropertyField &field, CommandService &commands)
    {
        return SubmitSequenceEdit(field, 0, false, commands, false) == CommandSubmission::EXECUTED;
    }
    bool ReflectedForm::RemoveSequenceElement(PropertyField &field, uint32_t index, CommandService &commands)
    {
        return SubmitSequenceEdit(field, index, true, commands, false) == CommandSubmission::EXECUTED;
    }
    CommandSubmission ReflectedForm::RequestAddSequenceElement(PropertyField &field, CommandService &commands)
    {
        return SubmitSequenceEdit(field, 0, false, commands, true);
    }
    CommandSubmission ReflectedForm::RequestRemoveSequenceElement(PropertyField &field, uint32_t index, CommandService &commands)
    {
        return SubmitSequenceEdit(field, index, true, commands, true);
    }
    CommandSubmission ReflectedForm::SubmitSequenceEdit(PropertyField &field, uint32_t index, bool remove, CommandService &commands, bool request)
    {
        if (!field.descriptor.CanEdit() || !field.descriptor.IsSequence() || (remove && index >= field.descriptor.GetSequenceCount()))
            return CommandSubmission::REJECTED;
        Any         value    = field.descriptor.GetValue();
        const auto *type     = field.descriptor.GetType();
        auto       *sequence = type && type->containerInfo ? type->containerInfo->sequenceView : nullptr;
        if (!value || !sequence)
            return CommandSubmission::REJECTED;
        if (remove)
            sequence->EraseByIndex(value.Data(), index);
        else
            sequence->Emplace(value.Data());
        return SubmitEdit(field, std::move(value), commands, request);
    }

    bool ReflectedForm::Edit(PropertyField &field, Any value, CommandService &commands)
    {
        return SubmitEdit(field, std::move(value), commands, false) == CommandSubmission::EXECUTED;
    }
    CommandSubmission ReflectedForm::RequestEdit(PropertyField &field, Any value, CommandService &commands)
    {
        return SubmitEdit(field, std::move(value), commands, true);
    }

    CommandSubmission ReflectedForm::SubmitEdit(PropertyField &field, Any value, CommandService &commands, bool request)
    {
        if (!field.descriptor.CanEdit() || field.control.readOnly) {
            return CommandSubmission::REJECTED;
        }

        // All state used after callbacks is copied before dispatch. The active
        // counter survives independently when an observer destroys this form;
        // the weak generation deliberately does not keep its binding alive.
        const auto                factory    = editCommands;
        const auto                changed    = onChanged;
        const auto                finished   = onEditCompleted;
        const std::weak_ptr<void> generation = bindingGeneration;
        const auto                completed  = [generation, changed, finished](CommandCompletion result) {
            if (generation.expired())
                return;
            if (result == CommandCompletion::SUCCEEDED && changed)
                changed();
            if (!generation.expired() && finished)
                finished(result);
        };
        const auto rejected = [&completed]() {
            completed(CommandCompletion::FAILED);
            return CommandSubmission::REJECTED;
        };
        struct EditScope {
            explicit EditScope(std::shared_ptr<ActiveEdits> inState) : state(std::move(inState))
            {
                ++state->depth;
            }
            ~EditScope()
            {
                --state->depth;
            }
            std::shared_ptr<ActiveEdits> state;
        } scope(activeEdits);

        PropertyField    *rootField    = &field;
        Any               newRootValue = std::move(value);
        StagedFieldValues staged{generation};

        if (field.parent != nullptr) {
            for (auto *node = field.parent; node != nullptr; node = node->parent) {
                const auto *type = node->ownedValue.Info();
                if (node->control.readOnly || !node->ownedValue || type == nullptr || type->copy == nullptr)
                    return rejected();
                staged.snapshots.emplace_back(&node->ownedValue, node->ownedValue);
                rootField = node;
            }
            const PropertyDescriptor descriptor = field.descriptor;
            if (!descriptor.SetValue(newRootValue) || generation.expired())
                return rejected();
            for (PropertyField *node = field.parent; node != nullptr && node->parent != nullptr; node = node->parent) {
                const PropertyDescriptor parentDescriptor = node->descriptor;
                if (!parentDescriptor.SetValue(node->ownedValue) || generation.expired())
                    return rejected();
            }
            newRootValue = rootField->ownedValue;
        }

        const PropertyDescriptor rootDescriptor = rootField->descriptor;
        if (editPermission && !editPermission(rootDescriptor))
            return rejected();
        UndoCommandPtr command = factory ? factory(rootDescriptor, std::move(newRootValue)) : rootDescriptor.MakeEditCommand(std::move(newRootValue));
        if (!command || generation.expired())
            return rejected();
        if (request) {
            const auto submission = commands.RequestExecute(std::move(command), completed);
            if (submission != CommandSubmission::REJECTED)
                staged.committed = true;
            return submission;
        }
        if (!commands.Execute(std::move(command)))
            return rejected();
        staged.committed = true;
        completed(CommandCompletion::SUCCEEDED);
        return CommandSubmission::EXECUTED;
    }

} // namespace sky::editor
