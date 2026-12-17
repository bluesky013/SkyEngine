//
// Created on 2026/12/15.
//

#include <gtest/gtest.h>

#include <content/editor/LayeredSceneDocument.h>
#include <content/scene/SceneStage.h>
#include <core/file/FileSystem.h>
#include <editor/core/EditorCore.h>
#include <editor/core/actor/EditorActorCreation.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/log/LogService.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/profiler/FrameProfilerModel.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <editor/core/viewport/EditorCamera.h>
#include <editor/core/viewport/ViewportManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <mcp/McpRegistry.h>
#include <mcp_editor/McpEditorProvider.h>
#include <rapidjson/document.h>
#include <script/ScriptComponent.h>
#include <script/ScriptWorldSubSystem.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using namespace sky;
using namespace sky::editor;
using namespace sky::mcp;

namespace {

    bool ParseJson(const std::string &text, rapidjson::Document &doc)
    {
        doc.Parse(text.c_str(), text.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    McpToolResult CallToolSync(std::string_view toolName, std::string argsJson = "{}")
    {
        McpToolDesc    desc;
        McpToolHandler handler;
        auto          *reg = McpRegistry::Get();
        if (reg == nullptr || !reg->FindTool(toolName, desc, handler)) {
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "tool not found"));
        }

        McpToolInvocation inv;
        inv.requestId     = 1;
        inv.toolName      = std::string(toolName);
        inv.argumentsJson = std::move(argsJson);
        inv.activeTier    = McpPermissionTier::SCRIPT_EXEC;

        McpToolResult captured;
        bool          called = false;
        handler(inv, [&](McpToolResult res) {
            captured = std::move(res);
            called   = true;
        });
        if (!called) {
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "sync tool did not complete"));
        }
        return captured;
    }

    McpResourceResult ReadResourceSync(std::string_view uri)
    {
        McpResourceDesc                              desc;
        McpResourceHandler                           handler;
        std::unordered_map<std::string, std::string> params;
        auto                                        *reg = McpRegistry::Get();
        if (reg == nullptr || !reg->ResolveResource(uri, desc, handler, params)) {
            return McpResourceResult::FromError(std::string(uri),
                                                McpStatus::Error(McpErrorCode::NOT_FOUND, "resource not found"));
        }
        McpResourceReadRequest req;
        req.requestId  = 1;
        req.uri        = std::string(uri);
        req.pathParams = std::move(params);
        req.activeTier = McpPermissionTier::SCRIPT_EXEC;
        return handler(req);
    }

    struct ContainerTestCompData {
        std::vector<int32_t>       scores;
        std::optional<std::string> subtitle;
        std::map<std::string, int> weights;
    };

    class ContainerTestComponent final : public ComponentAdaptor<ContainerTestCompData> {
    public:
        COMPONENT_RUNTIME_INFO(ContainerTestComponent)

        static void Reflect(SerializationContext *ctx)
        {
            ctx->Register<ContainerTestCompData>("ContainerTestCompData")
                .Member<&ContainerTestCompData::scores>("scores")
                .Member<&ContainerTestCompData::subtitle>("subtitle")
                .Member<&ContainerTestCompData::weights>("weights");
            ctx->Register<ContainerTestComponent>("ContainerTestComponent");
            ComponentFactory::Get()->RegisterComponent<ContainerTestComponent>(*ctx, "Test");
            const bool ok = ComponentFactory::Get()->RegisterPersistentDataType(
                TypeInfo<ContainerTestComponent>::RegisteredId(),
                TypeInfoObj<ContainerTestCompData>::Get()->RtInfo(),
                [](const void *, std::vector<ComponentAssetReference> &, std::string &) { return true; });
            SKY_ASSERT(ok);
        }
    };

    class McpEditorTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            ASSERT_NE(ctx, nullptr);
            script::ScriptComponent::Reflect(ctx);
            script::ScriptWorldSubSystem::RegisterWorldSubSystem();
            ContainerTestComponent::Reflect(ctx);
            EditorCore::Init();
        }

        void TearDown() override
        {
            EditorCore::Shutdown();
        }
    };

    class TestLayeredSceneDocument final : public SceneDocument, public IEditorPropertySource {
    public:
        explicit TestLayeredSceneDocument(std::string inPath) : SceneDocument(std::move(inPath))
        {
            world = World::CreateWorld();
            world->Init();
            layers.push_back(GetPath());
            activeLayer = GetPath();
        }

        World *GetWorld() const override { return world.Get(); }
        WorldPtr CreatePlayWorld() override { return {}; }
        const std::string &GetLastError() const override { return lastError; }

        bool IsReadOnly() const override { return readOnly; }
        std::string GetReadOnlyReason() const override { return readOnlyReason; }

        std::vector<std::string> GetLayerPaths() const override { return layers; }
        std::string GetActiveEditLayer() const override { return activeLayer; }
        bool SetActiveEditLayer(const std::string &layerPath) override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return false;
            }
            if (std::find(layers.begin(), layers.end(), layerPath) == layers.end()) {
                lastError = "layer not in stack: " + layerPath;
                return false;
            }
            activeLayer = layerPath;
            return true;
        }
        bool AddSubLayer(const std::string &relativePath) override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return false;
            }
            if (relativePath.empty()) {
                lastError = "empty sublayer path";
                return false;
            }
            if (std::find(layers.begin(), layers.end(), relativePath) == layers.end()) {
                layers.push_back(relativePath);
                MarkDirty();
            }
            return true;
        }
        bool SaveActiveLayer() override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return false;
            }
            ++saveCount;
            ClearDirty();
            return true;
        }
        bool ReloadExternalChanges() override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return false;
            }
            ++reloadCount;
            return true;
        }

        IEditorPropertySource *GetPropertySource() override { return this; }
        bool AllowsStructuralEditing() const override { return !readOnly; }
        bool AllowsDirectWorldEditing() const override { return false; }
        bool AllowsWorldConfiguration() const override { return !readOnly; }
        uint64_t GetEditRevision() const override { return editRevision; }
        bool SupportsStructureCommands() const override { return !readOnly; }

        std::vector<SceneCreationType> GetCreationTypes() const override
        {
            return {
                {"usd.empty", "Empty Prim", "Scene", 0},
                {"usd.scripted", "Scripted Prim", "Scene", 1},
            };
        }

        bool ReadTransform(const Uuid &entity, SceneTransformState &out) const override
        {
            auto *actor = world != nullptr ? world->GetActorByUuid(entity) : nullptr;
            if (actor == nullptr) {
                return false;
            }
            out             = {};
            out.entity      = entity;
            out.incarnation = actor->GetIncarnation();
            out.revision    = editRevision;
            if (auto *tr = actor->GetComponent<TransformComponent>(); tr != nullptr) {
                out.local = tr->GetLocalTransform();
                if (tr->GetParent() != nullptr && tr->GetParent()->GetActor() != nullptr) {
                    out.parent = tr->GetParent()->GetActor()->GetUuid();
                }
            }
            return true;
        }

        bool CanStructure(const SceneStructureRequest &) const override { return !readOnly; }

        UndoCommandPtr MakeStructureCommand(const SceneStructureRequest &request) override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return {};
            }
            struct StructureCmd final : public UndoCommand {
                TestLayeredSceneDocument *doc;
                SceneStructureRequest     req;
                std::unique_ptr<Actor>    detached;
                std::string               prevName;
                Uuid                      prevParent;
                Transform                 prevLocal;

                StructureCmd(TestLayeredSceneDocument *d, SceneStructureRequest r)
                    : UndoCommand("TestSceneDoc:Structure"), doc(d), req(std::move(r))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }

                bool TryDo() override
                {
                    ++doc->structureCallCount;
                    auto *w = doc->world.Get();
                    if (req.operation == SceneStructureOperation::CREATE) {
                        if (detached == nullptr) {
                            detached = std::make_unique<Actor>(req.createdEntity);
                            detached->SetName(req.name.empty() ? "Actor" : req.name);
                            detached->AddComponent<TransformComponent>();
                            if (req.creatorId == "usd.scripted") {
                                auto *sc = detached->AddComponent<script::ScriptComponent>();
                                sc->EditData([](script::ScriptComponentData &d) { d.className = "UsdPreset"; });
                            }
                        }
                        Actor *a = w->TryAttachToWorld(detached);
                        if (a == nullptr) {
                            return false;
                        }
                        if (static_cast<bool>(req.parent)) {
                            if (auto *p = w->GetActorByUuid(req.parent); p != nullptr) {
                                a->SetParent(p);
                            }
                        }
                        doc->MarkDirty();
                        ++doc->editRevision;
                        return true;
                    }
                    if (req.operation == SceneStructureOperation::DELETE_SUBTREE) {
                        auto *a = w->GetActorByUuid(req.expected.entity);
                        if (a == nullptr) {
                            return false;
                        }
                        if (auto *tr = a->GetComponent<TransformComponent>();
                            tr != nullptr && tr->GetParent() != nullptr && tr->GetParent()->GetActor() != nullptr) {
                            prevParent = tr->GetParent()->GetActor()->GetUuid();
                        }
                        detached = w->DetachFromWorld(a);
                        doc->MarkDirty();
                        ++doc->editRevision;
                        return detached != nullptr;
                    }
                    if (req.operation == SceneStructureOperation::RENAME) {
                        auto *a = w->GetActorByUuid(req.expected.entity);
                        if (a == nullptr) {
                            return false;
                        }
                        prevName = a->GetName();
                        a->SetName(req.name);
                        doc->MarkDirty();
                        ++doc->editRevision;
                        return true;
                    }
                    if (req.operation == SceneStructureOperation::REPARENT) {
                        auto *a  = w->GetActorByUuid(req.expected.entity);
                        auto *tr = a != nullptr ? a->GetComponent<TransformComponent>() : nullptr;
                        if (tr == nullptr) {
                            return false;
                        }
                        prevParent = (tr->GetParent() != nullptr && tr->GetParent()->GetActor() != nullptr)
                                         ? tr->GetParent()->GetActor()->GetUuid()
                                         : Uuid{};
                        prevLocal  = tr->GetLocalTransform();
                        Actor *p   = static_cast<bool>(req.parent) ? w->GetActorByUuid(req.parent) : nullptr;
                        a->SetParent(p);
                        doc->MarkDirty();
                        ++doc->editRevision;
                        return true;
                    }
                    if (req.operation == SceneStructureOperation::DUPLICATE_SUBTREE) {
                        auto *src = w->GetActorByUuid(req.expected.entity);
                        if (src == nullptr) {
                            return false;
                        }
                        if (detached == nullptr) {
                            detached = std::make_unique<Actor>(req.createdEntity);
                            // Mirror UsdSceneDocument::MakeStructureCommand(DUPLICATE_SUBTREE), which ignores req.name.
                            detached->SetName(src->GetName() + "_AutoDup");
                            auto *tr = detached->AddComponent<TransformComponent>();
                            if (auto *srcTr = src->GetComponent<TransformComponent>(); srcTr != nullptr) {
                                tr->SetLocalTransform(srcTr->GetLocalTransform());
                            }
                            if (auto *srcSc = src->GetComponent<script::ScriptComponent>(); srcSc != nullptr) {
                                auto *dstSc = detached->AddComponent<script::ScriptComponent>();
                                dstSc->EditData([&](script::ScriptComponentData &d) { d = srcSc->GetData(); });
                            }
                        }
                        Actor *a = w->TryAttachToWorld(detached);
                        if (a == nullptr) {
                            return false;
                        }
                        if (auto *srcTr = src->GetComponent<TransformComponent>();
                            srcTr != nullptr && srcTr->GetParent() != nullptr && srcTr->GetParent()->GetActor() != nullptr) {
                            a->SetParent(srcTr->GetParent()->GetActor());
                        }
                        doc->MarkDirty();
                        ++doc->editRevision;
                        return true;
                    }
                    return false;
                }

                bool TryUndo() override
                {
                    auto *w = doc->world.Get();
                    if (req.operation == SceneStructureOperation::CREATE ||
                        req.operation == SceneStructureOperation::DUPLICATE_SUBTREE) {
                        auto *a = w->GetActorByUuid(req.createdEntity);
                        if (a == nullptr) {
                            return false;
                        }
                        detached = w->DetachFromWorld(a);
                        ++doc->editRevision;
                        return detached != nullptr;
                    }
                    if (req.operation == SceneStructureOperation::DELETE_SUBTREE) {
                        Actor *a = w->TryAttachToWorld(detached);
                        if (a == nullptr) {
                            return false;
                        }
                        if (static_cast<bool>(prevParent)) {
                            if (auto *p = w->GetActorByUuid(prevParent); p != nullptr) {
                                a->SetParent(p);
                            }
                        }
                        ++doc->editRevision;
                        return true;
                    }
                    if (req.operation == SceneStructureOperation::RENAME) {
                        auto *a = w->GetActorByUuid(req.expected.entity);
                        if (a == nullptr) {
                            return false;
                        }
                        a->SetName(prevName);
                        ++doc->editRevision;
                        return true;
                    }
                    if (req.operation == SceneStructureOperation::REPARENT) {
                        auto *a  = w->GetActorByUuid(req.expected.entity);
                        auto *tr = a != nullptr ? a->GetComponent<TransformComponent>() : nullptr;
                        if (tr == nullptr) {
                            return false;
                        }
                        Actor *p = static_cast<bool>(prevParent) ? w->GetActorByUuid(prevParent) : nullptr;
                        tr->SetParentPreserveLocal(p != nullptr ? p->GetComponent<TransformComponent>() : nullptr);
                        tr->SetLocalTransform(prevLocal);
                        ++doc->editRevision;
                        return true;
                    }
                    return false;
                }
            };
            return std::make_unique<StructureCmd>(this, request);
        }

        UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after) override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return {};
            }
            struct TransformCmd final : public UndoCommand {
                TestLayeredSceneDocument *doc;
                Uuid                      entity;
                Transform                 before;
                Transform                 after;
                TransformCmd(TestLayeredSceneDocument *d, Uuid id, Transform b, Transform a)
                    : UndoCommand("TestSceneDoc:Transform"), doc(d), entity(id), before(b), after(a)
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool Apply(const Transform &t)
                {
                    auto *a  = doc->world->GetActorByUuid(entity);
                    auto *tr = a != nullptr ? a->GetComponent<TransformComponent>() : nullptr;
                    if (tr == nullptr) {
                        return false;
                    }
                    tr->SetLocalTransform(t);
                    doc->MarkDirty();
                    ++doc->editRevision;
                    return true;
                }
                bool TryDo() override { return Apply(after); }
                bool TryUndo() override { return Apply(before); }
            };
            return std::make_unique<TransformCmd>(this, expected.entity, expected.local, after);
        }

        bool CanComponent(const SceneComponentRequest &) const override { return !readOnly; }

        UndoCommandPtr MakeComponentCommand(const SceneComponentRequest &request) override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return {};
            }
            struct CompCmd final : public UndoCommand {
                TestLayeredSceneDocument *doc;
                SceneComponentRequest     req;
                Actor::ComponentPtr       detached;
                CompCmd(TestLayeredSceneDocument *d, SceneComponentRequest r)
                    : UndoCommand("TestSceneDoc:Component"), doc(d), req(std::move(r))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool Attach()
                {
                    auto *a = doc->world->GetActorByUuid(req.entity);
                    if (a == nullptr || a->HasComponent(req.componentType)) {
                        return false;
                    }
                    if (detached == nullptr) {
                        detached = ComponentFactory::Get()->Create(req.componentType);
                    }
                    if (detached == nullptr || !a->AttachComponent(detached)) {
                        return false;
                    }
                    doc->MarkDirty();
                    ++doc->editRevision;
                    return true;
                }
                bool Detach()
                {
                    auto *a = doc->world->GetActorByUuid(req.entity);
                    if (a == nullptr) {
                        return false;
                    }
                    detached = a->DetachComponent(req.componentType);
                    if (detached == nullptr) {
                        return false;
                    }
                    doc->MarkDirty();
                    ++doc->editRevision;
                    return true;
                }
                bool TryDo() override
                {
                    ++doc->componentCallCount;
                    return req.operation == SceneComponentOperation::ADD ? Attach() : Detach();
                }
                bool TryUndo() override
                {
                    return req.operation == SceneComponentOperation::ADD ? Detach() : Attach();
                }
            };
            return std::make_unique<CompCmd>(this, request);
        }

        bool IsSubSystemEnabled(const std::string &name, bool &enabled) const override
        {
            const auto it = subsystems.find(name);
            enabled       = it != subsystems.end() ? it->second : false;
            return true;
        }

        UndoCommandPtr MakeSubSystemEnabledCommand(const std::string &name, bool enabled) override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return {};
            }
            struct SubCmd final : public UndoCommand {
                TestLayeredSceneDocument *doc;
                std::string               name;
                bool                      prev = false;
                bool                      next = false;
                SubCmd(TestLayeredSceneDocument *d, std::string n, bool p, bool nx)
                    : UndoCommand("TestSceneDoc:SubSystem"), doc(d), name(std::move(n)), prev(p), next(nx)
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override
                {
                    doc->subsystems[name] = next;
                    doc->MarkDirty();
                    return true;
                }
                bool TryUndo() override
                {
                    doc->subsystems[name] = prev;
                    return true;
                }
            };
            bool prev = false;
            IsSubSystemEnabled(name, prev);
            return std::make_unique<SubCmd>(this, name, prev, enabled);
        }

        // ---- IEditorPropertySource ----
        std::vector<PropertyObject> Resolve(const Uuid &selection) const override
        {
            std::vector<PropertyObject> result;
            auto                       *actor = world != nullptr ? world->GetActorByUuid(selection) : nullptr;
            if (actor == nullptr) {
                return result;
            }
            for (const auto &entry : actor->GetComponents()) {
                auto *comp = entry.second.get();
                if (comp == nullptr) {
                    continue;
                }
                std::string compName = comp->GetTypeId().ToString();
                if (const auto *cNode = GetTypeNode(comp->GetTypeId()); cNode != nullptr && cNode->info != nullptr) {
                    compName = std::string(cNode->info->name);
                }
                if (const auto *pType = comp->GetPersistentDataType(); pType != nullptr && comp->GetPersistentData() != nullptr) {
                    if (const auto *pNode = GetTypeNode(pType); pNode != nullptr) {
                        result.push_back(PropertyObject{comp->GetPersistentData(), pNode, compName, {}, comp->GetTypeId()});
                        continue;
                    }
                }
                if (const auto *cNode = GetTypeNode(comp->GetTypeId()); cNode != nullptr && comp->GetReflectedObject() != nullptr) {
                    result.push_back(PropertyObject{comp->GetReflectedObject(), cNode, compName, {}, comp->GetTypeId()});
                }
            }
            return result;
        }

        bool CanEditProperty(const Uuid &, const PropertyDescriptor &property) const override
        {
            return !readOnly && property.CanEdit();
        }

        static std::string OpinionKey(const Uuid &id, const PropertyDescriptor &prop)
        {
            return id.ToString() + ":" + prop.GetCategory() + ":" + prop.GetName();
        }

        bool CanClearOpinion(const Uuid &id, const PropertyDescriptor &prop) const override
        {
            return !readOnly && opinions.contains(OpinionKey(id, prop));
        }

        UndoCommandPtr MakeEditCommand(const Uuid &id, const PropertyDescriptor &prop, Any value) override
        {
            if (readOnly) {
                lastError = readOnlyReason;
                return {};
            }
            struct PropCmd final : public UndoCommand {
                TestLayeredSceneDocument *doc;
                Uuid                      entity;
                Uuid                      compTypeId;
                std::string               fieldName;
                std::string               opinionKey;
                Any                       oldVal;
                Any                       newVal;
                bool                      hadOpinion = false;

                PropCmd(TestLayeredSceneDocument *d, Uuid e, Uuid cType, std::string f, std::string oKey, Any oVal, Any nVal)
                    : UndoCommand("TestSceneDoc:PropEdit")
                    , doc(d)
                    , entity(e)
                    , compTypeId(cType)
                    , fieldName(std::move(f))
                    , opinionKey(std::move(oKey))
                    , oldVal(std::move(oVal))
                    , newVal(std::move(nVal))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool ApplyVal(const Any &v)
                {
                    auto *a = doc->world->GetActorByUuid(entity);
                    auto *c = a != nullptr ? a->GetComponent(compTypeId) : nullptr;
                    if (c == nullptr) {
                        return false;
                    }
                    if (c->GetPersistentData() != nullptr) {
                        std::string err;
                        return c->SetPersistentField(fieldName, v, &err);
                    }
                    if (const auto *node = GetTypeNode(compTypeId); node != nullptr && c->GetReflectedObject() != nullptr) {
                        const auto it = node->members.find(fieldName);
                        if (it != node->members.end() && it->second.setterFn != nullptr) {
                            return it->second.setterFn(c->GetReflectedObject(), v.Data());
                        }
                    }
                    return false;
                }
                bool TryDo() override
                {
                    ++doc->propertyEditCallCount;
                    hadOpinion = doc->opinions.contains(opinionKey);
                    if (!ApplyVal(newVal)) {
                        return false;
                    }
                    doc->opinions[opinionKey] = oldVal;
                    doc->MarkDirty();
                    ++doc->editRevision;
                    return true;
                }
                bool TryUndo() override
                {
                    if (!ApplyVal(oldVal)) {
                        return false;
                    }
                    if (!hadOpinion) {
                        doc->opinions.erase(opinionKey);
                    }
                    ++doc->editRevision;
                    return true;
                }
            };
            return std::make_unique<PropCmd>(this, id, prop.GetComponentTypeId(), prop.GetName(), OpinionKey(id, prop),
                                             prop.GetValue(), std::move(value));
        }

        UndoCommandPtr MakeClearOpinionCommand(const Uuid &id, const PropertyDescriptor &prop) override
        {
            const std::string key = OpinionKey(id, prop);
            const auto        it  = opinions.find(key);
            if (readOnly || it == opinions.end()) {
                return {};
            }
            struct ClearCmd final : public UndoCommand {
                TestLayeredSceneDocument *doc;
                Uuid                      entity;
                Uuid                      compTypeId;
                std::string               fieldName;
                std::string               opinionKey;
                Any                       authoredVal;
                Any                       fallbackVal;

                ClearCmd(TestLayeredSceneDocument *d, Uuid e, Uuid cType, std::string f, std::string oKey, Any authored, Any fallback)
                    : UndoCommand("TestSceneDoc:ClearOpinion")
                    , doc(d)
                    , entity(e)
                    , compTypeId(cType)
                    , fieldName(std::move(f))
                    , opinionKey(std::move(oKey))
                    , authoredVal(std::move(authored))
                    , fallbackVal(std::move(fallback))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool ApplyVal(const Any &v)
                {
                    auto *a = doc->world->GetActorByUuid(entity);
                    auto *c = a != nullptr ? a->GetComponent(compTypeId) : nullptr;
                    if (c == nullptr) {
                        return false;
                    }
                    std::string err;
                    return c->SetPersistentField(fieldName, v, &err);
                }
                bool TryDo() override
                {
                    ++doc->clearOpinionCallCount;
                    if (!ApplyVal(fallbackVal)) {
                        return false;
                    }
                    doc->opinions.erase(opinionKey);
                    doc->MarkDirty();
                    ++doc->editRevision;
                    return true;
                }
                bool TryUndo() override
                {
                    if (!ApplyVal(authoredVal)) {
                        return false;
                    }
                    doc->opinions[opinionKey] = fallbackVal;
                    ++doc->editRevision;
                    return true;
                }
            };
            return std::make_unique<ClearCmd>(this, id, prop.GetComponentTypeId(), prop.GetName(), key, prop.GetValue(),
                                              it->second);
        }

        WorldPtr                              world;
        std::vector<std::string>              layers;
        std::string                           activeLayer;
        bool                                  readOnly = false;
        std::string                           readOnlyReason;
        std::string                           lastError;
        uint64_t                              editRevision = 1;
        std::unordered_map<std::string, bool> subsystems;
        std::unordered_map<std::string, Any>  opinions;
        int                                   saveCount             = 0;
        int                                   reloadCount           = 0;
        int                                   structureCallCount    = 0;
        int                                   componentCallCount    = 0;
        int                                   propertyEditCallCount = 0;
        int                                   clearOpinionCallCount = 0;
    };

} // namespace

