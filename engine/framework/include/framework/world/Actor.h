//
// Created by blues on 2024/5/14.
//

#pragma once

#include <core/event/Event.h>
#include <core/platform/Platform.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/Component.h>

#include <map>
#include <memory>

namespace sky {

    class Actor;
    class World;

    class IActorEvent {
    public:
        IActorEvent()          = default;
        virtual ~IActorEvent() = default;

        using KeyType   = Actor *;
        using MutexType = void;

        virtual void OnAttachToWorld(World *world)
        {
        }
        virtual void OnDetachFromWorld(World *world)
        {
        }
        virtual void OnParentChanged(Actor *oldParent, Actor *newParent)
        {
        }
    };
    using ActorEvent = Event<IActorEvent>;

    class Actor {
    public:
        Actor() = default;
        explicit Actor(Uuid id) : uuid(id), name("Actor")
        {
        }
        ~Actor();
        const Uuid &GetIncarnation() const
        {
            return incarnation;
        }

        using ComponentPtr = std::unique_ptr<ComponentBase>;

        template <typename T, typename... Args>
        T *AddComponent(Args &&...args)
        {
            static_assert(std::is_base_of_v<ComponentBase, T>);
            const auto &id = TypeInfoObj<T>::Get()->RtInfo()->registeredId;
            SKY_ASSERT(static_cast<bool>(id));

            auto *component = new T(std::forward<Args>(args)...);
            if (!EmplaceComponent(id, component)) {
                delete component;
                component = nullptr;
            }
            return component;
        }

        template <typename T>
        T *GetComponent()
        {
            static_assert(std::is_base_of_v<ComponentBase, T>);
            const auto &id = TypeInfoObj<T>::Get()->RtInfo()->registeredId;
            SKY_ASSERT(static_cast<bool>(id));

            return static_cast<T *>(GetComponent(id));
        }

        template <typename T>
        bool RemoveComponent()
        {
            static_assert(std::is_base_of_v<ComponentBase, T>);
            const auto &id = TypeInfoObj<T>::Get()->RtInfo()->registeredId;
            SKY_ASSERT(static_cast<bool>(id));

            return RemoveComponent(id);
        }

        ComponentBase *GetComponent(const Uuid &typeId);
        ComponentBase *AddComponent(const Uuid &typeId);
        bool           RemoveComponent(const Uuid &typeId);
        ComponentPtr   DetachComponent(const Uuid &typeId);
        bool           AttachComponent(ComponentPtr &component);

        void SaveJson(JsonOutputArchive &archive);
        bool LoadJson(JsonInputArchive &archive, std::string *error = nullptr);

        void SetParent(Actor *parent);

        void Tick(float time);
        void PostTick(float time);

        const Uuid &GetUuid() const
        {
            return uuid;
        }
        const std::string &GetName() const
        {
            return name;
        }
        void SetName(const std::string &name_)
        {
            name = name_;
        }
        World *GetWorld() const
        {
            return world;
        }

        const std::map<Uuid, ComponentPtr> &GetComponents() const
        {
            return storage;
        }

        bool               AttachToWorld(World *world, std::string *error = nullptr, bool notify = true);
        const std::string &GetLastError() const
        {
            return lastError;
        }
        void DetachFromWorld(bool notify = true);

    private:
        friend class World;
        bool EmplaceComponent(const Uuid &typeId, ComponentBase *component);

        // Ordered by component type id: deterministic, stable iteration for Tick and serialization.
        std::map<Uuid, ComponentPtr> storage;

        const Uuid  incarnation = Uuid::Create();
        Uuid        uuid;
        std::string name;

        World      *world = nullptr;
        std::string lastError;
    };

} // namespace sky
