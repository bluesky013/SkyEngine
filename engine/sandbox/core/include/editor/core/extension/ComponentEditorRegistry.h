#pragma once

#include <core/environment/Singleton.h>
#include <core/util/Uuid.h>
#include <editor/core/extension/EditorExtension.h>
#include <editor/core/property/PropertyDescriptor.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky {
    class Actor;
    class Any;
    class ComponentBase;
} // namespace sky

namespace sky::editor {

    // Editor-only projection for components whose stored persistent schema differs from
    // the Inspector presentation (for example, quaternion storage projected as Euler angles).
    class IComponentPropertyProjection {
    public:
        virtual ~IComponentPropertyProjection() = default;

        virtual bool Resolve(const Actor &actor, ComponentBase &component, PropertyObject &out) const = 0;

        virtual EditorEditResult
        MakePropertyEdit(Actor &actor, ComponentBase &component, const PropertyDescriptor &property, const Any &value) const
        {
            (void)actor;
            (void)component;
            (void)property;
            (void)value;
            return {};
        }
    };

    struct ComponentEditorDescriptor {
        Uuid        componentTypeId;
        std::string displayName;
        std::string menuCategory;
        std::string icon;
        int32_t     menuOrder         = 0;
        bool        allowEditorAdd    = true;
        bool        allowEditorRemove = true;
        bool        hiddenInInspector = false;

        std::function<EditorEditResult(Actor &, ComponentBase &)>                                        prepareAdd;
        std::function<EditorEditResult(Actor &, ComponentBase &, const PropertyDescriptor &, const Any &)> makePropertyEdit;
        std::shared_ptr<IComponentPropertyProjection>                                                    propertyProjection;
    };

    // Process-wide registry of editor-only component facets, populated by *.Editor modules.
    class ComponentEditorRegistry : public Singleton<ComponentEditorRegistry> {
        friend class Singleton<ComponentEditorRegistry>;

    public:
        bool Register(ComponentEditorDescriptor descriptor);
        bool Unregister(const Uuid &componentTypeId);

        const ComponentEditorDescriptor               *Find(const Uuid &componentTypeId) const;
        std::vector<const ComponentEditorDescriptor *> ListAll() const;

        bool AllowsEditorAdd(const Uuid &componentTypeId) const;
        bool AllowsEditorRemove(const Uuid &componentTypeId) const;
        bool IsHiddenInInspector(const Uuid &componentTypeId) const;

        EditorEditResult PrepareComponentAddition(Actor &actor, ComponentBase &component) const;
        EditorEditResult
        MakePropertyEdit(Actor &actor, ComponentBase &component, const PropertyDescriptor &property, const Any &value) const;

        // Resolves an actor component to its Inspector PropertyObject:
        // projection -> legacy component reflection -> single-source PersistentData reflection.
        bool ResolveComponentPropertyObject(const Actor &actor, ComponentBase &component, PropertyObject &out) const;

    private:
        ComponentEditorRegistry()           = default;
        ~ComponentEditorRegistry() override = default;

        std::unordered_map<Uuid, ComponentEditorDescriptor> descriptors;
    };

    // Builds an undoable command that validates and applies a single-source PersistentData member edit.
    UndoCommandPtr MakePersistentDataEditCommand(ComponentBase &component, const PropertyDescriptor &property, const Any &value);

} // namespace sky::editor