TEST(McpEditorTest, WorldActorPropertyUndoRedoAndAuditLog)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    WorldPtr world(World::CreateWorld());
    world->Init();
    EditorWorldContext::Get()->SetWorld(world.Get(), true);
    EditorCore::GetCommandService().Clear();

    LogService logService;
    logService.Install();

    std::string        lastNotifiedUri;
    EditorHostServices services;
    services.logService = &logService;
    reg->SetResourceNotifier([&](std::string_view uri) { lastNotifiedUri = std::string(uri); });
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    const uint64_t revBefore = EditorCore::GetPropertyChanges().GetRevision();

    // 1. Create an actor with TransformComponent + ScriptComponent inside an undoable transaction.
    const auto createRes = CallToolSync(
        "actor_create",
        R"({"name":"McpHero","translation":[1.0,2.0,3.0],"components":["ScriptComponent"]})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;

    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string actorUuid = createDoc["uuid"].GetString();
    ASSERT_FALSE(actorUuid.empty());
    EXPECT_EQ(lastNotifiedUri, "sky://world/hierarchy");
    EXPECT_GT(EditorCore::GetPropertyChanges().GetRevision(), revBefore);
    EXPECT_TRUE(EditorCore::GetCommandService().CanUndo());

    // 2. Verify hierarchy resource, actor detail resource, and filtered actor query.
    const auto hierRes = ReadResourceSync("sky://world/hierarchy");
    ASSERT_TRUE(hierRes.status.Ok());
    rapidjson::Document hierDoc;
    ASSERT_TRUE(ParseJson(hierRes.content, hierDoc));
    EXPECT_EQ(hierDoc["count"].GetUint64(), 1u);

    const auto detailRes = ReadResourceSync("sky://world/actor/" + actorUuid);
    ASSERT_TRUE(detailRes.status.Ok());
    rapidjson::Document detailDoc;
    ASSERT_TRUE(ParseJson(detailRes.content, detailDoc));
    EXPECT_STREQ(detailDoc["name"].GetString(), "McpHero");
    ASSERT_TRUE(detailDoc["componentData"].HasMember("ScriptComponent"));

    const auto queryRes = CallToolSync("world_query_actors", R"({"nameContains":"hero","componentType":"ScriptComponent"})");
    ASSERT_TRUE(queryRes.status.Ok());
    rapidjson::Document queryDoc;
    ASSERT_TRUE(ParseJson(queryRes.contentJson, queryDoc));
    EXPECT_EQ(queryDoc["count"].GetUint64(), 1u);

    // 3. Edit TransformComponent::translation.x (dotted path) and ScriptComponent::className (persistent data).
    const std::string setTransArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"TransformComponent","property":"translation.x","value":42.5})";
    const auto setTransRes = CallToolSync("component_set_property", setTransArgs);
    ASSERT_TRUE(setTransRes.status.Ok()) << setTransRes.status.message;

    auto *actor = world->GetActorByUuid(Uuid::CreateFromString(actorUuid));
    ASSERT_NE(actor, nullptr);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 42.5f);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().y, 2.0f);

    const std::string setScriptArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ScriptComponent","property":"className","value":"HeroController"})";
    const auto setScriptRes = CallToolSync("component_set_property", setScriptArgs);
    ASSERT_TRUE(setScriptRes.status.Ok()) << setScriptRes.status.message;
    EXPECT_EQ(actor->GetComponent<script::ScriptComponent>()->GetData().className, "HeroController");

    // Read back via component_get_property.
    const std::string getScriptArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ScriptComponent","property":"className"})";
    const auto getScriptRes = CallToolSync("component_get_property", getScriptArgs);
    ASSERT_TRUE(getScriptRes.status.Ok());
    rapidjson::Document getScriptDoc;
    ASSERT_TRUE(ParseJson(getScriptRes.contentJson, getScriptDoc));
    EXPECT_STREQ(getScriptDoc["value"].GetString(), "HeroController");

    // 4. Undo reverts ScriptComponent::className, then TransformComponent::translation.x, and Redo restores them.
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_EQ(actor->GetComponent<script::ScriptComponent>()->GetData().className, "");

    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 1.0f);

    ASSERT_TRUE(CallToolSync("editor_redo").status.Ok());
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 42.5f);

    // 5. Delete actor and undo delete restores the exact actor UUID.
    const auto delRes = CallToolSync("actor_delete", std::string(R"({"uuid":")") + actorUuid + R"("})");
    ASSERT_TRUE(delRes.status.Ok()) << delRes.status.message;
    EXPECT_EQ(world->GetActorByUuid(Uuid::CreateFromString(actorUuid)), nullptr);

    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_NE(world->GetActorByUuid(Uuid::CreateFromString(actorUuid)), nullptr);

    // 6. Audit logs were captured by LogService and queryable via logs_query.
    const auto logRes = CallToolSync("logs_query", R"({"tag":"McpAudit","limit":50})");
    ASSERT_TRUE(logRes.status.Ok());
    rapidjson::Document logDoc;
    ASSERT_TRUE(ParseJson(logRes.contentJson, logDoc));
    EXPECT_GE(logDoc["count"].GetUint64(), 4u);

    provider.Unregister(*reg);
    reg->SetResourceNotifier({});
    EditorHostServiceRegistry::Get()->ClearServices();
    logService.Uninstall();
    EditorCore::GetCommandService().Clear();
    EditorWorldContext::Get()->Clear();
}

