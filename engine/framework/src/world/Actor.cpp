//
// Created by blues on 2024/5/14.
//

#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

#include <algorithm>
#include <unordered_set>

namespace sky {
    namespace {
        auto LowerBoundComponent(Actor::ComponentList &storage, const Uuid &typeId)
        {
            return std::lower_bound(storage.begin(), storage.end(), typeId,
                                    [](const Actor::ComponentEntry &entry, const Uuid &id) { return entry.first < id; });
        }

        auto LowerBoundComponent(const Actor::ComponentList &storage, const Uuid &typeId)
        {
            return std::lower_bound(storage.begin(), storage.end(), typeId,
                                    [](const Actor::ComponentEntry &entry, const Uuid &id) { return entry.first < id; });
        }
    } // namespace

    Actor::~Actor()
    {
        storage.clear();
    }

    ComponentBase *Actor::GetComponent(const Uuid &typeId)
    {
        auto iter = LowerBoundComponent(storage, typeId);
        return iter != storage.end() && iter->first == typeId ? iter->second.get() : nullptr;
    }

    const ComponentBase *Actor::GetComponent(const Uuid &typeId) const
    {
        auto iter = LowerBoundComponent(storage, typeId);
        return iter != storage.end() && iter->first == typeId ? iter->second.get() : nullptr;
    }

    bool Actor::HasComponent(const Uuid &typeId) const
    {
        return GetComponent(typeId) != nullptr;
    }

    bool Actor::EmplaceComponent(const Uuid &typeId, ComponentBase *component)
    {
        if (!component || component->GetTypeId() != typeId)
            return false;
        auto pos = LowerBoundComponent(storage, typeId);
        if (pos != storage.end() && pos->first == typeId)
            return false;
        component->actor = this;
        storage.emplace(pos, typeId, component);

        lastError.clear();
        if (world != nullptr) {
            if (!component->TryAttachToWorld(lastError)) {
                component->OnDetachFromWorld();
                component->actor = nullptr;
                auto found       = LowerBoundComponent(storage, typeId);
                if (found != storage.end() && found->first == typeId) {
                    found->second.release();
                    storage.erase(found);
                }
                return false;
            }
            world->RegisterComponentTick(*component);
        }
        return true;
    }

    ComponentBase *Actor::AddComponent(const Uuid &typeId)
    {
        auto owned = ComponentFactory::Get()->Create(typeId);
        if (!owned) {
            return nullptr;
        }
        auto *component = owned.release();
        if (!EmplaceComponent(typeId, component)) {
            delete component;
            component = nullptr;
        }
        return component;
    }

    bool Actor::RemoveComponent(const Uuid &typeId)
    {
        return static_cast<bool>(DetachComponent(typeId));
    }

    Actor::ComponentPtr Actor::DetachComponent(const Uuid &typeId)
    {
        lastError.clear();
        auto iter = LowerBoundComponent(storage, typeId);
        if (iter == storage.end() || iter->first != typeId) {
            lastError = "Component to remove is not present";
            return {};
        }

        for (const auto &[id, sibling] : storage) {
            if (id != typeId && !sibling->CanRemoveSibling(typeId, lastError)) {
                return {};
            }
        }

        if (world != nullptr) {
            world->UnregisterComponentTick(*iter->second);
            iter->second->OnDetachFromWorld();
        }
        auto component = std::move(iter->second);
        storage.erase(iter);
        component->actor = nullptr;
        return component;
    }

    bool Actor::AttachComponent(ComponentPtr &component)
    {
        if (!component || component->GetActor())
            return false;
        const Uuid typeId = component->GetTypeId();
        auto       pos    = LowerBoundComponent(storage, typeId);
        if (pos != storage.end() && pos->first == typeId)
            return false;
        auto *raw = component.get();
        storage.emplace(pos, typeId, std::move(component));
        raw->actor = this;
        lastError.clear();
        if (world) {
            if (!raw->TryAttachToWorld(lastError)) {
                raw->OnDetachFromWorld();
                raw->actor = nullptr;
                auto found = LowerBoundComponent(storage, typeId);
                if (found != storage.end() && found->first == typeId) {
                    component = std::move(found->second);
                    storage.erase(found);
                }
                return false;
            }
            world->RegisterComponentTick(*raw);
        }
        return true;
    }

    void Actor::SaveJson(JsonOutputArchive &archive)
    {
        archive.StartObject();
        archive.Key("uuid");
        archive.SaveValue(uuid.ToString());
        archive.Key("name");
        archive.SaveValue(name);

        archive.Key("components");
        archive.StartArray();
        for (const auto &[id, component] : storage) {
            archive.StartObject();
            archive.Key("type");
            archive.SaveValue(id.ToString());
            archive.Key("data");
            component->SaveJson(archive);
            archive.EndObject();
        }
        archive.EndArray();
        archive.EndObject();
    }

