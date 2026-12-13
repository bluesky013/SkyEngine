//
// Created by Zach Lee on 2021/11/13.
//

#pragma once

#include <core/event/Event.h>
#include <core/hash/Fnv1a.h>
#include <core/memory/Allocator.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky {
    class Actor;
    class World;
    class ComponentBase;
    class JsonOutputArchive;
    class JsonInputArchive;
    enum class ComponentPreparation : uint8_t { Preparing, Ready, Failed };

    enum class ComponentTickFlags : uint8_t {
        None     = 0,
        Tick     = 1u << 0,
        PostTick = 1u << 1,
        All      = Tick | PostTick,
    };

    inline constexpr ComponentTickFlags operator|(ComponentTickFlags a, ComponentTickFlags b)
    {
        return static_cast<ComponentTickFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
    }

    inline constexpr ComponentTickFlags operator&(ComponentTickFlags a, ComponentTickFlags b)
    {
        return static_cast<ComponentTickFlags>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
    }

    inline constexpr bool HasTickFlag(ComponentTickFlags flags, ComponentTickFlags bit)
    {
        return (static_cast<uint8_t>(flags) & static_cast<uint8_t>(bit)) != 0;
    }

    inline Uuid MakeComponentTypeId(std::string_view name)
    {
        return Uuid::CreateWithSeed(Fnv1a32(name));
    }

    struct ComponentAssetReference {
        Uuid        uuid;
        std::string type;
    };

    void CollectPersistentAssetReferences(const TypeInfoRT *dataType, const void *data, std::vector<ComponentAssetReference> &out);
    bool CopyPersistentDataValue(const TypeInfoRT *dataType, const void *src, void *dst);

    class IComponentChangeEvent {
    public:
        IComponentChangeEvent()          = default;
        virtual ~IComponentChangeEvent() = default;

        using KeyType   = World *;
        using MutexType = void;

        virtual void OnComponentDataChanged(ComponentBase &component, std::string_view fieldName) = 0;
    };
    using ComponentChangeEvent = Event<IComponentChangeEvent>;

    class ComponentBase {
    public:
        ComponentBase()                                 = default;
        ComponentBase(const ComponentBase &)            = delete;
        ComponentBase &operator=(const ComponentBase &) = delete;
        const Uuid    &GetIncarnation() const
        {
            return incarnation;
        }
        virtual ~ComponentBase() = default;

        // Must remain invariant while attached to a World so tick registration stays consistent.
        virtual ComponentTickFlags GetTickFlags() const
        {
            return ComponentTickFlags::None;
        }

        virtual void Tick(float time)
        {
        }
        virtual void PostTick(float time)
        {
        }

        virtual void SaveJson(JsonOutputArchive &archive) const;
        virtual void LoadJson(JsonInputArchive &archive);
        virtual void CollectAssetReferences(std::vector<ComponentAssetReference> &out) const;
        // Called on detached components by the host. Cancellation must not invalidate shared work.
        virtual ComponentPreparation PrepareForWorld(World &world, std::string &error)
        {
            return ComponentPreparation::Ready;
        }
        // Polls deferred attachment, including failures after initial attachment accepted asynchronous work.
        virtual ComponentPreparation PollWorldPreparation(std::string &error)
        {
            error.clear();
            return ComponentPreparation::Ready;
        }
        virtual void CancelPreparation()
        {
        }
        virtual bool KeepWorldResidency() const
        {
            return false;
        }

        virtual const Uuid       &GetTypeId() const = 0;
        virtual const TypeInfoRT *GetPersistentDataType() const
        {
            return nullptr;
        }
        virtual const void *GetPersistentData() const
        {
            return nullptr;
        }
        virtual void *GetPersistentData()
        {
            return nullptr;
        }
        // Candidate must match GetPersistentDataType().
        virtual bool ValidatePersistentData(const void *candidate, std::string &error) const;
        virtual bool ApplyPersistentData(const void *candidate, std::string &error, std::string_view fieldName = {});
        bool         SetPersistentField(std::string_view fieldName, const Any &value, std::string *error = nullptr);
        virtual void OnDataChanged(std::string_view fieldName = {})
        {
        }
        void NotifyDataChanged(std::string_view fieldName = {});

        // The concrete macro returns the complete object address for its registered reflection type.
        virtual void *GetReflectedObject()
        {
            return nullptr;
        }

        // On failure Actor calls OnDetachFromWorld to release any partial attachment.
        virtual bool TryAttachToWorld(std::string &error)
        {
            OnAttachToWorld();
            return true;
        }
        virtual void OnAttachToWorld()
        {
        }
        virtual void OnDetachFromWorld()
        {
        }

        // Queried before removing another component; implementations must not mutate the actor.
        virtual bool CanRemoveSibling(const Uuid &type, std::string &error) const
        {
            return true;
        }

        virtual void OnSerialized()
        {
        }

        Actor *GetActor() const
        {
            return actor;
        }

    protected:
        friend class Actor;
        Actor *actor = nullptr;

    private:
        const Uuid incarnation = Uuid::Create();
    };

    template <typename Data>
    class ComponentAdaptor : public ComponentBase {
    public:
        using PersistentDataType = Data;

        ComponentAdaptor()           = default;
        ~ComponentAdaptor() override = default;

        void SaveJson(JsonOutputArchive &archive) const override
        {
            archive.SaveValueObject(data);
        }

        void LoadJson(JsonInputArchive &archive) override
        {
            archive.LoadValueObject(data);
        }

        const Data &GetData() const
        {
            return data;
        }
        const TypeInfoRT *GetPersistentDataType() const override
        {
            return TypeInfoObj<Data>::Get()->RtInfo();
        }
        const void *GetPersistentData() const override
        {
            return &data;
        }
        void *GetPersistentData() override
        {
            return &data;
        }
        bool ApplyPersistentData(const void *candidate, std::string &error, std::string_view fieldName = {}) override
        {
            if (!candidate) {
                error = "Persistent data candidate is null";
                return false;
            }
            if (!ValidatePersistentData(candidate, error)) {
                return false;
            }
            const auto &next = *static_cast<const Data *>(candidate);
            if (&next != &data) {
                data = next;
            }
            NotifyDataChanged(fieldName);
            return true;
        }
        template <typename Fn>
        bool EditData(Fn &&fn, std::string_view fieldName = {}, std::string *error = nullptr)
        {
            Data candidate = data;
            fn(candidate);
            std::string localError;
            const bool  ok = ApplyPersistentData(&candidate, localError, fieldName);
            if (!ok && error != nullptr) {
                *error = std::move(localError);
            }
            return ok;
        }

    protected:
        Data data = {};
    };

#define COMPONENT_RUNTIME_INFO(NAME)                                                                                                                 \
    using MY_CLASS = NAME;                                                                                                                           \
    void *GetReflectedObject() override                                                                                                              \
    {                                                                                                                                                \
        return this;                                                                                                                                 \
    }                                                                                                                                                \
    const Uuid &GetTypeId() const override                                                                                                           \
    {                                                                                                                                                \
        return TypeInfoObj<MY_CLASS>::Get()->RtInfo()->registeredId;                                                                                 \
    }
} // namespace sky