TEST(McpEditorTest, PieGuardsRejectEditMutationsAndWorldSaveWorksWhenEditing)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    WorldPtr editWorld(World::CreateWorld());
    editWorld->Init();
    auto *existingActor = editWorld->CreateActor("StaticActor");
    ASSERT_NE(existingActor, nullptr);
    EditorWorldContext::Get()->SetWorld(editWorld.Get(), true);
    EditorCore::GetCommandService().Clear();

    PlaySession playSession;
    playSession.SetWorldFactory([]() -> WorldPtr {
        WorldPtr runtimeWorld(World::CreateWorld());
        runtimeWorld->Init();
        return runtimeWorld;
    });

    int                   saveCount = 0;
    EditorHostServices services;
    services.playSession = &playSession;
    services.saveWorld   = [&](std::string &) {
        ++saveCount;
        return true;
    };
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // Enter Play-In-Editor.
    const auto playRes = CallToolSync("pie_control", R"({"action":"play"})");
    ASSERT_TRUE(playRes.status.Ok()) << playRes.status.message;
    EXPECT_EQ(playSession.GetState(), PlayState::Playing);

    // Edit world mutations and save must be rejected with CONFLICT_STATE during PIE.
    EXPECT_EQ(CallToolSync("actor_create", R"({"name":"BlockedDuringPie"})").status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(CallToolSync("editor_undo").status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(CallToolSync("world_save").status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(editWorld->GetActors().size(), 1u);

    // Pause still guards the edit world.
    ASSERT_TRUE(CallToolSync("pie_control", R"({"action":"pause"})").status.Ok());
    EXPECT_EQ(playSession.GetState(), PlayState::Paused);
    EXPECT_EQ(CallToolSync("actor_create", R"({"name":"BlockedWhilePaused"})").status.code, McpErrorCode::CONFLICT_STATE);

    // Stop PIE restores editing and world_save succeeds.
    ASSERT_TRUE(CallToolSync("pie_control", R"({"action":"stop"})").status.Ok());
    EXPECT_EQ(playSession.GetState(), PlayState::Editing);
    ASSERT_TRUE(CallToolSync("world_save").status.Ok());
    EXPECT_EQ(saveCount, 1);

    // Deterministic step from Editing advances time and pauses; invalid bounds are rejected.
    EXPECT_EQ(CallToolSync("pie_control", R"({"action":"step","seconds":0.0})").status.code, McpErrorCode::INVALID_REQUEST);
    EXPECT_EQ(CallToolSync("pie_control", R"({"action":"step","seconds":15.0})").status.code, McpErrorCode::INVALID_REQUEST);
    EXPECT_EQ(CallToolSync("pie_control", R"({"action":"step","seconds":5.0,"fixedDt":0.004167})").status.code,
              McpErrorCode::INVALID_REQUEST);
    const auto stepRes = CallToolSync("pie_control", R"({"action":"step","seconds":0.5,"fixedDt":0.1})");
    ASSERT_TRUE(stepRes.status.Ok()) << stepRes.status.message;
    EXPECT_EQ(playSession.GetState(), PlayState::Paused);
    EXPECT_NEAR(playSession.GetTime(), 0.5f, 1e-4f);
    ASSERT_TRUE(CallToolSync("pie_control", R"({"action":"stop"})").status.Ok());

    // Async host stepPlaySession callback completes and cancels safely on teardown.
    EditorPlayStepDone capturedStepDone;
    services.stepPlaySession = [&](float seconds, float fixedDt, EditorPlayStepDone cb) {
        if (!playSession.Step(seconds, fixedDt)) {
            return false;
        }
        capturedStepDone = std::move(cb);
        return true;
    };
    EditorHostServiceRegistry::Get()->BindServices(services);
    bool          asyncFinished = false;
    McpToolResult asyncResult;
    McpToolDesc    stepDesc;
    McpToolHandler stepHandler;
    ASSERT_TRUE(reg->FindTool("pie_control", stepDesc, stepHandler));
    stepHandler(McpToolInvocation{77, "pie_control", R"({"action":"step","seconds":0.25,"fixedDt":0.05})", McpPermissionTier::EDITOR_SAFE},
                [&](McpToolResult r) {
                    asyncResult   = std::move(r);
                    asyncFinished = true;
                });
    ASSERT_FALSE(asyncFinished);
    ASSERT_TRUE(static_cast<bool>(capturedStepDone));
    capturedStepDone(true, {});
    ASSERT_TRUE(asyncFinished);
    ASSERT_TRUE(asyncResult.status.Ok()) << asyncResult.status.message;
    EXPECT_EQ(playSession.GetState(), PlayState::Paused);
    EXPECT_NEAR(playSession.GetTime(), 0.25f, 1e-4f);
    ASSERT_TRUE(CallToolSync("pie_control", R"({"action":"stop"})").status.Ok());

    provider.Unregister(*reg);
    reg->SetResourceNotifier({});
    EditorHostServiceRegistry::Get()->ClearServices();
    EditorWorldContext::Get()->Clear();
}

TEST(McpEditorTest, ContainerPropertyRoundTripAndStaleWorldUndoSafety)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    WorldPtr worldA(World::CreateWorld());
    worldA->Init();
    EditorWorldContext::Get()->SetWorld(worldA.Get(), true);
    EditorCore::GetCommandService().Clear();

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    const auto createRes = CallToolSync(
        "actor_create", R"({"name":"Bag","components":["ContainerTestComponent"]})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string actorUuid = createDoc["uuid"].GetString();

    // Mutate vector, optional, and map properties via JSON -> Any conversion + Undo/Redo.
    const std::string setScoresArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ContainerTestComponent","property":"scores","value":[10,20,30]})";
    ASSERT_TRUE(CallToolSync("component_set_property", setScoresArgs).status.Ok());

    const std::string setOptArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ContainerTestComponent","property":"subtitle","value":"hello"})";
    ASSERT_TRUE(CallToolSync("component_set_property", setOptArgs).status.Ok());

    const std::string setMapArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ContainerTestComponent","property":"weights","value":{"a":3,"b":7}})";
    ASSERT_TRUE(CallToolSync("component_set_property", setMapArgs).status.Ok());

    auto *actor = worldA->GetActorByUuid(Uuid::CreateFromString(actorUuid));
    ASSERT_NE(actor, nullptr);
    const auto &data = actor->GetComponent<ContainerTestComponent>()->GetData();
    ASSERT_EQ(data.scores.size(), 3u);
    EXPECT_EQ(data.scores[2], 30);
    ASSERT_TRUE(data.subtitle.has_value());
    EXPECT_EQ(*data.subtitle, "hello");
    EXPECT_EQ(data.weights.at("b"), 7);

    // Undo map edit reverts weights cleanly.
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_TRUE(actor->GetComponent<ContainerTestComponent>()->GetData().weights.empty());

    // Replace worldA with a brand-new worldB and drop worldA; Undo must fail safely with no UAF.
    WorldPtr worldB(World::CreateWorld());
    worldB->Init();
    EditorWorldContext::Get()->SetWorld(worldB.Get(), true);
    worldA = nullptr;

    const auto staleUndoRes = CallToolSync("editor_undo");
    ASSERT_TRUE(staleUndoRes.status.Ok());
    rapidjson::Document staleUndoDoc;
    ASSERT_TRUE(ParseJson(staleUndoRes.contentJson, staleUndoDoc));
    EXPECT_FALSE(staleUndoDoc["undone"].GetBool());

    provider.Unregister(*reg);
    EditorCore::GetCommandService().Clear();
    EditorWorldContext::Get()->Clear();
}

TEST(McpEditorTest, AssetsProfilerCameraAndAsyncViewportCaptureCancellation)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    FrameProfilerModel profiler;
    FrameProfilerSample sample;
    sample.sequence        = 10;
    sample.frameIntervalMs = 16.0;
    sample.totalCpuMs      = 4.2;
    sample.gpuTotalMs      = 6.5;
    sample.gpuProfileAvailable = true;
    sample.drawCalls       = 128;
    sample.livePasses      = 9;
    sample.gpuPasses.push_back({"ShadowPass", 1.8});
    profiler.PushSample(sample);

    ViewportManager vpManager;
    vpManager.Create(ViewportPresets::EditorViewport("viewport"));
    EditorCamera camera;

    EditorViewportCaptureDone heldCaptureDone;
    bool                      holdNextCapture = false;

    EditorHostServices services;
    services.profilerModel   = &profiler;
    services.viewportManager = &vpManager;
    services.cameraResolver  = [&](std::string_view id) -> EditorCamera * {
        return id == "viewport" ? &camera : nullptr;
    };
    services.captureViewport = [&](std::string_view, uint32_t maxWidth, EditorViewportCaptureDone done) {
        if (holdNextCapture) {
            heldCaptureDone = std::move(done);
            return true;
        }
        done(true, "iVBORw0KGgo=", maxWidth, 720);
        return true;
    };
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. Asset search succeeds and writable-mount guard rejects read-only Engine mount mutation.
    const auto searchRes = CallToolSync("asset_search", R"({"limit":10})");
    ASSERT_TRUE(searchRes.status.Ok()) << searchRes.status.message;

    const auto cookAllRes = CallToolSync("asset_cook", R"({"all":true})");
    ASSERT_TRUE(cookAllRes.status.Ok()) << cookAllRes.status.message;

    const auto badMutRes = CallToolSync("asset_mutate", R"({"op":"move","from":"Engine/a.png","to":"Engine/b.png"})");
    EXPECT_EQ(badMutRes.status.code, McpErrorCode::CONFLICT_STATE);

    // 2. Profiler snapshot returns exact metrics.
    const auto profRes = CallToolSync("profiler_snapshot");
    ASSERT_TRUE(profRes.status.Ok());
    rapidjson::Document profDoc;
    ASSERT_TRUE(ParseJson(profRes.contentJson, profDoc));
    EXPECT_TRUE(profDoc["hasSamples"].GetBool());
    EXPECT_EQ(profDoc["drawCalls"].GetUint(), 128u);
    EXPECT_EQ(profDoc["livePasses"].GetUint(), 9u);
    ASSERT_EQ(profDoc["gpuPasses"].Size(), 1u);
    EXPECT_STREQ(profDoc["gpuPasses"][0]["label"].GetString(), "ShadowPass");

    // 3. Camera update mutates bound EditorCamera and enforces radian FOV / look-at semantics.
    const auto badFovRes = CallToolSync("viewport_set_camera",
                                        R"({"viewportId":"viewport","verticalFov":45.0})");
    EXPECT_EQ(badFovRes.status.code, McpErrorCode::INVALID_REQUEST);

    const auto bothFovRes = CallToolSync("viewport_set_camera",
                                         R"({"viewportId":"viewport","verticalFov":1.0,"verticalFovDeg":60.0})");
    EXPECT_EQ(bothFovRes.status.code, McpErrorCode::INVALID_REQUEST);

    const auto badOrbitRes = CallToolSync("viewport_set_camera",
                                          R"({"viewportId":"viewport","orbitDistance":0.0})");
    EXPECT_EQ(badOrbitRes.status.code, McpErrorCode::INVALID_REQUEST);

    const auto camRes = CallToolSync("viewport_set_camera",
                                     R"({"viewportId":"viewport","position":[5.0,6.0,7.0],"yaw":1.25,"pitch":-0.5,"verticalFovDeg":60.0})");
    ASSERT_TRUE(camRes.status.Ok()) << camRes.status.message;
    EXPECT_FLOAT_EQ(camera.position.x, 5.0f);
    EXPECT_FLOAT_EQ(camera.position.y, 6.0f);
    EXPECT_FLOAT_EQ(camera.position.z, 7.0f);
    EXPECT_FLOAT_EQ(camera.yaw, 1.25f);
    EXPECT_FLOAT_EQ(camera.pitch, -0.5f);
    EXPECT_NEAR(camera.verticalFov, 1.0471976f, 1e-4f);

    const auto lookAtRes = CallToolSync("viewport_set_camera",
                                        R"({"viewportId":"viewport","position":[0.0,1.0,4.0],"focusTarget":[0.0,1.0,0.0]})");
    ASSERT_TRUE(lookAtRes.status.Ok()) << lookAtRes.status.message;
    EXPECT_NEAR(camera.position.x, 0.0f, 1e-4f);
    EXPECT_NEAR(camera.position.y, 1.0f, 1e-4f);
    EXPECT_NEAR(camera.position.z, 4.0f, 1e-4f);
    EXPECT_NEAR(camera.yaw, 0.0f, 1e-4f);
    EXPECT_NEAR(camera.pitch, 0.0f, 1e-4f);
    EXPECT_NEAR(camera.orbitDistance, 4.0f, 1e-4f);

    // 4. Async viewport_capture succeeds with a standard MCP image content block + metadata block.
    const auto capRes = CallToolSync("viewport_capture", R"({"viewportId":"viewport","maxWidth":640})");
    ASSERT_TRUE(capRes.status.Ok()) << capRes.status.message;
    ASSERT_EQ(capRes.content.size(), 2u);
    EXPECT_EQ(capRes.content[0].kind, McpContentKind::IMAGE);
    EXPECT_EQ(capRes.content[0].mimeType, "image/png");
    EXPECT_EQ(capRes.content[0].textOrBase64, "iVBORw0KGgo=");
    EXPECT_EQ(capRes.content[1].kind, McpContentKind::TEXT);
    rapidjson::Document capDoc;
    ASSERT_TRUE(ParseJson(capRes.contentJson, capDoc));
    EXPECT_EQ(capDoc["width"].GetUint(), 640u);

    // 5. In-flight async viewport_capture is cancelled cleanly with CANCELLED on provider teardown.
    holdNextCapture = true;
    McpToolDesc    capDesc;
    McpToolHandler capHandler;
    ASSERT_TRUE(reg->FindTool("viewport_capture", capDesc, capHandler));
    McpToolInvocation capInv;
    capInv.toolName      = "viewport_capture";
    capInv.argumentsJson = R"({"viewportId":"viewport","maxWidth":640})";
    capInv.activeTier    = McpPermissionTier::READ_ONLY;

    std::atomic<int> completionCount{0};
    McpErrorCode     cancelledCode = McpErrorCode::OK;
    capHandler(capInv, [&](McpToolResult res) {
        cancelledCode = res.status.code;
        completionCount.fetch_add(1, std::memory_order_acq_rel);
    });
    EXPECT_EQ(completionCount.load(std::memory_order_acquire), 0);

    provider.Unregister(*reg);
    EXPECT_EQ(completionCount.load(std::memory_order_acquire), 1);
    EXPECT_EQ(cancelledCode, McpErrorCode::CANCELLED);

    // Late host callback after teardown must be a safe no-op.
    if (heldCaptureDone) {
        heldCaptureDone(true, "late", 640, 480);
    }
    EXPECT_EQ(completionCount.load(std::memory_order_acquire), 1);

    reg->SetResourceNotifier({});
    EditorHostServiceRegistry::Get()->ClearServices();
}

TEST(McpEditorTest, SceneAuthoringDiscoveryHierarchyDuplicateAndBatchUndo)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    WorldPtr world(World::CreateWorld());
    world->Init();
    EditorWorldContext::Get()->SetWorld(world.Get(), true);
    EditorCore::GetCommandService().Clear();

    EditorHostServices services;
    EditorHostServiceRegistry::Get()->BindServices(services);

    EditorActorCreation::Get()->RegisterCreation({
        "test.script_preset",
        "Test Script Preset",
        "Test",
        5,
        [](Actor &actor) {
            if (!actor.HasComponent<TransformComponent>()) {
                actor.AddComponent<TransformComponent>();
            }
            auto *sc = actor.AddComponent<script::ScriptComponent>();
            if (sc != nullptr) {
                sc->EditData([](script::ScriptComponentData &data) { data.className = "PresetController"; });
            }
            return sc != nullptr;
        },
    });

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. Discovery resources: actor-creators, component-types, world/subsystems.
    {
        const auto creatorsRes = ReadResourceSync("sky://editor/actor-creators");
        ASSERT_TRUE(creatorsRes.status.Ok()) << creatorsRes.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(creatorsRes.content, doc));
        bool foundPreset = false;
        for (const auto &item : doc["creators"].GetArray()) {
            if (std::string_view(item["id"].GetString()) == "test.script_preset") {
                foundPreset = true;
            }
        }
        EXPECT_TRUE(foundPreset);

        const auto compRes = ReadResourceSync("sky://editor/component-types");
        ASSERT_TRUE(compRes.status.Ok()) << compRes.status.message;
        rapidjson::Document compDoc;
        ASSERT_TRUE(ParseJson(compRes.content, compDoc));
        bool foundScriptComp = false;
        for (const auto &item : compDoc["components"].GetArray()) {
            if (std::string_view(item["name"].GetString()) == "ScriptComponent") {
                foundScriptComp = true;
            }
        }
        EXPECT_TRUE(foundScriptComp);

        const auto subRes = ReadResourceSync("sky://world/subsystems");
        ASSERT_TRUE(subRes.status.Ok()) << subRes.status.message;
        rapidjson::Document subDoc;
        ASSERT_TRUE(ParseJson(subRes.content, subDoc));
        ASSERT_TRUE(subDoc.HasMember("attached") && subDoc["attached"].IsArray());
        ASSERT_TRUE(subDoc.HasMember("registered") && subDoc["registered"].IsArray());
    }

    // 2. actor_create with creatorId applies preset and preserves explicit name/translation.
    const auto presetRes = CallToolSync(
        "actor_create",
        R"({"name":"PresetHero","creatorId":"test.script_preset","translation":[2.0,3.0,4.0]})");
    ASSERT_TRUE(presetRes.status.Ok()) << presetRes.status.message;
    rapidjson::Document presetDoc;
    ASSERT_TRUE(ParseJson(presetRes.contentJson, presetDoc));
    const std::string heroIdStr = presetDoc["uuid"].GetString();
    auto             *hero      = world->GetActorByUuid(Uuid::CreateFromString(heroIdStr));
    ASSERT_NE(hero, nullptr);
    ASSERT_NE(hero->GetComponent<script::ScriptComponent>(), nullptr);
    EXPECT_EQ(hero->GetComponent<script::ScriptComponent>()->GetData().className, "PresetController");

    // 3. actor_add_component, edit persistent property, actor_remove_component, and Undo restores data.
    ASSERT_TRUE(CallToolSync("actor_add_component",
                             std::string(R"({"actorUuid":")") + heroIdStr + R"(","componentType":"ContainerTestComponent"})")
                    .status.Ok());
    ASSERT_NE(hero->GetComponent<ContainerTestComponent>(), nullptr);

    ASSERT_TRUE(CallToolSync("component_set_property",
                             std::string(R"({"actorUuid":")") + heroIdStr +
                                 R"(","componentType":"ContainerTestComponent","property":"scores","value":[7,8,9]})")
                    .status.Ok());

    ASSERT_TRUE(CallToolSync("actor_remove_component",
                             std::string(R"({"actorUuid":")") + heroIdStr + R"(","componentType":"ContainerTestComponent"})")
                    .status.Ok());
    EXPECT_EQ(hero->GetComponent<ContainerTestComponent>(), nullptr);

    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    ASSERT_NE(hero->GetComponent<ContainerTestComponent>(), nullptr);
    EXPECT_EQ(hero->GetComponent<ContainerTestComponent>()->GetData().scores.size(), 3u);

    // 4. actor_duplicate clones components/data with translation offset.
    const auto dupRes = CallToolSync("actor_duplicate",
                                     std::string(R"({"actorUuid":")") + heroIdStr + R"(","name":"HeroClone","offset":[10.0,0.0,0.0]})");
    ASSERT_TRUE(dupRes.status.Ok()) << dupRes.status.message;
    rapidjson::Document dupDoc;
    ASSERT_TRUE(ParseJson(dupRes.contentJson, dupDoc));
    const std::string cloneIdStr = dupDoc["uuid"].GetString();
    auto             *clone      = world->GetActorByUuid(Uuid::CreateFromString(cloneIdStr));
    ASSERT_NE(clone, nullptr);
    EXPECT_EQ(clone->GetName(), "HeroClone");
    EXPECT_FLOAT_EQ(clone->GetComponent<TransformComponent>()->GetLocalTranslation().x, 12.0f);
    ASSERT_NE(clone->GetComponent<script::ScriptComponent>(), nullptr);
    EXPECT_EQ(clone->GetComponent<script::ScriptComponent>()->GetData().className, "PresetController");

    // 5. actor_set_parent + cycle detection + Undo.
    ASSERT_TRUE(CallToolSync("actor_set_parent",
                             std::string(R"({"actorUuid":")") + cloneIdStr + R"(","parentUuid":")" + heroIdStr + R"("})")
                    .status.Ok());
    ASSERT_NE(clone->GetComponent<TransformComponent>()->GetParent(), nullptr);
    EXPECT_EQ(clone->GetComponent<TransformComponent>()->GetParent()->GetActor(), hero);

    // Attempting to parent hero under its own child clone must be rejected as cycle.
    const auto cycleRes = CallToolSync("actor_set_parent",
                                       std::string(R"({"actorUuid":")") + heroIdStr + R"(","parentUuid":")" + cloneIdStr + R"("})");
    EXPECT_EQ(cycleRes.status.code, McpErrorCode::INVALID_REQUEST);

    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_EQ(clone->GetComponent<TransformComponent>()->GetParent(), nullptr);

    // 6. scene_batch_edit with $ref aliases: atomic single-step Undo/Redo + rollback on mid-batch failure.
    const size_t   countBeforeBatch = world->GetActors().size();
    const uint32_t undoBeforeBatch  = EditorCore::GetCommandService().GetUndoCount();

    const auto badBatch = CallToolSync("scene_batch_edit", R"({
      "ops": [
        { "op": "actor_create", "alias": "tmp", "name": "RolledBackActor" },
        { "op": "actor_add_component", "actorUuid": "$ref:tmp", "componentType": "NonExistentComponent" }
      ]
    })");
    EXPECT_EQ(badBatch.status.code, McpErrorCode::NOT_FOUND);
    EXPECT_EQ(world->GetActors().size(), countBeforeBatch);
    EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), undoBeforeBatch);

    const auto goodBatch = CallToolSync("scene_batch_edit", R"({
      "label": "BuildRoomCluster",
      "ops": [
        { "op": "actor_create", "alias": "room", "name": "RoomRoot", "translation": [5.0, 0.0, 0.0] },
        { "op": "actor_create", "alias": "prop", "name": "TableProp", "parentUuid": "$ref:room", "translation": [0.0, 1.0, 0.0], "components": ["ScriptComponent"] },
        { "op": "component_set_property", "actorUuid": "$ref:prop", "componentType": "ScriptComponent", "property": "className", "value": "TableLogic" }
      ]
    })");
    ASSERT_TRUE(goodBatch.status.Ok()) << goodBatch.status.message;
    rapidjson::Document batchDoc;
    ASSERT_TRUE(ParseJson(goodBatch.contentJson, batchDoc));
    EXPECT_EQ(batchDoc["applied"].GetUint64(), 3u);
    const std::string roomUuid = batchDoc["aliases"]["room"].GetString();
    const std::string propUuid = batchDoc["aliases"]["prop"].GetString();
    auto             *propActor = world->GetActorByUuid(Uuid::CreateFromString(propUuid));
    ASSERT_NE(propActor, nullptr);
    ASSERT_NE(propActor->GetComponent<TransformComponent>()->GetParent(), nullptr);
    EXPECT_EQ(propActor->GetComponent<TransformComponent>()->GetParent()->GetActor()->GetUuid().ToString(), roomUuid);
    EXPECT_EQ(propActor->GetComponent<script::ScriptComponent>()->GetData().className, "TableLogic");

    // One undo removes the entire batch; one redo brings both actors and property back.
    EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), undoBeforeBatch + 1u);
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_EQ(world->GetActors().size(), countBeforeBatch);
    ASSERT_TRUE(CallToolSync("editor_redo").status.Ok());
    EXPECT_EQ(world->GetActors().size(), countBeforeBatch + 2u);
    ASSERT_NE(world->GetActorByUuid(Uuid::CreateFromString(propUuid)), nullptr);

    EditorActorCreation::Get()->UnRegisterCreation("test.script_preset");
    provider.Unregister(*reg);
    EditorWorldContext::Get()->Clear();
    EditorHostServiceRegistry::Get()->ClearServices();
}

