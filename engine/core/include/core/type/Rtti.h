//
// Created by Zach Lee on 2021/12/3.
//

#pragma once

#include <core/concept/Concept.h>
#include <core/hash/Fnv1a.h>
#include <core/type/Container.h>
#include <core/util/Uuid.h>
#include <concepts>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

#ifdef _MSC_VER
#define PRETTY_FUNC __FUNCSIG__
#else
#define PRETTY_FUNC __PRETTY_FUNCTION__
#endif

namespace sky {

    template <typename T>
    constexpr std::string_view PrettyFunc()
    {
        return PRETTY_FUNC;
    }


    constexpr std::string_view GetClassNameFromPrettyFunc(std::string_view prettyFunc)
    {
#ifdef _MSC_VER
        auto t1 = prettyFunc.find_first_of(' ', prettyFunc.find("PrettyFunc<")) + 1;
        return prettyFunc.substr(t1, prettyFunc.find_last_of('>') - t1);
#else
        auto t1 = prettyFunc.find_first_not_of(' ', prettyFunc.find_first_of('=') + 1);
        return prettyFunc.substr(t1, prettyFunc.find_first_of("];", t1) - t1);
#endif
    }

    template <typename T>
    constexpr std::string_view GetClassNameWithNameSpace()
    {
        static_assert(!std::is_fundamental_v<T>);
        return GetClassNameFromPrettyFunc(PrettyFunc<T>());
    }

    enum class PrimitiveKind : uint8_t {
        NONE,
        BOOL,
        CHAR,
        INT8,
        UINT8,
        INT16,
        UINT16,
        INT32,
        UINT32,
        INT64,
        UINT64,
        FLOAT,
        DOUBLE,
        END
    };

    template <typename T>
    constexpr PrimitiveKind GetPrimitiveKind()
    {
        using U = std::remove_cv_t<T>;
        if constexpr (std::is_same_v<U, bool>) {
            return PrimitiveKind::BOOL;
        } else if constexpr (std::is_same_v<U, char>) {
            return PrimitiveKind::CHAR;
        } else if constexpr (std::is_same_v<U, int8_t>) {
            return PrimitiveKind::INT8;
        } else if constexpr (std::is_same_v<U, uint8_t>) {
            return PrimitiveKind::UINT8;
        } else if constexpr (std::is_same_v<U, int16_t>) {
            return PrimitiveKind::INT16;
        } else if constexpr (std::is_same_v<U, uint16_t>) {
            return PrimitiveKind::UINT16;
        } else if constexpr (std::is_same_v<U, int32_t>) {
            return PrimitiveKind::INT32;
        } else if constexpr (std::is_same_v<U, uint32_t>) {
            return PrimitiveKind::UINT32;
        } else if constexpr (std::is_same_v<U, int64_t>) {
            return PrimitiveKind::INT64;
        } else if constexpr (std::is_same_v<U, uint64_t>) {
            return PrimitiveKind::UINT64;
        } else if constexpr (std::is_same_v<U, float>) {
            return PrimitiveKind::FLOAT;
        } else if constexpr (std::is_same_v<U, double>) {
            return PrimitiveKind::DOUBLE;
        } else if constexpr (std::is_integral_v<U>) {
            if constexpr (sizeof(U) == 1) {
                return std::is_signed_v<U> ? PrimitiveKind::INT8 : PrimitiveKind::UINT8;
            } else if constexpr (sizeof(U) == 2) {
                return std::is_signed_v<U> ? PrimitiveKind::INT16 : PrimitiveKind::UINT16;
            } else if constexpr (sizeof(U) == 4) {
                return std::is_signed_v<U> ? PrimitiveKind::INT32 : PrimitiveKind::UINT32;
            } else if constexpr (sizeof(U) == 8) {
                return std::is_signed_v<U> ? PrimitiveKind::INT64 : PrimitiveKind::UINT64;
            }
            return PrimitiveKind::NONE;
        } else {
            return PrimitiveKind::NONE;
        }
    }

