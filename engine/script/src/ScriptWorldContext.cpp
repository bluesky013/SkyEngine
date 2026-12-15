//
// Created on 2026/12/15.
//

#include <script/ScriptWorldContext.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>
#include <script/ScriptReflectionBridge.h>
#include <script/ScriptValue.h>

#include <string>
#include <vector>

namespace sky::script {
namespace {

    std::vector<std::string_view> SplitPath(std::string_view path)
    {
        std::vector<std::string_view> parts;
        size_t                        start = 0;
        while (start <= path.size()) {
            const size_t dot = path.find('.', start);
            if (dot == std::string_view::npos) {
                if (start < path.size()) {
                    parts.push_back(path.substr(start));
                }
                break;
            }
            if (dot > start) {
                parts.push_back(path.substr(start, dot - start));
            }
            start = dot + 1;
        }
        return parts;
    }

    ScriptDiagnostic ResolveComponentObject(ComponentBase  *comp,
                                            std::string_view compTypeName,
                                            std::string_view topField,
                                            ScriptObject    &outRoot,
                                            bool            &outIsPersistent)
    {
        outIsPersistent = false;
        const auto *compNode = ScriptReflectionBridge::FindTypeNode(compTypeName);
        if (compNode != nullptr && compNode->members.find(topField) != compNode->members.end()) {
            outRoot = ScriptObject::BorrowMutable(comp, compNode->info);
            return ScriptDiagnostic::Success();
        }

        const auto *persistInfo = ComponentFactory::Get()->GetPersistentDataType(comp->GetTypeId());
        if (persistInfo != nullptr) {
            const auto *persistNode = ScriptReflectionBridge::FindTypeNode(persistInfo);
            if (persistNode != nullptr && persistNode->members.find(topField) != persistNode->members.end()) {
                void *dataPtr = comp->GetPersistentData();
                if (dataPtr == nullptr) {
                    return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "component persistent data is not mutable");
                }
                outRoot         = ScriptObject::BorrowMutable(dataPtr, persistInfo);
                outIsPersistent = true;
                return ScriptDiagnostic::Success();
            }
        }