    bool Actor::LoadJson(JsonInputArchive &archive, std::string *error, bool skipMetadataOnlyComponents)
    {
        if (world || !storage.empty()) {
            if (error)
                *error = "Actor loading requires a fresh detached actor";
            return false;
        }
        archive.Start("uuid");
        uuid = Uuid::CreateFromString(archive.LoadString());
        archive.End();

        archive.Start("name");
        name = archive.LoadString();
        archive.End();

        auto                     componentCount = archive.StartArray("components");
        std::unordered_set<Uuid> seenTypes;

        for (uint32_t i = 0; i < componentCount; ++i) {

            archive.Start("type");
            auto typeId = Uuid::CreateFromString(archive.LoadString());
            archive.End();

            const bool hasData = archive.Start("data");
            if (!hasData) {
                if (error) {
                    *error = "Missing component data for type: " + typeId.ToString();
                }
                archive.End();
                return false;
            }
            auto       *factory   = ComponentFactory::Get();
            auto        component = factory->Create(typeId);
            const bool  unique    = seenTypes.insert(typeId).second;
            if (component && unique && !HasComponent(typeId)) {
                component->LoadJson(archive);
                if (!archive.GetError().empty()) {
                    if (error)
                        *error = archive.GetError();
                    archive.End();
                    archive.End();
                    return false;
                }
                auto *tmp  = component.release();
                tmp->actor = this;
                tmp->OnSerialized();
                if (!EmplaceComponent(typeId, tmp)) {
                    delete tmp;
                }
            } else if (skipMetadataOnlyComponents && !component && unique && factory->GetPersistentDataType(typeId) != nullptr) {
                // Headless cook tools load metadata owners without runtime component factories.
            } else {
                if (error) {
                    *error = "Unknown or duplicate component type: " + typeId.ToString();
                }
                archive.End();
                archive.End();
                return false;
            }
            archive.End();

            archive.NextArrayElement();
        }
        archive.End();
        if (!archive.GetError().empty()) {
            if (error)
                *error = archive.GetError();
            return false;
        }
        return true;
    }

    void Actor::SetParent(Actor *parent)
    {
        auto *trans = GetComponent<TransformComponent>();

        Actor *oldActor = nullptr;
        if (trans != nullptr) {
            auto *oldParentTrans = trans->GetParent();
            oldActor             = oldParentTrans != nullptr ? oldParentTrans->GetActor() : nullptr;
        }

        auto *parentTrans = parent != nullptr ? parent->GetComponent<TransformComponent>() : nullptr;
        if (trans != nullptr) {
            trans->SetParent(parentTrans);
        }

        ActorEvent::BroadCast(this, &IActorEvent::OnParentChanged, oldActor, parent);
    }

    void Actor::Tick(float time)
    {
        for (auto &[id, component] : storage) {
            if (HasTickFlag(component->GetTickFlags(), ComponentTickFlags::Tick)) {
                component->Tick(time);
            }
        }
    }

    bool Actor::AttachToWorld(World *world_, std::string *error, bool notify)
    {
        if (!world_ || world) {
            lastError = "Actor attachment requires a destination and a detached actor";
            if (error)
                *error = lastError;
            return false;
        }
        lastError.clear();
        world = world_;
        std::vector<ComponentBase *> attached;
        for (auto &[id, component] : storage) {
            if (!component->TryAttachToWorld(lastError)) {
                component->OnDetachFromWorld();
                for (auto it = attached.rbegin(); it != attached.rend(); ++it) {
                    world->UnregisterComponentTick(**it);
                    (*it)->OnDetachFromWorld();
                }
                world = nullptr;
                if (error)
                    *error = lastError;
                return false;
            }
            world->RegisterComponentTick(*component);
            attached.push_back(component.get());
        }
        if (notify)
            ActorEvent::BroadCast(this, &IActorEvent::OnAttachToWorld, world);
        return true;
    }

    void Actor::PostTick(float time)
    {
        for (auto &[id, component] : storage) {
            if (HasTickFlag(component->GetTickFlags(), ComponentTickFlags::PostTick)) {
                component->PostTick(time);
            }
        }
    }

    void Actor::DetachFromWorld(bool notify)
    {
        if (world == nullptr) {
            return;
        }
        if (notify)
            ActorEvent::BroadCast(this, &IActorEvent::OnDetachFromWorld, world);

        for (auto &[id, component] : storage) {
            world->UnregisterComponentTick(*component);
            component->OnDetachFromWorld();
        }
        world = nullptr;
    }
} // namespace sky
