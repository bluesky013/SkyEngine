//
// Created on 2026/09/21.
//
// Module entry point for EditorCore. The editor services (undo/redo, property
// model, documents, selection) live under this module. It must stay free of
// Aurora, the legacy render stack, the UI layer, and Qt (enforced by a
// configure-time guard in CMakeLists.txt).
//

#include <core/environment/Singleton.h>
#include <core/logger/Logger.h>
#include <core/math/Quaternion.h>
#include <core/math/Transform.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/type/TypeInfo.h>
#include <editor/core/EditorCore.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

static const char *TAG = "EditorCore";

namespace sky::editor {
    namespace {
        struct TransformEulerView {
            Vector3 translation;
            Vector3 rotation;
            Vector3 scale = {1.f, 1.f, 1.f};
        };

        class TransformProjectionCommand final : public UndoCommand {
        public:
            TransformProjectionCommand(Actor &owner, TransformComponent &component, std::string fieldName, Vector3 before, Vector3 after)
                : UndoCommand("Edit Transform." + fieldName)
                , world(owner.GetWorld())
                , worldRuntime(owner.GetWorld() ? owner.GetWorld()->GetRuntimeId() : Uuid{})
                , actorId(owner.GetUuid())
                , actorIncarnation(owner.GetIncarnation())
                , componentIncarnation(component.GetIncarnation())
                , fieldName(std::move(fieldName))
                , before(before)
                , after(after)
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
                return Apply(after);
            }
            bool TryUndo() override
            {
                return Apply(before);
            }

        private:
            bool Apply(const Vector3 &value)
            {
                auto *owner     = world && world->GetRuntimeId() == worldRuntime ? world->GetActorByUuid(actorId) : nullptr;
                auto *transform = owner && owner->GetIncarnation() == actorIncarnation ? owner->GetComponent<TransformComponent>() : nullptr;
                if (!transform || transform->GetIncarnation() != componentIncarnation) {
                    return false;
                }
                if (fieldName == "translation") {
                    transform->SetLocalTranslation(value);
                } else if (fieldName == "rotation") {
                    transform->SetLocalRotationEuler(value);
                } else if (fieldName == "scale") {
                    transform->SetLocalScale(value);
                } else {
                    return false;
                }
                transform->NotifyDataChanged(fieldName);
                return true;
            }

            WorldPtr    world;
            Uuid        worldRuntime;
            Uuid        actorId;
            Uuid        actorIncarnation;
            Uuid        componentIncarnation;
            std::string fieldName;
            Vector3     before;
            Vector3     after;
        };

        class TransformPropertyProjection final : public IComponentPropertyProjection {
        public:
            bool Resolve(const Actor &, ComponentBase &component, PropertyObject &out) const override
            {
                if (component.GetTypeId() != TypeInfo<TransformComponent>::RegisteredId()) {
                    return false;
                }
                const auto *transform = static_cast<const TransformComponent *>(&component);
                auto        view      = std::make_shared<TransformEulerView>();
                view->translation     = transform->GetLocalTranslation();
                view->rotation        = transform->GetLocalRotationEuler();
                view->scale           = transform->GetLocalScale();
                out.object            = view.get();
                out.type              = GetTypeNode(TypeInfo<TransformEulerView>::RegisteredId());
                out.category          = "TransformComponent";
                out.displayName       = "TransformComponent";
                out.ownerTypeId       = component.GetTypeId();
                out.viewStorage       = std::move(view);
                return out.type != nullptr;
            }

            EditorEditResult
            MakePropertyEdit(Actor &actor, ComponentBase &component, const PropertyDescriptor &property, const Any &value) const override
            {
                if (component.GetTypeId() != TypeInfo<TransformComponent>::RegisteredId()) {
                    return {};
                }
                const Vector3 *next = value.GetAsConst<Vector3>();
                if (!next) {
                    return {EditorEditState::Error, {}, "Transform field expects Vector3"};
                }
                auto       *transform = static_cast<TransformComponent *>(&component);
                const auto &name      = property.GetName();
                Vector3     before{};
                if (name == "translation") {
                    before = transform->GetLocalTranslation();
                } else if (name == "rotation") {
                    before = transform->GetLocalRotationEuler();
                } else if (name == "scale") {
                    before = transform->GetLocalScale();
                } else {
                    return {};
                }
                return {EditorEditState::Ready, std::make_unique<TransformProjectionCommand>(actor, *transform, name, before, *next), {}};
            }
        };