    struct StaticTypeInfo {
        const size_t        rank;
        const size_t        size;
        const bool          isFundamental;
        const bool          isVoid;
        const bool          isNullptr;
        const bool          isArithmetic;
        const bool          isFloatingPoint;
        const bool          isInteger;
        const bool          isCompound;
        const bool          isPointer;
        const bool          isMemberObjectPointer;
        const bool          isMemberFunctionPointer;
        const bool          isArray;
        const bool          isEnum;
        const bool          isUnion;
        const bool          isClass;
        const bool          isTrivial;
        const bool          isSequenceContainer;
        const bool          isAssociativeContainer;
        const size_t        alignment;
        const PrimitiveKind primitiveKind;
        const bool          isSigned;
        const bool          isFixedArray;
        const bool          isOptional;
    };

    struct SequenceViewBase {
        virtual ~SequenceViewBase() = default;
        virtual size_t      Count(const void *ptr) const = 0;
        virtual void       *Emplace(void *ptr) = 0;
        virtual void       *GetByIndex(void *ptr, size_t idx) = 0;
        virtual const void *GetConstByIndex(const void *ptr, size_t idx) const = 0;
        virtual void        EraseByIndex(void *ptr, size_t idx) = 0;
        virtual void        Clear(void *ptr) = 0;
        virtual void        Reserve(void *ptr, size_t count) = 0;
        virtual void        ForEachConst(const void *ptr, void (*fn)(const void *elem, void *user), void *user) const = 0;
    };

    template <typename T>
    struct SequenceView : public SequenceViewBase {
        using ValueType = typename T::value_type;

        size_t Count(const void *ptr) const override
        {
            return ptr != nullptr ? static_cast<const T *>(ptr)->size() : 0;
        }

        void *Emplace(void *ptr) override
        {
            if (ptr == nullptr) {
                return nullptr;
            }
            if constexpr (std::is_default_constructible_v<ValueType>) {
                auto *ct = static_cast<T *>(ptr);
                ct->insert(ct->end(), ValueType{});
                return &ct->back();
            }
            return nullptr;
        }

        void EraseByIndex(void *ptr, size_t idx) override
        {
            if (ptr == nullptr) {
                return;
            }
            auto *ct = static_cast<T *>(ptr);
            if (idx >= ct->size()) {
                return;
            }
            auto iter = ct->begin();
            std::advance(iter, idx);
            ct->erase(iter);
        }

        void *GetByIndex(void *ptr, size_t idx) override
        {
            if (ptr == nullptr) {
                return nullptr;
            }
            auto *ct = static_cast<T *>(ptr);
            if (idx >= ct->size()) {
                return nullptr;
            }
            auto iter = ct->begin();
            std::advance(iter, idx);
            return std::addressof(*iter);
        }

        const void *GetConstByIndex(const void *ptr, size_t idx) const override
        {
            if (ptr == nullptr) {
                return nullptr;
            }
            const auto *ct = static_cast<const T *>(ptr);
            if (idx >= ct->size()) {
                return nullptr;
            }
            auto iter = ct->begin();
            std::advance(iter, idx);
            return std::addressof(*iter);
        }

        void Clear(void *ptr) override
        {
            if (ptr != nullptr) {
                static_cast<T *>(ptr)->clear();
            }
        }

        void Reserve(void *ptr, size_t count) override
        {
            if (ptr == nullptr) {
                return;
            }
            if constexpr (requires(T &c, size_t n) { c.reserve(n); }) {
                static_cast<T *>(ptr)->reserve(count);
            }
        }

        void ForEachConst(const void *ptr, void (*fn)(const void *elem, void *user), void *user) const override
        {
            if (ptr == nullptr || fn == nullptr) {
                return;
            }
            for (const auto &elem : *static_cast<const T *>(ptr)) {
                fn(std::addressof(elem), user);
            }
        }
    };

