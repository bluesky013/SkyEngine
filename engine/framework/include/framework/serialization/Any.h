//
// Created by Zach Lee on 2021/12/9.
//

#pragma once

#include <core/type/Rtti.h>
#include <core/type/TypeInfo.h>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

namespace sky {

    namespace detail {
        template <typename T>
        struct IsReferenceWrapper : std::false_type {};

        template <typename T>
        struct IsReferenceWrapper<std::reference_wrapper<T>> : std::true_type {};

        inline bool SameTypeInfo(const TypeInfoRT *lhs, const TypeInfoRT *rhs)
        {
            if (lhs == nullptr || rhs == nullptr) {
                return false;
            }
            return lhs == rhs || (static_cast<bool>(lhs->registeredId) && lhs->registeredId == rhs->registeredId);
        }
    } // namespace detail

    class Any {
    public:
        static constexpr uint32_t BLOCK_SIZE       = 32 - sizeof(void *);
        static constexpr size_t   INLINE_ALIGNMENT = alignof(void *);

        Any() : data{0}, info(nullptr)
        {
        }

        template <typename T, typename... Args>
        explicit Any(std::in_place_type_t<T>, Args &&...args) : data{0}, info(TypeInfoObj<std::remove_cv_t<T>>::Get()->RtInfo())
        {
            using ValueType = std::remove_cv_t<T>;
            if (!CheckMemory()) {
                info = nullptr;
                return;
            }
            if constexpr (std::is_constructible_v<ValueType, Args...>) {
                new (Data()) ValueType(std::forward<Args>(args)...);
            } else {
                new (Data()) ValueType{std::forward<Args>(args)...};
            }
        }

        template <typename T>
        explicit Any(std::reference_wrapper<T> ref) : Any(std::in_place_type<T *>, &ref.get())
        {
        }

        template <typename T,
                  typename Decayed = std::decay_t<T>,
                  typename         = std::enable_if_t<!std::is_same_v<Decayed, Any> && !detail::IsReferenceWrapper<Decayed>::value>>
        explicit Any(T &&t) : Any(std::in_place_type<Decayed>, std::forward<T>(t))
        {
        }

        ~Any()
        {
            Destructor();
        }

        Any(const Any &any) : data{0}, info(nullptr)
        {
            CopyFrom(any);
        }

        Any &operator=(const Any &any)
        {
            if (this == &any) {
                return *this;
            }
            Destructor();
            CopyFrom(any);
            return *this;
        }

        Any(Any &&any) noexcept : data{0}, info(nullptr)
        {
            MoveFrom(any);
        }

        Any &operator=(Any &&any) noexcept
        {
            if (this == &any) {
                return *this;
            }
            Destructor();
            MoveFrom(any);
            return *this;
        }

        void *Data();

        const void *Data() const;

        template <typename T>
        T *GetAs()
        {
            return const_cast<T *>(std::as_const(*this).GetAsConst<T>());
        }

        template <typename T>
        const T *GetAsConst() const
        {
            if (info == nullptr) {
                return nullptr;
            }
            const auto *target = TypeInfoObj<std::remove_cv_t<T>>::Get()->RtInfo();
            if (detail::SameTypeInfo(info, target)) {
                return static_cast<const T *>(Data());
            }
            return nullptr;
        }

        bool TryReadEnumInt64(int64_t &out) const;
        bool TryReadEnumUint64(uint64_t &out) const;

        bool Equals(const Any &other) const;

        static bool EqualsRaw(const TypeInfoRT *type, const void *lhs, const void *rhs);

        const TypeInfoRT *Info() const
        {
            return info;
        }

        static Any Create(const TypeInfoRT *info, const void *value);
        static Any CreateEnum(const TypeInfoRT *info, int64_t raw);

        explicit operator bool() const
        {
            return Data() != nullptr;
        }

    private:
        static bool IsHeapAllocated(const TypeInfoRT *typeInfo);

        bool CheckMemory();
        void Destructor();
        void MoveFrom(Any &any) noexcept;
        void CopyFrom(const Any &any);

        union {
            uint8_t data[BLOCK_SIZE];
            void   *ptr;
        };
        const TypeInfoRT *info = nullptr;
    };

    class AnyConstRef {
    public:
        AnyConstRef() = default;
        AnyConstRef(const void *inData, const TypeInfoRT *inInfo) : data(inData), info(inInfo)
        {
        }
        explicit AnyConstRef(const Any &any) : data(any.Data()), info(any.Info())
        {
        }

        template <typename T>
        static AnyConstRef From(const T &value)
        {
            return AnyConstRef(std::addressof(value), TypeInfo<T>::RtInfo());
        }

        const void *Data() const
        {
            return data;
        }

        const TypeInfoRT *Info() const
        {
            return info;
        }

        template <typename T>
        const T *GetAsConst() const
        {
            if (data == nullptr || info == nullptr) {
                return nullptr;
            }
            const auto *target = TypeInfoObj<std::remove_cv_t<T>>::Get()->RtInfo();
            return detail::SameTypeInfo(info, target) ? static_cast<const T *>(data) : nullptr;
        }

        Any ToAny() const
        {
            return Any::Create(info, data);
        }

        explicit operator bool() const
        {
            return data != nullptr && info != nullptr;
        }

    private:
        const void       *data = nullptr;
        const TypeInfoRT *info = nullptr;
    };

    class AnyRef {
    public:
        AnyRef() = default;
        AnyRef(void *inData, const TypeInfoRT *inInfo) : data(inData), info(inInfo)
        {
        }
        explicit AnyRef(Any &any) : data(any.Data()), info(any.Info())
        {
        }

        template <typename T>
        static AnyRef From(T &value)
        {
            return AnyRef(std::addressof(value), TypeInfo<T>::RtInfo());
        }

        void *Data() const
        {
            return data;
        }

        const TypeInfoRT *Info() const
        {
            return info;
        }

        template <typename T>
        T *GetAs() const
        {
            if (data == nullptr || info == nullptr) {
                return nullptr;
            }
            const auto *target = TypeInfoObj<std::remove_cv_t<T>>::Get()->RtInfo();
            return detail::SameTypeInfo(info, target) ? static_cast<T *>(data) : nullptr;
        }

        template <typename T>
        const T *GetAsConst() const
        {
            return GetAs<T>();
        }

        AnyConstRef AsConst() const
        {
            return AnyConstRef(data, info);
        }

        Any ToAny() const
        {
            return Any::Create(info, data);
        }

        explicit operator bool() const
        {
            return data != nullptr && info != nullptr;
        }

    private:
        void             *data = nullptr;
        const TypeInfoRT *info = nullptr;
    };

} // namespace sky