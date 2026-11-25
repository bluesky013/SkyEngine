//
// Created by Zach Lee on 2021/11/13.
//

#include <framework/world/World.h>

#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldStreaming.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <core/logger/Logger.h>
#include <core/profile/Profiler.h>

#include <memory>
#include <string>
#include <unordered_set>

static const char *TAG = "World";

namespace sky {

    World::~World()
    {
        streaming.reset();
        for (auto &actor : actors) {
            actor->DetachFromWorld();
        }
        actors.clear();
        actorIndex.clear();

        for (auto &sub : subSystems) {
            sub.second->OnDetachFromWorld(*this);
        }
    }

    World *World::CreateWorld()
    {
        auto *world = new World();
        return world;
    }

    void World::Init()
    {
    }

    const WorldDesc *World::GetWorldDesc() const
    {
        return worldDesc.get();
    }

    WorldDesc *World::GetMutableWorldDesc()
    {
        if (worldDesc == nullptr) {
            worldDesc = std::make_unique<WorldDesc>();
        }
        return worldDesc.get();
    }

    bool World::Build(const WorldDesc &desc)
    {
        lastError.clear();
        const auto fail = [this](std::string reason) {
            lastError = std::move(reason);
            LOG_E(TAG, "%s", lastError.c_str());
            return false;
        };
        if (built) {
            return fail("World is already initialized; apply edited settings to a new runtime world");
        }
        struct PendingSystem {
            std::unique_ptr<IWorldSubSystem> system;
            Name                             name;
        };
        std::vector<PendingSystem> pending;
        std::unordered_set<Name>   names;
        auto                      &registry = WorldSubSystemRegistry::Get();
        for (const auto &entry : desc.subSystems) {
            if (!names.insert(entry.name).second) {
                return fail("Duplicate world subsystem: " + std::string(entry.name.GetStr()));
            }
            if (!entry.enabled) {
                continue;
            }
            if (GetSubSystem(entry.name) != nullptr) {
                return fail("World subsystem is already attached: " + std::string(entry.name.GetStr()));
            }
            const WorldSubSystemRegistration *registration = registry.GetRegistration(entry.name);
            if (registration == nullptr) {
                return fail("World subsystem is unavailable: " + std::string(entry.name.GetStr()));
            }
            if (registration->validate != nullptr) {
                std::string reason;
                if (!registration->validate(entry.config, reason)) {
                    return fail(std::string(entry.name.GetStr()) + ": " + reason);
                }
            }
        }
        for (const auto &actor : actors) {
            for (const auto &[id, component] : actor->GetComponents()) {
                const auto *info = ComponentFactory::Get()->Find(id);
                if (!info) {
                    return fail("Component is not registered: " + id.ToString());
                }
                for (const auto &required : info->requiredSubSystems) {
                    const bool enabled = std::any_of(desc.subSystems.begin(), desc.subSystems.end(),
                                                     [&](const auto &entry) { return entry.name == required && entry.enabled; });
                    if (!enabled && !GetSubSystem(required)) {
                        return fail(info->name + " requires world subsystem " + std::string(required.GetStr()));
                    }
                }
            }
        }
        for (const auto &entry : desc.subSystems) {
            if (!entry.enabled) {
                continue;
            }
            const auto                      *registration = registry.GetRegistration(entry.name);
            auto                             factory      = registration->factory;
            std::unique_ptr<IWorldSubSystem> subSystem    = factory(*this, entry.config);
            if (!subSystem) {
                return fail("World subsystem creation failed: " + std::string(entry.name.GetStr()));
            }
            pending.push_back({std::move(subSystem), entry.name});
        }
        if (&desc != worldDesc.get()) {
            worldDesc = std::make_unique<WorldDesc>(desc);
        }
        for (const auto &actor : actors) {
            actor->DetachFromWorld();
        }
        for (auto &entry : pending) {
            AddSubSystem(entry.name, entry.system.release());
        }
        for (const auto &actor : actors) {
            std::string error;
            if (!actor->AttachToWorld(this, &error)) {
                for (const auto &attached : actors)
                    attached->DetachFromWorld();
                for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
                    subSystems.at(it->name)->OnDetachFromWorld(*this);
                    subSystems.erase(it->name);
                }
                return fail("Actor " + actor->GetName() + ": " + error);
            }
        }
        built = true;
        return true;
    }

    void World::Tick(float time)
    {
        if (streaming)
            streaming->Tick();
        for (auto &sys : subSystems) {
            sys.second->PreTick(time);
        }
        {
            SKY_PROFILE_NAME("Actors Tick")
            for (auto &actor : actors) {
                actor->Tick(time);
            }
        }

        {
            SKY_PROFILE_NAME("SubSystem Tick")
            for (auto &sys : subSystems) {
                sys.second->Tick(time);
            }
        }
        for (auto &actor : actors)
            actor->PostTick(time);
    }

    void World::SaveJson(JsonOutputArchive &archive)
    {
        archive.StartObject();

        std::vector<ComponentAssetReference> assets;
        for (const auto &actor : actors)
            for (const auto &[type, component] : actor->GetComponents())
                component->CollectAssetReferences(assets);
        if (streaming)
            streaming->CollectAssetReferences(assets);
        archive.Key("assetRoots");
        archive.StartArray();
        for (const auto &asset : assets) {
            archive.StartObject();
            archive.Key("uuid");
            archive.SaveValue(asset.uuid.ToString());
            archive.Key("type");
            archive.SaveValue(asset.type);
            archive.EndObject();
        }
        archive.EndArray();

        archive.Key("actors");
        archive.StartArray();

        for (auto &actor : actors) {
            if (!streaming || !streaming->OwnsActor(actor->GetUuid()))
                actor->SaveJson(archive);
        }

        archive.EndArray();

        if (streaming) {
            archive.Key("cells");
            streaming->SaveJson(archive);
        }
        archive.Key("subSystems");
        archive.StartArray();
        if (worldDesc != nullptr) {
            for (const WorldSubSystemDesc &entry : worldDesc->subSystems) {
                archive.StartObject();
                archive.Key("name");
                archive.SaveValue(entry.name.GetStr());
                archive.Key("enabled");
                archive.SaveValue(entry.enabled);
                if (entry.config) {
                    archive.Key("config");
                    archive.SaveValueObject(entry.config);
                }
                archive.EndObject();
            }
        }
        archive.EndArray();

        archive.EndObject();
    }

    bool World::LoadJson(JsonInputArchive &archive)
    {
        if (!actors.empty() || built) {
            lastError = "Scene loading requires a fresh world";
            return false;
        }
        auto num = archive.StartArray("actors");
        for (uint32_t i = 0; i < num; ++i) {
            auto actor = std::make_unique<Actor>();
            if (!actor->LoadJson(archive, &lastError) || !actor->GetUuid() || actorIndex.contains(actor->GetUuid())) {
                if (lastError.empty()) {
                    lastError = "Invalid or duplicate actor UUID";
                }
                Reset();
                archive.End();
                return false;
            }
            actorIndex.emplace(actor->GetUuid(), actors.size());
            actors.push_back(std::move(actor));
            archive.NextArrayElement();
        }
        archive.End();

        const uint32_t subCount = archive.StartArray("subSystems");
        if (subCount > 0) {
            auto desc = std::make_unique<WorldDesc>();
            for (uint32_t i = 0; i < subCount; ++i) {
                WorldSubSystemDesc entry;
                std::string        name;
                archive.Start("name");
                name = archive.LoadString();
                archive.End();
                entry.name = Name(name.c_str());

                bool enabled = true;
                archive.Start("enabled");
                enabled = archive.LoadBool();
                archive.End();
                entry.enabled = enabled;
                if (!archive.GetError().empty()) {
                    lastError = archive.GetError();
                    Reset();
                    archive.End();
                    return false;
                }

                const WorldSubSystemRegistration *registration = WorldSubSystemRegistry::Get().GetRegistration(entry.name);
                if (registration != nullptr && registration->configType != nullptr) {
                    if (archive.Start("config")) {
                        entry.config = archive.LoadValueById(registration->configType->registeredId);
                        archive.End();
                        if (!archive.GetError().empty()) {
                            lastError = archive.GetError();
                            Reset();
                            archive.End();
                            return false;
                        }
                    } else {
                        entry.config = registration->makeDefaultConfig ? registration->makeDefaultConfig() : Any{};
                        if (!entry.config.Info() || entry.config.Info()->registeredId != registration->configType->registeredId) {
                            lastError = "Missing World subsystem config or valid default: " + name;
                            Reset();
                            archive.End();
                            return false;
                        }
                    }
                }

                desc->subSystems.push_back(std::move(entry));
                archive.NextArrayElement();
            }
            worldDesc = std::move(desc);
        }
        archive.End();

        if (archive.HasMember("cells") && !GetStreaming().LoadJson(archive, lastError)) {
            Reset();
            return false;
        }

        // resolve hierarchy
        for (auto &actor : actors) {
            auto *trans = actor->GetComponent<TransformComponent>();
            if (trans != nullptr) {
                auto parentActor = GetActorByUuid(trans->GetData().parent);

                if (parentActor != nullptr) {
                    auto *parentTrans = parentActor->GetComponent<TransformComponent>();
                    if (parentTrans != nullptr) {
                        // Preserve the serialized local transform and derive the world transform.
                        trans->SetParentPreserveLocal(parentTrans);
                    }
                }
            }
        }
        return true;
    }

    Actor *World::CreateActor(const char *name, bool withTrans)
    {
        auto *actor = CreateActor(Uuid::Create(), withTrans);
        if (actor)
            actor->SetName(name);
        return actor;
    }

    Actor *World::CreateActor(const std::string &name, bool withTrans)
    {
        auto *actor = CreateActor(Uuid::Create(), withTrans);
        if (actor)
            actor->SetName(name);
        return actor;
    }

    Actor *World::CreateActor(bool withTrans)
    {
        return CreateActor("Actor", withTrans);
    }

    Actor *World::CreateActor(const Uuid &id, bool withTrans)
    {
        auto *actor = AttachToWorld(std::make_unique<Actor>(id));
        if (actor && withTrans) {
            actor->AddComponent<TransformComponent>();
        }
        return actor;
    }

    Actor *World::GetActorByUuid(const Uuid &id)
    {
        auto iter = actorIndex.find(id);
        return iter != actorIndex.end() ? actors[iter->second].get() : nullptr;
    }

    Actor *World::AttachToWorld(std::unique_ptr<Actor> actor)
    {
        return TryAttachToWorld(actor);
    }

    Actor *World::TryAttachToWorld(std::unique_ptr<Actor> &actor)
    {
        lastError.clear();
        if (membershipLocked || !actor || actor->GetWorld() || !actor->GetUuid() || actorIndex.contains(actor->GetUuid()) ||
            (streaming && streaming->OwnsActor(actor->GetUuid()))) {
            lastError = "Actor attachment requires a unique valid UUID and a detached actor";
            return nullptr;
        }
        Actor *ptr = actor.get();
        actors.emplace_back(std::move(actor));
        actorIndex[ptr->GetUuid()] = actors.size() - 1;
        if (!ptr->AttachToWorld(this, &lastError)) {
            actorIndex.erase(ptr->GetUuid());
            actor = std::move(actors.back());
            actors.pop_back();
            return nullptr;
        }
        WorldEvent::BroadCast(this, &IWorldEvent::OnActorAttached, ptr);
        return ptr;
    }

    std::unique_ptr<Actor> World::DetachFromWorld(Actor *actor)
    {
        if (membershipLocked || !actor || actor->GetWorld() != this)
            return {};
        auto iter = actorIndex.find(actor->GetUuid());
        if (iter == actorIndex.end()) {
            return nullptr;
        }

        WorldEvent::BroadCast(this, &IWorldEvent::OnActorDetached, actor);
        actor->DetachFromWorld();

        // Swap-remove: O(1) removal, keeping the dense actor list packed.
        const size_t index = iter->second;
        actorIndex.erase(iter);

        std::unique_ptr<Actor> owned = std::move(actors[index]);
        const size_t           last  = actors.size() - 1;
        if (index != last) {
            actors[index]                        = std::move(actors[last]);
            actorIndex[actors[index]->GetUuid()] = index;
        }
        actors.pop_back();
        return owned;
    }

    void World::Reset()
    {
        if (membershipLocked) {
            lastError = "Cannot reset during group publication";
            return;
        }
        streaming.reset();
        runtimeId = Uuid::Create();
        for (auto &actor : actors) {
            actor->DetachFromWorld();
        }
        actors.clear();
        actorIndex.clear();
        for (auto &sub : subSystems) {
            sub.second->OnWorldReset(*this);
        }
    }

    void World::AddSubSystem(const Name &name, IWorldSubSystem *sys)
    {
        SKY_ASSERT(subSystems.emplace(name, sys).second);
        sys->OnAttachToWorld(*this);
    }

    IWorldSubSystem *World::GetSubSystem(const Name &name) const
    {
        auto iter = subSystems.find(name);
        return iter != subSystems.end() ? iter->second.get() : nullptr;
    }

    WorldStreaming &World::GetStreaming()
    {
        if (!streaming)
            streaming = std::make_unique<WorldStreaming>(*this);
        return *streaming;
    }

    bool World::TryAttachGroup(std::vector<std::unique_ptr<Actor>> &group)
    {
        lastError.clear();
        if (membershipLocked || group.size() > 128) {
            lastError = "Attachment group is busy or exceeds 128 actors";
            return false;
        }
        std::unordered_set<Uuid> ids;
        std::vector<Actor *>     pointers;
        for (const auto &actor : group) {
            if (!actor || actor->GetWorld() || !actor->GetUuid() || actorIndex.contains(actor->GetUuid()) || !ids.insert(actor->GetUuid()).second) {
                lastError = "Attachment group requires unique detached actors";
                return false;
            }
            pointers.push_back(actor.get());
        }
        for (auto *actor : pointers) {
            for (const auto &[type, component] : actor->GetComponents()) {
                const auto *registration = ComponentFactory::Get()->Find(type);
                if (!registration) {
                    lastError = "Activation contains an unregistered component: " + type.ToString();
                    return false;
                }
                for (const auto &required : registration->requiredSubSystems) {
                    if (!GetSubSystem(required)) {
                        lastError = registration->name + " requires world subsystem " + std::string(required.GetStr());
                        return false;
                    }
                }
                if (component->PrepareForWorld(*this, lastError) != ComponentPreparation::Ready) {
                    if (lastError.empty())
                        lastError = "Attachment group is not ready";
                    return false;
                }
            }
        }
        membershipLocked = true;
        std::vector<IWorldSubSystem *> begun;
        for (const auto &[name, system] : subSystems) {
            if (!system->BeginAttachmentGroup(pointers, lastError)) {
                for (auto *previous : begun)
                    previous->EndAttachmentGroup(false);
                membershipLocked = false;
                return false;
            }
            begun.push_back(system.get());
        }
        const size_t start = actors.size();
        for (auto &actor : group) {
            actorIndex[actor->GetUuid()] = actors.size();
            actors.push_back(std::move(actor));
        }
        bool success = true;
        for (auto *actor : pointers) {
            if (!actor->AttachToWorld(this, &lastError, false)) {
                success = false;
                break;
            }
        }
        if (!success) {
            for (size_t i = 0; i < group.size(); ++i) {
                actors[start + i]->DetachFromWorld(false);
                actorIndex.erase(actors[start + i]->GetUuid());
                group[i] = std::move(actors[start + i]);
            }
            actors.resize(start);
        }
        for (auto *system : begun)
            system->EndAttachmentGroup(success);
        if (success) {
            group.clear();
            for (auto *actor : pointers) {
                ActorEvent::BroadCast(actor, &IActorEvent::OnAttachToWorld, this);
                WorldEvent::BroadCast(this, &IWorldEvent::OnActorAttached, actor);
            }
        }
        membershipLocked = false;
        return success;
    }

    bool World::CanDetachGroup(std::span<Actor *const> group) const
    {
        if (membershipLocked)
            return false;
        for (auto *actor : group) {
            if (!actor || actor->GetWorld() != this)
                return false;
            const auto found = actorIndex.find(actor->GetUuid());
            if (found == actorIndex.end() || actors[found->second].get() != actor)
                return false;
        }
        return std::all_of(subSystems.begin(), subSystems.end(), [&](const auto &entry) { return entry.second->CanDetachGroup(group); });
    }

    bool World::DetachGroup(std::span<Actor *const> group)
    {
        if (group.size() > 128 || !CanDetachGroup(group))
            return false;
        std::unordered_set<Uuid> ids;
        for (auto *actor : group)
            if (!actor || actor->GetWorld() != this || !ids.insert(actor->GetUuid()).second)
                return false;
        membershipLocked = true;
        for (const auto &[name, system] : subSystems)
            system->BeforeDetachGroup(group);
        std::vector<std::unique_ptr<Actor>> retired;
        for (auto *actor : group) {
            WorldEvent::BroadCast(this, &IWorldEvent::OnActorDetached, actor);
            actor->DetachFromWorld();
            const auto index = actorIndex.at(actor->GetUuid());
            actorIndex.erase(actor->GetUuid());
            retired.push_back(std::move(actors[index]));
            if (index + 1 != actors.size()) {
                actors[index]                        = std::move(actors.back());
                actorIndex[actors[index]->GetUuid()] = index;
            }
            actors.pop_back();
        }
        retired.clear();
        membershipLocked = false;
        return true;
    }

    void World::StartSimulation()
    {
        for (auto &sub : subSystems) {
            sub.second->StartSimulation();
        }
    }

    void World::StopSimulation()
    {
        for (auto &sub : subSystems) {
            sub.second->StopSimulation();
        }
    }
} // namespace sky