    struct FixedArrayViewBase {
        virtual ~FixedArrayViewBase()                                                                = default;
        virtual size_t      Count() const                                                            = 0;
        virtual void       *GetByIndex(void *ptr, size_t idx)                                        = 0;
        virtual const void *GetConstByIndex(const void *ptr, size_t idx) const                       = 0;
        virtual void        ForEachConst(const void *ptr, void (*fn)(const void *, void *), void *u) const = 0;
    };

    template <typename T>
    struct FixedArrayView : public FixedArrayViewBase {
        size_t Count() const override
        {
            return std::tuple_size_v<T>;
        }

        void *GetByIndex(void *ptr, size_t idx) override
        {
            if (ptr == nullptr || idx >= std::tuple_size_v<T>) {
                return nullptr;
            }
            return std::addressof((*static_cast<T *>(ptr))[idx]);
        }

        const void *GetConstByIndex(const void *ptr, size_t idx) const override
        {
            if (ptr == nullptr || idx >= std::tuple_size_v<T>) {
                return nullptr;
            }
            return std::addressof((*static_cast<const T *>(ptr))[idx]);
        }

        void ForEachConst(const void *ptr, void (*fn)(const void *elem, void *user), void *user) const override
        {
            if (ptr == nullptr || fn == nullptr) {
                return;
            }
            for (const auto &elem : *static_cast<const T *>(ptr)) {
                fn(std::addressof(elem), user);
            }
        }
    };

    struct OptionalViewBase {
        virtual ~OptionalViewBase()                          = default;
        virtual bool        HasValue(const void *ptr) const  = 0;
        virtual void       *GetValue(void *ptr)              = 0;
        virtual const void *GetConstValue(const void *ptr) const = 0;
        virtual void       *EmplaceDefault(void *ptr)        = 0;
        virtual void        Reset(void *ptr)                 = 0;
    };

    template <typename T>
    struct OptionalView : public OptionalViewBase {
        using ValueType = typename T::value_type;

        bool HasValue(const void *ptr) const override
        {
            return ptr != nullptr && static_cast<const T *>(ptr)->has_value();
        }

        void *GetValue(void *ptr) override
        {
            if (ptr == nullptr) {
                return nullptr;
            }
            auto *opt = static_cast<T *>(ptr);
            return opt->has_value() ? std::addressof(opt->value()) : nullptr;
        }

        const void *GetConstValue(const void *ptr) const override
        {
            if (ptr == nullptr) {
                return nullptr;
            }
            const auto *opt = static_cast<const T *>(ptr);
            return opt->has_value() ? std::addressof(opt->value()) : nullptr;
        }

        void *EmplaceDefault(void *ptr) override
        {
            if (ptr == nullptr) {
                return nullptr;
            }
            if constexpr (std::is_default_constructible_v<ValueType>) {
                auto *opt = static_cast<T *>(ptr);
                opt->emplace();
                return std::addressof(opt->value());
            }
            return nullptr;
        }

        void Reset(void *ptr) override
        {
            if (ptr != nullptr) {
                static_cast<T *>(ptr)->reset();
            }
        }
    };

    struct AssociativeViewBase {
        virtual ~AssociativeViewBase()                                                                               = default;
        virtual bool        IsMap() const                                                                            = 0;
        virtual size_t      Count(const void *ptr) const                                                             = 0;
        virtual void        Clear(void *ptr)                                                                         = 0;
        virtual void       *Find(void *ptr, const void *key)                                                         = 0;
        virtual const void *FindConst(const void *ptr, const void *key) const                                        = 0;
        virtual void       *EmplaceDefault(void *ptr, const void *key)                                               = 0;
        virtual bool        InsertKey(void *ptr, const void *key)                                                    = 0;
        virtual bool        Erase(void *ptr, const void *key)                                                        = 0;
        virtual void        ForEachConst(const void *ptr, void (*fn)(const void *key, const void *val, void *user), void *user) const = 0;
    };

