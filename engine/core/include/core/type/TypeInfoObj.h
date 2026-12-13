//
// Created by blues on 2024/5/5.
//

#pragma once
#include <atomic>
#include <core/environment/Singleton.h>
#include <core/memory/Allocator.h>
#include <core/platform/Platform.h>
#include <core/type/Container.h>
#include <core/type/Type.h>
#include <mutex>
#include <string>

namespace sky {
    template <typename T>
    class TypeInfoObj;

    template <typename T>
    SequenceViewBase *SequenceViewStatic()
    {
        if constexpr (ContainerTraits<T>::IS_SEQUENCE) {
            static SequenceView<T> view;
            return &view;
        }
        return nullptr;
    }

    template <typename T>
    FixedArrayViewBase *FixedArrayViewStatic()
    {
        if constexpr (ContainerTraits<T>::IS_FIXED_ARRAY) {
            static FixedArrayView<T> view;
            return &view;
        }
        return nullptr;
    }

    template <typename T>
    OptionalViewBase *OptionalViewStatic()
    {
        if constexpr (ContainerTraits<T>::IS_OPTIONAL) {
            static OptionalView<T> view;
            return &view;
        }
        return nullptr;
    }

    template <typename T>
    AssociativeViewBase *AssociativeViewStatic()
    {
        if constexpr (ContainerTraits<T>::IS_ASSOCIATIVE) {
            static AssociativeView<T> view;
            return &view;
        }
        return nullptr;
    }

    template <typename T>
    class TypeInfoObj : public Singleton<TypeInfoObj<T>> {
    public:
        ~TypeInfoObj() override
        {
            delete info.load(std::memory_order_acquire);
        }

        // Bootstrap-only: mutating an already-published TypeInfoRT is not concurrent with readers.
        const TypeInfoRT *Register(std::string_view name, const Uuid &uuid, const Uuid &underlyingId = {})
        {
            std::lock_guard<std::mutex> lock(mutex);
            ownedName       = std::string(name);
            TypeInfoRT *ptr = info.load(std::memory_order_relaxed);
            if (ptr == nullptr) {
                ptr = CreateInfo(ownedName, uuid, underlyingId);
                info.store(ptr, std::memory_order_release);
            } else {
                ptr->name             = ownedName;
                ptr->registeredId     = uuid;
                ptr->underlyingTypeId = underlyingId;
            }
            return ptr;
        }

        const TypeInfoRT *RtInfo()
        {
            if (TypeInfoRT *existing = info.load(std::memory_order_acquire); existing != nullptr) {
                return existing;
            }
            std::lock_guard<std::mutex> lock(mutex);
            if (TypeInfoRT *existing = info.load(std::memory_order_relaxed); existing != nullptr) {
                return existing;
            }
            TypeInfoRT *created = CreateInfo("", {}, {});
            info.store(created, std::memory_order_release);
            return created;
        }

    private:
        ContainerInfo *InitContainerInfo()
        {
            if constexpr (ContainerTraits<T>::IS_SEQUENCE) {
                using ValueType             = std::remove_cv_t<typename SequenceContainerMap<T>::ValueType>;
                containerInfo.sequenceView  = SequenceViewStatic<T>();
                containerInfo.valueTypeInfo = TypeInfoObj<ValueType>::Get()->RtInfo();
                if (containerInfo.valueTypeInfo != nullptr && static_cast<bool>(containerInfo.valueTypeInfo->registeredId)) {
                    containerInfo.valueType = containerInfo.valueTypeInfo->registeredId;
                }
                return &containerInfo;
            } else if constexpr (ContainerTraits<T>::IS_FIXED_ARRAY) {
                using ValueType              = std::remove_cv_t<typename T::value_type>;
                containerInfo.fixedArrayView = FixedArrayViewStatic<T>();
                containerInfo.valueTypeInfo  = TypeInfoObj<ValueType>::Get()->RtInfo();
                if (containerInfo.valueTypeInfo != nullptr && static_cast<bool>(containerInfo.valueTypeInfo->registeredId)) {
                    containerInfo.valueType = containerInfo.valueTypeInfo->registeredId;
                }
                return &containerInfo;
            } else if constexpr (ContainerTraits<T>::IS_OPTIONAL) {
                using ValueType             = std::remove_cv_t<typename T::value_type>;
                containerInfo.optionalView  = OptionalViewStatic<T>();
                containerInfo.valueTypeInfo = TypeInfoObj<ValueType>::Get()->RtInfo();
                if (containerInfo.valueTypeInfo != nullptr && static_cast<bool>(containerInfo.valueTypeInfo->registeredId)) {
                    containerInfo.valueType = containerInfo.valueTypeInfo->registeredId;
                }
                return &containerInfo;
            } else if constexpr (ContainerTraits<T>::IS_ASSOCIATIVE) {
                using Traits                  = AssociativeContainerMap<T>;
                using KeyType                 = std::remove_cv_t<typename Traits::KeyType>;
                using ValueType               = std::remove_cv_t<typename Traits::ValueType>;
                containerInfo.associativeView = AssociativeViewStatic<T>();
                containerInfo.keyTypeInfo     = TypeInfoObj<KeyType>::Get()->RtInfo();
                containerInfo.valueTypeInfo   = TypeInfoObj<ValueType>::Get()->RtInfo();
                if (containerInfo.keyTypeInfo != nullptr && static_cast<bool>(containerInfo.keyTypeInfo->registeredId)) {
                    containerInfo.keyType = containerInfo.keyTypeInfo->registeredId;
                }
                if (containerInfo.valueTypeInfo != nullptr && static_cast<bool>(containerInfo.valueTypeInfo->registeredId)) {
                    containerInfo.valueType = containerInfo.valueTypeInfo->registeredId;
                }
                return &containerInfo;
            }
            return nullptr;
        }

        TypeInfoRT *CreateInfo(std::string_view name, const Uuid &uuid, const Uuid &underlyingId)
        {
            return new TypeInfoRT{
                name,
                uuid,
                underlyingId,
                &TypeInfoStatic<T>(),
                InitContainerInfo(),
                TypeAllocate<T>::CTOR ? &TypeAllocate<T>::New : nullptr,
                TypeAllocate<T>::CTOR ? &TypeAllocate<T>::Construct : nullptr,
                TypeAllocate<T>::DTOR ? &TypeAllocate<T>::Delete : nullptr,
                TypeAllocate<T>::DTOR ? &TypeAllocate<T>::Destruct : nullptr,
                TypeAllocate<T>::COPY ? &TypeAllocate<T>::Copy : nullptr,
                TypeAllocate<T>::MOVE ? &TypeAllocate<T>::Move : nullptr,
                TypeAllocate<T>::COPY_ASSIGN ? &TypeAllocate<T>::CopyAssign : nullptr,
                TypeAllocate<T>::MOVE_ASSIGN ? &TypeAllocate<T>::MoveAssign : nullptr,
                TypeAllocate<T>::EQUALS ? &TypeAllocate<T>::Equals : nullptr,
                TypeAllocate<T>::ENUM ? &TypeAllocate<T>::ReadEnum : nullptr,
                TypeAllocate<T>::ENUM ? &TypeAllocate<T>::WriteEnum : nullptr
            };
        }

        std::mutex                mutex;
        std::string               ownedName;
        ContainerInfo             containerInfo;
        std::atomic<TypeInfoRT *> info{nullptr};
    };

} // namespace sky