        return ScriptDiagnostic::Error(ScriptErrorCode::MEMBER_NOT_FOUND,
                                       "field '" + std::string(topField) + "' not found on component '" +
                                           std::string(compTypeName) + "'");
    }

} // namespace

    void ScriptWorldRegistry::RegisterWorld(World *world)
    {
        if (world == nullptr) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        worlds[world->GetRuntimeId()] = world;
    }

    void ScriptWorldRegistry::UnregisterWorld(World *world)
    {
        if (world == nullptr) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  it = worlds.find(world->GetRuntimeId());
        if (it != worlds.end() && it->second == world) {
            worlds.erase(it);
        }
    }

    World *ScriptWorldRegistry::FindWorld(const Uuid &worldRuntimeId) const
    {
        if (!static_cast<bool>(worldRuntimeId)) {
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  it = worlds.find(worldRuntimeId);
        return it != worlds.end() ? it->second : nullptr;
    }

    ScriptDiagnostic ScriptWorldOps::ResolveActor(const ScriptEntityHandle &handle, World *&outWorld, Actor *&outActor)
    {
        outWorld = nullptr;
        outActor = nullptr;
        if (handle.IsEmpty()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::STALE_HANDLE, "empty actor handle");
        }
        World *world = ScriptWorldRegistry::Get()->FindWorld(handle.worldRuntimeId);
        if (world == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::STALE_HANDLE, "world is no longer active");
        }
        auto *actorPtr = world->GetActorByUuid(handle.actorUuid);
        if (actorPtr == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::STALE_HANDLE, "actor has been destroyed");
        }
        outWorld = world;
        outActor = actorPtr;
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptWorldOps::ResolveComponent(const ScriptComponentHandle &handle,
                                                      World                      *&outWorld,
                                                      Actor                      *&outActor,
                                                      ComponentBase              *&outComponent)
    {
        outWorld     = nullptr;
        outActor     = nullptr;
        outComponent = nullptr;
        if (handle.IsEmpty()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::STALE_HANDLE, "empty component handle");
        }
        const auto actorDiag = ResolveActor(ScriptEntityHandle{handle.worldRuntimeId, handle.actorUuid}, outWorld, outActor);
        if (!actorDiag) {
            return actorDiag;
        }
        const auto *typeNode = ScriptReflectionBridge::FindTypeNode(handle.componentTypeName);
        if (typeNode == nullptr || typeNode->info == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND,
                                           "unknown component type: " + handle.componentTypeName);
        }
        ComponentBase *comp = outActor->GetComponent(typeNode->info->registeredId);
        if (comp == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::STALE_HANDLE,
                                           "component '" + handle.componentTypeName + "' is not attached to actor");
        }
        outComponent = comp;
        return ScriptDiagnostic::Success();
    }

    bool ScriptWorldOps::IsValid(const ScriptEntityHandle &handle)
    {
        World *w = nullptr;
        Actor *a = nullptr;
        return ResolveActor(handle, w, a).Ok();
    }

    bool ScriptWorldOps::IsValid(const ScriptComponentHandle &handle)
    {
        World         *w = nullptr;
        Actor         *a = nullptr;
        ComponentBase *c = nullptr;
        return ResolveComponent(handle, w, a, c).Ok();
    }

    ScriptDiagnostic ScriptWorldOps::GetActorName(const ScriptEntityHandle &handle, std::string &outName)
    {
        World     *w = nullptr;
        Actor     *a = nullptr;
        const auto d = ResolveActor(handle, w, a);
        if (!d) {
            return d;
        }
        outName = a->GetName();
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptWorldOps::HasComponent(const ScriptEntityHandle &handle,
                                                  std::string_view          componentTypeName,
                                                  bool                     &outHas)
    {
        outHas       = false;
        World     *w = nullptr;
        Actor     *a = nullptr;
        const auto d = ResolveActor(handle, w, a);
        if (!d) {
            return d;
        }
        const auto *typeNode = ScriptReflectionBridge::FindTypeNode(componentTypeName);
        if (typeNode == nullptr || typeNode->info == nullptr) {
            return ScriptDiagnostic::Success();
        }
        outHas = (a->GetComponent(typeNode->info->registeredId) != nullptr);
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptWorldOps::FindActorByName(const Uuid         &worldRuntimeId,
                                                     std::string_view    actorName,
                                                     ScriptEntityHandle &outHandle)
    {
        outHandle = {};
        World *world = ScriptWorldRegistry::Get()->FindWorld(worldRuntimeId);
        if (world == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::STALE_HANDLE, "world is no longer active");
        }
        for (const auto &actorPtr : world->GetActors()) {
            if (actorPtr != nullptr && actorPtr->GetName() == actorName) {
                outHandle.worldRuntimeId = worldRuntimeId;
                outHandle.actorUuid      = actorPtr->GetUuid();
                return ScriptDiagnostic::Success();
            }
        }
        return ScriptDiagnostic::Error(ScriptErrorCode::MEMBER_NOT_FOUND,
                                       "actor not found: " + std::string(actorName));
    }

    ScriptDiagnostic ScriptWorldOps::FindActorByUuid(const Uuid         &worldRuntimeId,
                                                     const Uuid         &actorUuid,
                                                     ScriptEntityHandle &outHandle)
    {
        outHandle = {};
        World *world = ScriptWorldRegistry::Get()->FindWorld(worldRuntimeId);
        if (world == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::STALE_HANDLE, "world is no longer active");
        }
        auto *actorPtr = world->GetActorByUuid(actorUuid);
        if (actorPtr == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::MEMBER_NOT_FOUND, "actor uuid not found");
        }
        outHandle.worldRuntimeId = worldRuntimeId;
        outHandle.actorUuid      = actorUuid;
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptWorldOps::GetComponentProperty(const ScriptComponentHandle &handle,
                                                          std::string_view             fieldPath,
                                                          Any                         &outValue)
    {
        const auto parts = SplitPath(fieldPath);
        if (parts.empty()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "fieldPath is empty");
        }
        World         *world = nullptr;
        Actor         *actor = nullptr;
        ComponentBase *comp  = nullptr;
        const auto     diag  = ResolveComponent(handle, world, actor, comp);
        if (!diag) {
            return diag;
        }

        ScriptObject current;
        bool         isPersistent = false;
        const auto   rootDiag     = ResolveComponentObject(comp, handle.componentTypeName, parts.front(), current, isPersistent);
        if (!rootDiag) {
            return rootDiag;
        }

        for (const auto part : parts) {
            ScriptObject next;
            const auto   getDiag = ScriptReflectionBridge::GetMember(current, part, next);
            if (!getDiag) {
                return getDiag;
            }
            current = std::move(next);
        }

        outValue = current.ToAny();
        return outValue ? ScriptDiagnostic::Success()
                        : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy property value");
    }

    ScriptDiagnostic ScriptWorldOps::SetComponentProperty(const ScriptComponentHandle &handle,
                                                          std::string_view             fieldPath,
                                                          const Any                   &value)
    {
        const auto parts = SplitPath(fieldPath);
        if (parts.empty()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "fieldPath is empty");
        }
        World         *world = nullptr;
        Actor         *actor = nullptr;
        ComponentBase *comp  = nullptr;
        const auto     diag  = ResolveComponent(handle, world, actor, comp);
        if (!diag) {
            return diag;
        }

        ScriptObject root;
        bool         isPersistent = false;
        const auto   rootDiag     = ResolveComponentObject(comp, handle.componentTypeName, parts.front(), root, isPersistent);
        if (!rootDiag) {
            return rootDiag;
        }

        if (parts.size() == 1) {
            const auto setDiag = ScriptReflectionBridge::SetMember(root, parts.front(), value);
            if (!setDiag) {
                return setDiag;
            }
            comp->NotifyDataChanged(parts.front());
            return ScriptDiagnostic::Success();
        }

        // Walk intermediate subobjects, writing back along owned copies when getter/setter-only members appear.
        std::vector<ScriptObject> chain;
        chain.reserve(parts.size());
        chain.push_back(root);

        for (size_t i = 0; i + 1 < parts.size(); ++i) {
            ScriptObject next;
            const auto   getDiag = ScriptReflectionBridge::GetMember(chain.back(), parts[i], next);
            if (!getDiag) {
                return getDiag;
            }
            chain.push_back(std::move(next));
        }

        const auto leafSet = ScriptReflectionBridge::SetMember(chain.back(), parts.back(), value);
        if (!leafSet) {
            return leafSet;
        }

        for (size_t i = chain.size() - 1; i >= 1; --i) {
            if (chain[i].Kind() == ScriptStorageKind::OWNED_VALUE) {
                const auto wbDiag = ScriptReflectionBridge::SetMember(chain[i - 1], parts[i - 1], chain[i].ToAny());
                if (!wbDiag) {
                    return wbDiag;
                }
            }
        }

        comp->NotifyDataChanged(parts.front());
        return ScriptDiagnostic::Success();
    }

} // namespace sky::script