TEST(McpEditorTest, SceneDocumentLayeredAuthoringUndoAndReadOnlyGuard)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    TestLayeredSceneDocument sceneDoc("scene.world");
    // Mirrors real SandboxModule layered scene binding: AllowsDirectWorldEditing() == false, so EditorWorldContext::IsEditable() is false.
    EditorWorldContext::Get()->SetWorld(sceneDoc.GetWorld(), false);
    EditorCore::GetCommandService().Clear();

    int                beforeEditCalls = 0;
    int                afterEditCalls  = 0;
    EditorHostServices services;
    services.getSceneDocument = [&]() -> SceneDocument * { return &sceneDoc; };
    services.beforeSceneEdit  = [&]() { ++beforeEditCalls; };
    services.afterSceneEdit   = [&](bool) { ++afterEditCalls; };
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. sky://editor/state reports editable=true and sceneMode=SceneDocument despite EditorWorldContext::IsEditable()==false.
    {
        const auto stateRes = ReadResourceSync("sky://editor/state");
        ASSERT_TRUE(stateRes.status.Ok()) << stateRes.status.message;
        rapidjson::Document stDoc;
        ASSERT_TRUE(ParseJson(stateRes.content, stDoc));
        EXPECT_TRUE(stDoc["hasSceneDocument"].GetBool());
        EXPECT_STREQ(stDoc["sceneMode"].GetString(), "SceneDocument");
        EXPECT_TRUE(stDoc["editable"].GetBool());
        EXPECT_STREQ(stDoc["activeEditLayer"].GetString(), "scene.world");
    }

    // 2. sky://scene/layers + scene_layer_manage (add_sublayer, set_active, save_active, reload_external).
    {
        const auto addRes = CallToolSync("scene_layer_manage", R"({"op":"add_sublayer","path":"agent.usda"})");
        ASSERT_TRUE(addRes.status.Ok()) << addRes.status.message;
        const auto setRes = CallToolSync("scene_layer_manage", R"({"op":"set_active","path":"agent.usda"})");
        ASSERT_TRUE(setRes.status.Ok()) << setRes.status.message;

        const auto layersRes = ReadResourceSync("sky://scene/layers");
        ASSERT_TRUE(layersRes.status.Ok());
        rapidjson::Document lDoc;
        ASSERT_TRUE(ParseJson(layersRes.content, lDoc));
        EXPECT_STREQ(lDoc["activeEditLayer"].GetString(), "agent.usda");
        EXPECT_EQ(lDoc["layers"].Size(), 2u);
    }

    // 3. sky://editor/actor-creators surfaces SceneDocument::GetCreationTypes().
    {
        const auto crRes = ReadResourceSync("sky://editor/actor-creators");
        ASSERT_TRUE(crRes.status.Ok());
        rapidjson::Document crDoc;
        ASSERT_TRUE(ParseJson(crRes.content, crDoc));
        ASSERT_EQ(crDoc["count"].GetUint64(), 2u);
        EXPECT_STREQ(crDoc["creators"][0]["source"].GetString(), "sceneDocument");
    }

    // 4. actor_create + actor_rename + component_set_property + clearOpinion route through SceneDocument & IEditorPropertySource.
    const auto badCreatorRes = CallToolSync("actor_create", R"({"name":"BadCreator","creatorId":"unknown.creator"})");
    EXPECT_EQ(badCreatorRes.status.code, McpErrorCode::NOT_FOUND);
    EXPECT_NE(badCreatorRes.status.message.find("usd.scripted"), std::string::npos);

    const auto createRes = CallToolSync(
        "actor_create",
        R"({"name":"UsdHero","creatorId":"usd.scripted","translation":[3.0,4.0,5.0]})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string heroIdStr = createDoc["uuid"].GetString();
    EXPECT_GT(sceneDoc.structureCallCount, 0);
    EXPECT_GT(beforeEditCalls, 0);
    EXPECT_GT(afterEditCalls, 0);

    const auto renameRes = CallToolSync("actor_rename",
                                        std::string(R"({"actorUuid":")") + heroIdStr + R"(","name":"UsdHeroRenamed"})");
    ASSERT_TRUE(renameRes.status.Ok()) << renameRes.status.message;
    EXPECT_EQ(sceneDoc.GetWorld()->GetActorByUuid(Uuid::CreateFromString(heroIdStr))->GetName(), "UsdHeroRenamed");

    // Set ScriptComponent.className via IEditorPropertySource::MakeEditCommand, then clearOpinion restores fallback!
    ASSERT_TRUE(CallToolSync("component_set_property",
                             std::string(R"({"actorUuid":")") + heroIdStr +
                                 R"(","componentType":"ScriptComponent","property":"className","value":"AgentBrain"})")
                    .status.Ok());
    EXPECT_EQ(sceneDoc.propertyEditCallCount, 1);
    EXPECT_EQ(sceneDoc.GetWorld()->GetActorByUuid(Uuid::CreateFromString(heroIdStr))
                  ->GetComponent<script::ScriptComponent>()
                  ->GetData()
                  .className,
              "AgentBrain");

    const auto clearRes = CallToolSync("component_set_property",
                                       std::string(R"({"actorUuid":")") + heroIdStr +
                                           R"(","componentType":"ScriptComponent","property":"className","clearOpinion":true})");
    ASSERT_TRUE(clearRes.status.Ok()) << clearRes.status.message;
    EXPECT_EQ(sceneDoc.clearOpinionCallCount, 1);
    EXPECT_EQ(sceneDoc.GetWorld()->GetActorByUuid(Uuid::CreateFromString(heroIdStr))
                  ->GetComponent<script::ScriptComponent>()
                  ->GetData()
                  .className,
              "UsdPreset");

    // 5. world_subsystem_set_enabled routes via MakeSubSystemEnabledCommand and is undoable.
    const auto subRes = CallToolSync("world_subsystem_set_enabled", R"({"name":"Script","enabled":true})");
    ASSERT_TRUE(subRes.status.Ok()) << subRes.status.message;
    bool subEnabled = false;
    sceneDoc.IsSubSystemEnabled("Script", subEnabled);
    EXPECT_TRUE(subEnabled);
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    sceneDoc.IsSubSystemEnabled("Script", subEnabled);
    EXPECT_FALSE(subEnabled);

    // 5b. actor_duplicate with explicit name enforces rename even when SceneDocument auto-names DUPLICATE_SUBTREE.
    {
        const auto dupRes = CallToolSync(
            "actor_duplicate",
            std::string(R"({"actorUuid":")") + heroIdStr + R"(","name":"UsdHeroCustomCopy","offset":[5.0,0.0,0.0]})");
        ASSERT_TRUE(dupRes.status.Ok()) << dupRes.status.message;
        rapidjson::Document dupDoc;
        ASSERT_TRUE(ParseJson(dupRes.contentJson, dupDoc));
        const Uuid dupId = Uuid::CreateFromString(dupDoc["uuid"].GetString());
        auto      *dupA  = sceneDoc.GetWorld()->GetActorByUuid(dupId);
        ASSERT_NE(dupA, nullptr);
        EXPECT_EQ(dupA->GetName(), "UsdHeroCustomCopy");
        EXPECT_FLOAT_EQ(dupA->GetComponent<TransformComponent>()->GetLocalTranslation().x, 8.0f);
        // Single Undo removes the duplicated actor cleanly.
        ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
        EXPECT_EQ(sceneDoc.GetWorld()->GetActorByUuid(dupId), nullptr);
    }

    // 6. scene_batch_edit atomic $ref + single-step Undo/Redo through SceneDocument (including actor_delete with canonical actorUuid).
    const auto batchRes = CallToolSync("scene_batch_edit", R"({
      "ops": [
        { "op": "actor_create", "alias": "root", "name": "UsdRoom" },
        { "op": "actor_create", "alias": "child", "name": "UsdProp", "parentUuid": "$ref:root", "components": ["ContainerTestComponent"] },
        { "op": "actor_rename", "actorUuid": "$ref:child", "name": "UsdPropFinal" },
        { "op": "actor_create", "alias": "temp", "name": "UsdTemp" },
        { "op": "actor_delete", "actorUuid": "$ref:temp" }
      ]
    })");
    ASSERT_TRUE(batchRes.status.Ok()) << batchRes.status.message;
    EXPECT_GT(sceneDoc.componentCallCount, 0);
    const size_t afterBatchCount = sceneDoc.GetWorld()->GetActors().size();
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_EQ(sceneDoc.GetWorld()->GetActors().size(), afterBatchCount - 2u);
    ASSERT_TRUE(CallToolSync("editor_redo").status.Ok());
    EXPECT_EQ(sceneDoc.GetWorld()->GetActors().size(), afterBatchCount);

    // Standalone actor_delete accepts canonical actorUuid and rejects mismatched actorUuid/uuid.
    {
        const auto tmpCreate = CallToolSync("actor_create", R"({"name":"DeleteByActorUuid"})");
        ASSERT_TRUE(tmpCreate.status.Ok()) << tmpCreate.status.message;
        rapidjson::Document tmpDoc;
        ASSERT_TRUE(ParseJson(tmpCreate.contentJson, tmpDoc));
        const std::string tmpId = tmpDoc["uuid"].GetString();
        const auto        mismatchDel =
            CallToolSync("actor_delete", std::string(R"({"actorUuid":")") + tmpId + R"(","uuid":")" + Uuid::Create().ToString() + R"("})");
        EXPECT_EQ(mismatchDel.status.code, McpErrorCode::INVALID_REQUEST);
        const auto okDel = CallToolSync("actor_delete", std::string(R"({"actorUuid":")") + tmpId + R"("})");
        ASSERT_TRUE(okDel.status.Ok()) << okDel.status.message;
    }

    // 7. world_save falls back cleanly to SceneDocument::SaveActiveLayer() when saveWorld callback is unbound.
    ASSERT_TRUE(CallToolSync("world_save").status.Ok());
    EXPECT_EQ(sceneDoc.saveCount, 1);

    // 8. Read-only SceneDocument (like legacy .world) rejects all mutations with exact readOnlyReason.
    sceneDoc.readOnly       = true;
    sceneDoc.readOnlyReason = "legacy .world files are read-only";
    const auto roCreate     = CallToolSync("actor_create", R"({"name":"Blocked"})");
    EXPECT_EQ(roCreate.status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_NE(roCreate.status.message.find("legacy .world"), std::string::npos);
    EXPECT_EQ(CallToolSync("actor_rename", std::string(R"({"actorUuid":")") + heroIdStr + R"(","name":"Nope"})").status.code,
              McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(CallToolSync("world_save").status.code, McpErrorCode::CONFLICT_STATE);

    provider.Unregister(*reg);
    EditorCore::GetCommandService().Clear();
    EditorWorldContext::Get()->Clear();
    EditorHostServiceRegistry::Get()->ClearServices();
}

TEST(McpEditorTest, AssetCookWaitResolvesAndCancelsAndDomainDecouplingHolds)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // Verify McpEditorProvider stays strictly Aurora-free: model/material tools are owned by AuroraMcpProvider.
    McpToolDesc    tmpDesc;
    McpToolHandler tmpHandler;
    EXPECT_FALSE(reg->FindTool("model_create_procedural", tmpDesc, tmpHandler));
    EXPECT_FALSE(reg->FindTool("material_create_instance", tmpDesc, tmpHandler));
    EXPECT_FALSE(reg->FindTool("material_inspect", tmpDesc, tmpHandler));

    // Unknown UUID must fail immediately with NOT_FOUND rather than hanging forever.
    {
        const auto unknownCook =
            CallToolSync("asset_cook", std::string(R"({"uuid":")") + Uuid::Create().ToString() + R"(","wait":true})");
        EXPECT_EQ(unknownCook.status.code, McpErrorCode::NOT_FOUND);
    }

    // asset_cook(wait: true) resolves asynchronously on OnBuildFinished + FlushRefresh, does not return stale Ready,
    // and cancels cleanly on teardown.
    McpToolDesc    cookDesc;
    McpToolHandler cookHandler;
    ASSERT_TRUE(reg->FindTool("asset_cook", cookDesc, cookHandler));
    EXPECT_EQ(cookDesc.requiredTier, McpPermissionTier::EDITOR_SAFE);

    // asset_cook(all: true) remains gated at ASSET_AND_CONSOLE even though single-asset cook wait is EDITOR_SAFE.
    {
        McpToolInvocation allInv;
        allInv.toolName      = "asset_cook";
        allInv.argumentsJson = R"({"all":true})";
        allInv.activeTier    = McpPermissionTier::EDITOR_SAFE;
        McpToolResult allRes;
        cookHandler(allInv, [&](McpToolResult res) { allRes = std::move(res); });
        EXPECT_EQ(allRes.status.code, McpErrorCode::FORBIDDEN_TIER);
    }

    const Uuid cookId = Uuid::Create();
    EditorAssetCatalog::Get()->BeginCook(cookId, {"common"});

    McpToolInvocation inv;
    inv.toolName      = "asset_cook";
    inv.argumentsJson = std::string(R"({"uuid":")") + cookId.ToString() + R"(","wait":true})";
    inv.activeTier    = McpPermissionTier::EDITOR_SAFE;

    McpToolResult    waitedRes;
    std::atomic<int> doneCount{0};
    cookHandler(inv, [&](McpToolResult res) {
        waitedRes = std::move(res);
        doneCount.fetch_add(1, std::memory_order_acq_rel);
    });
    EXPECT_EQ(doneCount.load(std::memory_order_acquire), 0);

    EditorAssetCatalog::Get()->OnBuildFinished(cookId, "common", true, "");
    EditorAssetCatalog::Get()->FlushRefresh();
    EXPECT_EQ(doneCount.load(std::memory_order_acquire), 1);
    ASSERT_TRUE(waitedRes.status.Ok()) << waitedRes.status.message;
    rapidjson::Document wDoc;
    ASSERT_TRUE(ParseJson(waitedRes.contentJson, wDoc));
    EXPECT_STREQ(wDoc["cookState"].GetString(), "Ready");

    // Re-cooking an already-Ready asset must NOT resolve immediately on the stale Ready state before revision advances.
    {
        const std::filesystem::path tmpDir =
            std::filesystem::temp_directory_path() / ("sky_mcp_cook_stale_" + Uuid::Create().ToString());
        std::filesystem::create_directories(tmpDir);
        auto         *db            = AssetDataBase::Get();
        const auto    prevWorkspace = db->GetWorkSpaceFs();
        FileSystemPtr wsFs          = new NativeFileSystem(tmpDir);
        db->SetWorkSpaceFs(wsFs);
        {
            std::ofstream f(tmpDir / "item.txt", std::ios::binary | std::ios::trunc);
            f << "v1";
        }
        auto src = db->RegisterAsset(FilePath("item.txt"), false);
        ASSERT_NE(src, nullptr);
        EditorAssetCatalog::Get()->Refresh();
        EditorAssetCatalog::Get()->OnBuildFinished(src->uuid, "common", true, "");
        EditorAssetCatalog::Get()->FlushRefresh();
        ASSERT_EQ(EditorAssetCatalog::Get()->GetCookState(src->uuid), AssetCookState::Ready);

        McpToolInvocation reInv;
        reInv.toolName      = "asset_cook";
        reInv.argumentsJson = std::string(R"({"uuid":")") + src->uuid.ToString() + R"(","wait":true})";
        reInv.activeTier    = McpPermissionTier::ASSET_AND_CONSOLE;

        McpToolResult    reRes;
        std::atomic<int> reDone{0};
        cookHandler(reInv, [&](McpToolResult res) {
            reRes = std::move(res);
            reDone.fetch_add(1, std::memory_order_acq_rel);
        });
        // Must still be waiting because Drain()/BeginCook/OnBuildFinished hasn't run yet.
        EXPECT_EQ(reDone.load(std::memory_order_acquire), 0);

        EditorAssetCatalog::Get()->BeginCook(src->uuid, {"common"});
        EditorAssetCatalog::Get()->OnBuildFinished(src->uuid, "common", false, "syntax error");
        EditorAssetCatalog::Get()->FlushRefresh();
        EXPECT_EQ(reDone.load(std::memory_order_acquire), 1);
        ASSERT_TRUE(reRes.status.Ok());
        rapidjson::Document reDoc;
        ASSERT_TRUE(ParseJson(reRes.contentJson, reDoc));
        EXPECT_STREQ(reDoc["cookState"].GetString(), "Failed");

        // asset_search with empty type must query IEditorAssetCatalog::Gather("") and find registered assets.
        const auto allSearchRes = CallToolSync("asset_search", R"({"query":"item.txt"})");
        ASSERT_TRUE(allSearchRes.status.Ok()) << allSearchRes.status.message;
        rapidjson::Document searchDoc;
        ASSERT_TRUE(ParseJson(allSearchRes.contentJson, searchDoc));
        EXPECT_GE(searchDoc["count"].GetUint64(), 1u);

        db->SetWorkSpaceFs(prevWorkspace);
        EditorAssetCatalog::Get()->Refresh();
        std::error_code ec;
        std::filesystem::remove_all(tmpDir, ec);
    }

    // Second wait left in-flight is cancelled with CANCELLED on Unregister.
    const Uuid cancelId = Uuid::Create();
    EditorAssetCatalog::Get()->BeginCook(cancelId, {"common"});
    inv.argumentsJson = std::string(R"({"uuid":")") + cancelId.ToString() + R"(","wait":true})";
    McpErrorCode     cancelCode = McpErrorCode::OK;
    std::atomic<int> cancelCount{0};
    cookHandler(inv, [&](McpToolResult res) {
        cancelCode = res.status.code;
        cancelCount.fetch_add(1, std::memory_order_acq_rel);
    });
    EXPECT_EQ(cancelCount.load(std::memory_order_acquire), 0);

    provider.Unregister(*reg);
    EXPECT_EQ(cancelCount.load(std::memory_order_acquire), 1);
    EXPECT_EQ(cancelCode, McpErrorCode::CANCELLED);
}

TEST(McpEditorTest, WorldOpenAndCreateDelegateToHostAndEnforcePieGuard)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    EditorHostServiceRegistry::Get()->ClearServices();

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // Unbound host callbacks return UNSUPPORTED cleanly.
    EXPECT_EQ(CallToolSync("world_open", R"({"path":"scenes/main.usda"})").status.code, McpErrorCode::UNSUPPORTED);
    EXPECT_EQ(CallToolSync("world_create", R"({"path":"scenes/seed42.usda"})").status.code, McpErrorCode::UNSUPPORTED);

    PlaySession        play;
    std::string        openedPath;
    std::string        createdPath;
    EditorHostServices services;
    services.playSession = &play;
    services.openWorld   = [&](std::string_view p, std::string &err) -> bool {
        if (p == "scenes/missing.usda") {
            err = "scene not found";
            return false;
        }
        openedPath = std::string(p);
        return true;
    };
    services.createWorld = [&](std::string_view p, std::string &err) -> bool {
        if (p == "scenes/existing.usda") {
            err = "does not overwrite";
            return false;
        }
        createdPath = std::string(p);
        return true;
    };
    EditorHostServiceRegistry::Get()->BindServices(services);

    EXPECT_EQ(CallToolSync("world_open", R"({"path":""})").status.code, McpErrorCode::INVALID_REQUEST);
    EXPECT_EQ(CallToolSync("world_open", R"({"path":"scenes/missing.usda"})").status.code, McpErrorCode::INVALID_REQUEST);
    const auto openRes = CallToolSync("world_open", R"({"path":"scenes/street.usda"})");
    ASSERT_TRUE(openRes.status.Ok()) << openRes.status.message;
    EXPECT_EQ(openedPath, "scenes/street.usda");

    EXPECT_EQ(CallToolSync("world_create", R"({"path":"scenes/existing.usda"})").status.code, McpErrorCode::INVALID_REQUEST);
    const auto createRes = CallToolSync("world_create", R"({"path":"scenes/street_seed42.usda"})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    EXPECT_EQ(createdPath, "scenes/street_seed42.usda");

    // PIE active blocks scene switching and creation with CONFLICT_STATE.
    play.SetWorldFactory([]() -> WorldPtr { return World::CreateWorld(); });
    ASSERT_TRUE(play.Play());
    EXPECT_EQ(CallToolSync("world_open", R"({"path":"scenes/street.usda"})").status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(CallToolSync("world_create", R"({"path":"scenes/street_seed99.usda"})").status.code, McpErrorCode::CONFLICT_STATE);
    play.Stop();

    provider.Unregister(*reg);
    EditorHostServiceRegistry::Get()->ClearServices();
}

TEST(McpEditorTest, LayeredSceneDocumentRoutingUndoAndSave)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    namespace fs           = std::filesystem;
    const fs::path tempDir = fs::temp_directory_path() / ("sky_mcp_layered_" + Uuid::Create().ToString());
    std::error_code ec;
    fs::remove_all(tempDir, ec);
    fs::create_directories(tempDir, ec);
    const fs::path scenePath = tempDir / "Demo.world";

    std::unique_ptr<sky::scene::SceneStage> createdStage;
    ASSERT_TRUE(sky::scene::SceneStage::Create(scenePath.string(), createdStage, true))
        << "Failed to create layered scene";
    createdStage.reset();

    SceneDocumentOpenContext openCtx{};
    openCtx.projectDirectory = tempDir.string();
    openCtx.path             = scenePath.string();
    auto doc                 = std::make_shared<LayeredSceneDocument>(openCtx);
    ASSERT_TRUE(doc->Load()) << doc->GetLastError();
    ASSERT_NE(doc->GetWorld(), nullptr);

    EditorWorldContext::Get()->SetWorld(doc->GetWorld(), false);
    EditorCore::GetCommandService().Clear();

    EditorHostServices services;
    services.getSceneDocument = [&]() -> SceneDocument * { return doc.get(); };
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. sky://editor/state reports editable=true via getSceneDocument even when EditorWorldContext is projection-only.
    const auto stateRes = ReadResourceSync("sky://editor/state");
    ASSERT_TRUE(stateRes.status.Ok()) << stateRes.status.message;
    rapidjson::Document stateDoc;
    ASSERT_TRUE(ParseJson(stateRes.content, stateDoc));
    EXPECT_TRUE(stateDoc["hasWorld"].GetBool());
    EXPECT_TRUE(stateDoc["editable"].GetBool());

    // 2. actor_create routes through LayeredSceneDocument (incremental sync, no full rebuild).
    const uint64_t genBefore = doc->GetProjectionGeneration();
    const auto     createRes = CallToolSync(
        "actor_create",
        R"({"name":"McpLayeredHero","translation":[3.0,4.0,5.0],"components":["ContainerTestComponent"]})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    EXPECT_EQ(doc->GetProjectionGeneration(), genBefore);
    EXPECT_TRUE(doc->IsDirty());

    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string actorUuidStr = createDoc["uuid"].GetString();
    const Uuid        actorUuid    = Uuid::CreateFromString(actorUuidStr);
    auto             *actor        = doc->GetWorld()->GetActorByUuid(actorUuid);
    ASSERT_NE(actor, nullptr);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 3.0f);

    // 3. component_set_property routes through LayeredSceneDocument for Transform and persistent data.
    const auto setTransRes = CallToolSync(
        "component_set_property",
        std::string(R"({"actorUuid":")") + actorUuidStr +
            R"(","componentType":"TransformComponent","property":"translation.x","value":12.5})");
    ASSERT_TRUE(setTransRes.status.Ok()) << setTransRes.status.message;
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 12.5f);

    const auto setSubRes = CallToolSync(
        "component_set_property",
        std::string(R"({"actorUuid":")") + actorUuidStr +
            R"(","componentType":"ContainerTestComponent","property":"subtitle","value":"LayeredBot"})");
    ASSERT_TRUE(setSubRes.status.Ok()) << setSubRes.status.message;
    ASSERT_TRUE(actor->GetComponent<ContainerTestComponent>()->GetData().subtitle.has_value());
    EXPECT_EQ(*actor->GetComponent<ContainerTestComponent>()->GetData().subtitle, "LayeredBot");
    EXPECT_EQ(doc->GetProjectionGeneration(), genBefore);

    // 4. Undo reverts property edit and restores original value cleanly.
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_FALSE(actor->GetComponent<ContainerTestComponent>()->GetData().subtitle.has_value());
    ASSERT_TRUE(CallToolSync("editor_redo").status.Ok());
    ASSERT_TRUE(actor->GetComponent<ContainerTestComponent>()->GetData().subtitle.has_value());
    EXPECT_EQ(*actor->GetComponent<ContainerTestComponent>()->GetData().subtitle, "LayeredBot");

    // 5. Save persists changes to the edit-target sublayer and reloads identically.
    ASSERT_TRUE(doc->Save()) << doc->GetLastError();
    EXPECT_FALSE(doc->IsDirty());
    std::unique_ptr<sky::scene::SceneStage> reloaded;
    ASSERT_TRUE(sky::scene::SceneStage::Open(scenePath.string(), reloaded));
    const std::string reloadedPath = reloaded->FindPrimPathByUuid(actorUuid);
    ASSERT_FALSE(reloadedPath.empty());
    sky::scene::ComposedPrim reloadedPrim;
    ASSERT_TRUE(reloaded->ReadPrim(reloadedPath, reloadedPrim));
    EXPECT_EQ(reloadedPrim.name, "McpLayeredHero");
    EXPECT_FLOAT_EQ(reloadedPrim.transform.local.translation.x, 12.5f);

    // 6. actor_delete routes through LayeredSceneDocument and can be undone.
    const auto delRes = CallToolSync("actor_delete", std::string(R"({"uuid":")") + actorUuidStr + R"("})");
    ASSERT_TRUE(delRes.status.Ok()) << delRes.status.message;
    EXPECT_EQ(doc->GetWorld()->GetActorByUuid(actorUuid), nullptr);
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_NE(doc->GetWorld()->GetActorByUuid(actorUuid), nullptr);

    provider.Unregister(*reg);
    EditorHostServiceRegistry::Get()->ClearServices();
    EditorWorldContext::Get()->SetWorld(nullptr, false);
    doc.reset();
    fs::remove_all(tempDir, ec);
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new McpEditorTestEnvironment());
    return RUN_ALL_TESTS();
}