        void RegisterBuiltinComponentEditors()
        {
            SerializationContext::Get()
                ->Register<TransformEulerView>("TransformEulerView")
                .Member<&TransformEulerView::translation>("translation")
                .Member<&TransformEulerView::rotation>("rotation")
                .Member<&TransformEulerView::scale>("scale");

            PropertyUiMetaRegistry::Get()
                ->ForType<TransformEulerView>()
                .Member("translation", PropertyUiMeta{.label = "Position", .order = 0})
                .Member("rotation", PropertyUiMeta{.label = "Rotation", .order = 1})
                .Member("scale", PropertyUiMeta{.label = "Scale", .order = 2});

            ComponentEditorRegistry::Get()->Register({
                .componentTypeId    = MakeComponentTypeId("TransformComponent"),
                .menuCategory       = "Base",
                .menuOrder          = -100,
                .allowEditorAdd     = false,
                .allowEditorRemove  = false,
                .propertyProjection = std::make_shared<TransformPropertyProjection>(),
            });
        }
    } // namespace

    // EditorCore is statically linked into each feature module. Only this
    // default service bundle is shared; explicit document services stay local.
    class EditorServices : public sky::Singleton<EditorServices> {
        friend class sky::Singleton<EditorServices>;

    public:
        EditorServices()
        {
            EditorCore::RegisterDefaultPropertyEditors(propertyEditors);
            RegisterBuiltinComponentEditors();
            commands.SetCommittedCallback([this]() { propertyChanges.Notify(); });
        }

        CommandService         commands;
        PropertyEditorRegistry propertyEditors;
        PropertyChangeNotifier propertyChanges;
    };

    CommandService &EditorCore::GetCommandService()
    {
        return EditorServices::Get()->commands;
    }

    PropertyEditorRegistry &EditorCore::GetPropertyEditors()
    {
        return EditorServices::Get()->propertyEditors;
    }

    PropertyChangeNotifier &EditorCore::GetPropertyChanges()
    {
        return EditorServices::Get()->propertyChanges;
    }

    void EditorCore::RegisterDefaultPropertyEditors(PropertyEditorRegistry &registry)
    {
        const auto registerType = [&registry](const Uuid &type, PropertyEditorKind kind) {
            if (!registry.HasType(type)) {
                registry.RegisterType(type, kind);
            }
        };
        registerType(TypeInfo<Vector2>::RegisteredId(), PropertyEditorKind::Vector);
        registerType(TypeInfo<Vector3>::RegisteredId(), PropertyEditorKind::Vector);
        registerType(TypeInfo<Vector4>::RegisteredId(), PropertyEditorKind::Vector);
        registerType(TypeInfo<Quaternion>::RegisteredId(), PropertyEditorKind::Rotation);

        const Uuid transformType  = TypeInfo<Transform>::RegisteredId();
        const auto registerMember = [&](const char *member, const char *label, int order) {
            if (registry.GetMemberAppearance(transformType, member) == nullptr) {
                registry.RegisterMemberAppearance(transformType, member, {label, order, true});
            }
        };
        registerMember("translation", "Position", 0);
        registerMember("rotation", "Rotation", 1);
        registerMember("scale", "Scale", 2);
    }

    void EditorCore::Init()
    {
        (void)EditorServices::Get();
        LOG_I(TAG, "EditorCore init");
    }

    void EditorCore::Shutdown()
    {
        EditorCore::GetCommandService().Clear();
        LOG_I(TAG, "EditorCore shutdown");
    }

} // namespace sky::editor