    template <typename T>
    struct AssociativeView : public AssociativeViewBase {
        using Traits    = AssociativeContainerMap<T>;
        using KeyType   = typename Traits::KeyType;
        using ValueType = typename Traits::ValueType;

        bool IsMap() const override
        {
            return Traits::IS_MAP;
        }

        size_t Count(const void *ptr) const override
        {
            return ptr != nullptr ? static_cast<const T *>(ptr)->size() : 0;
        }

        void Clear(void *ptr) override
        {
            if (ptr != nullptr) {
                static_cast<T *>(ptr)->clear();
            }
        }

        void *Find(void *ptr, const void *key) override
        {
            if (ptr == nullptr || key == nullptr) {
                return nullptr;
            }
            auto *ct = static_cast<T *>(ptr);
            auto  it = ct->find(*static_cast<const KeyType *>(key));
            if (it == ct->end()) {
                return nullptr;
            }
            if constexpr (Traits::IS_MAP) {
                return std::addressof(it->second);
            } else {
                // Set keys are immutable in-place; callers must use FindConst.
                return nullptr;
            }
        }

        const void *FindConst(const void *ptr, const void *key) const override
        {
            if (ptr == nullptr || key == nullptr) {
                return nullptr;
            }
            const auto *ct = static_cast<const T *>(ptr);
            auto        it = ct->find(*static_cast<const KeyType *>(key));
            if (it == ct->end()) {
                return nullptr;
            }
            if constexpr (Traits::IS_MAP) {
                return std::addressof(it->second);
            } else {
                return std::addressof(*it);
            }
        }

        void *EmplaceDefault(void *ptr, const void *key) override
        {
            if (ptr == nullptr || key == nullptr) {
                return nullptr;
            }
            if constexpr (Traits::IS_MAP) {
                if constexpr (std::is_copy_constructible_v<KeyType> && std::is_default_constructible_v<ValueType>) {
                    auto       *ct       = static_cast<T *>(ptr);
                    auto [it, inserted] = ct->try_emplace(*static_cast<const KeyType *>(key));
                    (void)inserted;
                    return std::addressof(it->second);
                }
            }
            return nullptr;
        }

        bool InsertKey(void *ptr, const void *key) override
        {
            if (ptr == nullptr || key == nullptr) {
                return false;
            }
            if constexpr (Traits::IS_MAP) {
                return EmplaceDefault(ptr, key) != nullptr;
            } else {
                if constexpr (std::is_copy_constructible_v<KeyType>) {
                    static_cast<T *>(ptr)->insert(*static_cast<const KeyType *>(key));
                    return true;
                }
                return false;
            }
        }

        bool Erase(void *ptr, const void *key) override
        {
            if (ptr == nullptr || key == nullptr) {
                return false;
            }
            return static_cast<T *>(ptr)->erase(*static_cast<const KeyType *>(key)) > 0;
        }

        void ForEachConst(const void *ptr, void (*fn)(const void *key, const void *val, void *user), void *user) const override
        {
            if (ptr == nullptr || fn == nullptr) {
                return;
            }
            for (const auto &entry : *static_cast<const T *>(ptr)) {
                if constexpr (Traits::IS_MAP) {
                    fn(std::addressof(entry.first), std::addressof(entry.second), user);
                } else {
                    fn(std::addressof(entry), nullptr, user);
                }
            }
        }
    };

    struct TypeInfoRT;

    struct ContainerInfo {
        SequenceViewBase    *sequenceView    = nullptr;
        Uuid                 valueType;
        Uuid                 keyType;
        const TypeInfoRT    *valueTypeInfo   = nullptr;
        const TypeInfoRT    *keyTypeInfo     = nullptr;
        FixedArrayViewBase  *fixedArrayView  = nullptr;
        OptionalViewBase    *optionalView    = nullptr;
        AssociativeViewBase *associativeView = nullptr;

