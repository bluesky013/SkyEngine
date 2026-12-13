#pragma once

#include <core/math/Vector3.h>
#include <core/util/Uuid.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>

#include <string>
#include <vector>

namespace sky::usd::editor_test_fixture {

    struct SlotEntry {
        std::string tag;
        float       weight = 1.0F;
    };

    struct NestedSpec {
        float   scale = 1.0F;
        Vector3 pivot{0.0F, 0.0F, 0.0F};
    };

    struct EditorBagData {
        NestedSpec             spec;
        std::vector<Uuid>      refs;
        std::vector<SlotEntry> slots;
    };

    class EditorBagComponent final : public ComponentAdaptor<EditorBagData> {
    public:
        COMPONENT_RUNTIME_INFO(EditorBagComponent)

        const NestedSpec             &GetSpec() const { return data.spec; }
        void                          SetSpec(const NestedSpec &v) { data.spec = v; }
        const std::vector<Uuid>      &GetRefs() const { return data.refs; }
        void                          SetRefs(const std::vector<Uuid> &v) { data.refs = v; }
        const std::vector<SlotEntry> &GetSlots() const { return data.slots; }
        void                          SetSlots(const std::vector<SlotEntry> &v) { data.slots = v; }
    };

    inline void RegisterEditorComplexFixture(SerializationContext *context)
    {
        context->Register<SlotEntry>("SlotEntry")
            .Member<&SlotEntry::tag>("tag")
            .Member<&SlotEntry::weight>("weight");

        context->Register<NestedSpec>("NestedSpec")
            .Member<&NestedSpec::scale>("scale")
            .Member<&NestedSpec::pivot>("pivot");

        context->Register<EditorBagData>("EditorBagData")
            .Member<&EditorBagData::spec>("spec")
            .Member<&EditorBagData::refs>("refs")
            .Member<&EditorBagData::slots>("slots");

        context->Register<EditorBagComponent>("EditorBagComponent")
            .Member<&EditorBagComponent::SetSpec, &EditorBagComponent::GetSpec>("spec")
            .Member<&EditorBagComponent::SetRefs, &EditorBagComponent::GetRefs>("refs")
            .Member<&EditorBagComponent::SetSlots, &EditorBagComponent::GetSlots>("slots");

        ComponentFactory::Get()->RegisterComponent<EditorBagComponent>(*context, "Test");
        ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<EditorBagComponent>::RegisteredId(), TypeInfoObj<EditorBagData>::Get()->RtInfo(),
            [](const void *value, std::vector<ComponentAssetReference> &out, std::string &error) {
                if (!value) {
                    error = "Missing EditorBagData";
                    return false;
                }
                for (const auto &id : static_cast<const EditorBagData *>(value)->refs) {
                    if (id)
                        out.push_back({id, "Material"});
                }
                return true;
            });
    }

} // namespace sky::usd::editor_test_fixture