        const Uuid &GetValueTypeId() const;
        const Uuid &GetKeyTypeId() const;
    };

    using DestructorDelete = void (*)(void *ptr);
    using Destructor       = void (*)(void *ptr);
    using ConstructorNew   = void *(*)();
    using ConstructorPlace = void (*)(void *ptr);
    using CopyFn           = void (*)(const void *src, void *dst);
    using MoveFn           = void (*)(void *src, void *dst);
    using CopyAssignFn     = void (*)(const void *src, void *dst);
    using MoveAssignFn     = void (*)(void *src, void *dst);
    using EqualsFn         = bool (*)(const void *lhs, const void *rhs);
    using ReadEnumFn       = bool (*)(const void *src, int64_t &outSigned, uint64_t &outUnsigned);
    using WriteEnumFn      = bool (*)(void *dst, int64_t rawSigned);

    struct TypeInfoRT {
        std::string_view      name;
        Uuid                  registeredId;
        Uuid                  underlyingTypeId;
        const StaticTypeInfo *staticInfo    = nullptr;
        ContainerInfo        *containerInfo = nullptr;
        ConstructorNew        newFunc       = nullptr;
        ConstructorPlace      placeFunc     = nullptr;
        DestructorDelete      deleteFunc    = nullptr;
        Destructor            destructor    = nullptr;
        CopyFn                copy          = nullptr;
        MoveFn                move          = nullptr;
        CopyAssignFn          copyAssign    = nullptr;
        MoveAssignFn          moveAssign    = nullptr;
        EqualsFn              equals        = nullptr;
        ReadEnumFn            readEnum      = nullptr;
        WriteEnumFn           writeEnum     = nullptr;
    };

    inline const Uuid &ContainerInfo::GetValueTypeId() const
    {
        if (valueTypeInfo != nullptr && static_cast<bool>(valueTypeInfo->registeredId)) {
            return valueTypeInfo->registeredId;
        }
        return valueType;
    }

    inline const Uuid &ContainerInfo::GetKeyTypeId() const
    {
        if (keyTypeInfo != nullptr && static_cast<bool>(keyTypeInfo->registeredId)) {
            return keyTypeInfo->registeredId;
        }
        return keyType;
    }

    // There may be different values on different platforms, limited to runtime and not persistent.
    template <typename T>
    static constexpr uint64_t RuntimeTypeId()
    {
        return Fnv1a64(PrettyFunc<T>());
    }

    inline Uuid MakeTypeId(std::string_view name)
    {
        return Uuid::CreateWithSeed(Fnv1a32(name));
    }

    template <typename T>
    constexpr bool IsEqualityComparable()
    {
        using U = std::remove_cv_t<T>;
        if constexpr (std::is_void_v<U> || std::is_array_v<U>) {
            return false;
        } else if constexpr (ContainerTraits<U>::IS_SEQUENCE || ContainerTraits<U>::IS_FIXED_ARRAY) {
            if constexpr (requires { typename U::value_type; }) {
                return IsEqualityComparable<typename U::value_type>() &&
                       requires(const U &a, const U &b) {
                           { a == b } -> std::convertible_to<bool>;
                       };
            } else {
                return false;
            }
        } else if constexpr (ContainerTraits<U>::IS_ASSOCIATIVE) {
            if constexpr (requires { typename U::key_type; typename U::mapped_type; }) {
                return IsEqualityComparable<typename U::key_type>() && IsEqualityComparable<typename U::mapped_type>() &&
                       requires(const U &a, const U &b) {
                           { a == b } -> std::convertible_to<bool>;
                       };
            } else if constexpr (requires { typename U::value_type; }) {
                return IsEqualityComparable<typename U::value_type>() &&
                       requires(const U &a, const U &b) {
                           { a == b } -> std::convertible_to<bool>;
                       };
            } else {
                return false;
            }
        } else if constexpr (requires { typename U::first_type; typename U::second_type; }) {
            return IsEqualityComparable<typename U::first_type>() && IsEqualityComparable<typename U::second_type>() &&
                   requires(const U &a, const U &b) {
                       { a == b } -> std::convertible_to<bool>;
                   };
        } else if constexpr (requires(const U &x) { x.has_value(); *x; }) {
            return IsEqualityComparable<std::remove_cvref_t<decltype(*std::declval<const U &>())>>() &&
                   requires(const U &a, const U &b) {
                       { a == b } -> std::convertible_to<bool>;
                   };
        } else {
            return requires(const U &a, const U &b) {
                { a == b } -> std::convertible_to<bool>;
            };
        }
    }

    template <typename T>
    struct TypeAllocate {
        static constexpr bool CTOR        = std::is_default_constructible_v<T>;
        static constexpr bool DTOR        = std::is_destructible_v<T>;
        static constexpr bool COPY        = std::is_copy_constructible_v<T>;
        static constexpr bool MOVE        = std::is_move_constructible_v<T>;
        static constexpr bool COPY_ASSIGN = std::is_copy_assignable_v<T>;
        static constexpr bool MOVE_ASSIGN = std::is_move_assignable_v<T>;
        static constexpr bool EQUALS      = IsEqualityComparable<T>();
        static constexpr bool ENUM        = std::is_enum_v<T>;

        static void Construct(void *ptr)
        {
            if constexpr (CTOR) {
                new (ptr) T{};
            }
        }

        static void Destruct(void *ptr)
        {
            if constexpr (DTOR) {
                if (T *p = static_cast<T *>(ptr); p != nullptr) {
                    p->~T();
                }
            }
        }

        static void *New()
        {
            if constexpr (CTOR) {
                return new T();
            }
            return nullptr;
        }

        static void Delete(void *ptr)
        {
            if constexpr (DTOR) {
                if (T *p = static_cast<T *>(ptr); p != nullptr) {
                    delete p;
                }
            }
        }

        static void Copy(const void *src, void *dst)
        {
            if constexpr (COPY) {
                new (dst) T(*static_cast<const T *>(src));
            }
        }

        static void Move(void *src, void *dst)
        {
            if constexpr (MOVE) {
                new (dst) T(std::move(*static_cast<T *>(src)));
            }
        }

        static void CopyAssign(const void *src, void *dst)
        {
            if constexpr (COPY_ASSIGN) {
                *static_cast<T *>(dst) = *static_cast<const T *>(src);
            }
        }

        static void MoveAssign(void *src, void *dst)
        {
            if constexpr (MOVE_ASSIGN) {
                *static_cast<T *>(dst) = std::move(*static_cast<T *>(src));
            }
        }

        static bool Equals(const void *lhs, const void *rhs)
        {
            if constexpr (EQUALS) {
                if (lhs == nullptr || rhs == nullptr) {
                    return lhs == rhs;
                }
                return static_cast<bool>(*static_cast<const T *>(lhs) == *static_cast<const T *>(rhs));
            }
            return false;
        }

        static bool ReadEnum(const void *src, int64_t &outSigned, uint64_t &outUnsigned)
        {
            if constexpr (ENUM) {
                if (src == nullptr) {
                    return false;
                }
                using Underlying = std::underlying_type_t<T>;
                const auto raw   = static_cast<Underlying>(*static_cast<const T *>(src));
                outSigned        = static_cast<int64_t>(raw);
                outUnsigned      = static_cast<uint64_t>(raw);
                return true;
            }
            return false;
        }

        static bool WriteEnum(void *dst, int64_t rawSigned)
        {
            if constexpr (ENUM) {
                if (dst == nullptr) {
                    return false;
                }
                using Underlying        = std::underlying_type_t<T>;
                *static_cast<T *>(dst)  = static_cast<T>(static_cast<Underlying>(rawSigned));
                return true;
            }
            return false;
        }
    };
} // namespace sky
