//
// Created by Zach Lee on 2021/12/9.
//

#pragma once

#include <core/logger/Logger.h>
#include <core/type/Type.h>
#include <deque>
#include <framework/serialization/Any.h>
#include <framework/serialization/PropertyCommon.h>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sky {
    class JsonInputArchive;
    class JsonOutputArchive;

    class BinaryInputArchive;
    class BinaryOutputArchive;

    namespace serialize {
        using PropertyMap = std::unordered_map<uint32_t, Any>;

        enum class RegistrationError : uint8_t {
            OK,
            DUPLICATE_MEMBER,
            DUPLICATE_ENUM,
            DUPLICATE_FUNCTION,
            INCOMPLETE_MEMBERS,
            END
        };

        struct RegistrationStatus {
            RegistrationError code = RegistrationError::OK;
            std::string       memberKey;

            explicit operator bool() const
            {
                return code == RegistrationError::OK;
            }
        };

        using SetterFn        = bool (*)(void *ptr, const void *);
        using GetterFn        = Any (*)(void *ptr);
        using GetterConstFn   = Any (*)(const void *ptr);
        using ValueChangedFn  = void (*)(void *ptr);
        using AddressFn       = void *(*)(void *ptr);
        using ConstructibleFn = bool (*)(Any *);
        using ConstructFn     = Any (*)(Any *);
        using JsonInFn        = void (*)(void *p, JsonInputArchive &archive);
        using JsonOutFn       = void (*)(const void *p, JsonOutputArchive &archive);
        using BinaryInFn      = void (*)(void *p, BinaryInputArchive &archive);
        using BinaryOutFn     = void (*)(const void *p, BinaryOutputArchive &archive);
        using MemberFun       = Any (*)(void *ptr, Any *);
        using CheckMemberFunc = bool (*)(Any *);
        using TypeInfoList    = std::vector<const TypeInfoRT *>;

        struct TypeMemberNode {
            const TypeInfoRT *info = nullptr;
            const bool        isConst;
            const bool        isStatic;
            SetterFn          setterFn       = nullptr;
            GetterFn          getterFn       = nullptr;
            GetterConstFn     getterConstFn  = nullptr;
            ValueChangedFn    valueChangedFn = nullptr;
            PropertyMap       properties;
            // Only mutable direct members expose storage; callers must validate the complete owner and field types.
            AddressFn addressFn = nullptr;
        };

        struct ConstructNode {
            const uint32_t  argsNum;
            ConstructibleFn checkFn     = nullptr;
            ConstructFn     constructFn = nullptr;
            TypeInfoList    argTypes;
        };

        struct MemberFunctionNode {
            const uint32_t    argsNum;
            CheckMemberFunc   checkFn    = nullptr;
            MemberFun         memberFun  = nullptr;
            TypeInfoList      argTypes;
            bool              isConst    = false;
            const TypeInfoRT *returnType = nullptr;
        };

        struct SerializationNode {
            JsonInFn    jsonLoad   = nullptr;
            JsonOutFn   jsonSave   = nullptr;
            BinaryInFn  binaryLoad = nullptr;
            BinaryOutFn binarySave = nullptr;
        };

        // Insertion-ordered, pointer-stable map owning null-terminated string keys.
        class OrderedMemberMap {
        public:
            using value_type      = std::pair<const std::string_view, TypeMemberNode>;
            using iterator        = std::deque<value_type>::iterator;
            using const_iterator  = std::deque<value_type>::const_iterator;
            using size_type       = size_t;

            OrderedMemberMap() = default;

            OrderedMemberMap(const OrderedMemberMap &other)
            {
                for (const auto &[key, value] : other.entries) {
                    emplace(key, value);
                }
            }

            OrderedMemberMap &operator=(const OrderedMemberMap &other)
            {
                if (this == &other) {
                    return *this;
                }
                clear();
                for (const auto &[key, value] : other.entries) {
                    emplace(key, value);
                }
                return *this;
            }

            OrderedMemberMap(OrderedMemberMap &&) noexcept            = default;
            OrderedMemberMap &operator=(OrderedMemberMap &&) noexcept = default;

            iterator begin() noexcept { return entries.begin(); }
            iterator end() noexcept { return entries.end(); }
            const_iterator begin() const noexcept { return entries.begin(); }
            const_iterator end() const noexcept { return entries.end(); }
            const_iterator cbegin() const noexcept { return entries.cbegin(); }
            const_iterator cend() const noexcept { return entries.cend(); }

            size_type size() const noexcept { return entries.size(); }
            bool empty() const noexcept { return entries.empty(); }

            void clear() noexcept
            {
                index.clear();
                entries.clear();
                keyStorage.clear();
            }

            iterator find(std::string_view key)
            {
                const auto it = index.find(key);
                return it == index.end() ? entries.end() : entries.begin() + static_cast<std::ptrdiff_t>(it->second);
            }

            const_iterator find(std::string_view key) const
            {
                const auto it = index.find(key);
                return it == index.end() ? entries.end() : entries.begin() + static_cast<std::ptrdiff_t>(it->second);
            }

            bool contains(std::string_view key) const
            {
                return index.find(key) != index.end();
            }

            size_type count(std::string_view key) const
            {
                return contains(key) ? 1 : 0;
            }

            TypeMemberNode &at(std::string_view key)
            {
                const auto it = index.find(key);
                SKY_ASSERT(it != index.end());
                return entries[it->second].second;
            }

            const TypeMemberNode &at(std::string_view key) const
            {
                const auto it = index.find(key);
                SKY_ASSERT(it != index.end());
                return entries[it->second].second;
            }

            std::pair<iterator, bool> emplace(std::string_view key, TypeMemberNode value)
            {
                if (const auto existing = index.find(key); existing != index.end()) {
                    return {entries.begin() + static_cast<std::ptrdiff_t>(existing->second), false};
                }
                const size_t pos = entries.size();
                keyStorage.emplace_back(key);
                const std::string_view ownedKey(keyStorage.back());
                entries.emplace_back(ownedKey, std::move(value));
                index.emplace(ownedKey, pos);
                return {entries.begin() + static_cast<std::ptrdiff_t>(pos), true};
            }

        private:
            std::deque<std::string>                keyStorage;
            std::deque<value_type>                 entries;
            std::unordered_map<std::string_view, size_t> index;
        };

        // Insertion-ordered enum table owning null-terminated enum label strings.
        class OrderedEnumMap {
        public:
            using value_type     = std::pair<const uint64_t, std::string_view>;
            using iterator       = std::deque<value_type>::iterator;
            using const_iterator = std::deque<value_type>::const_iterator;
            using size_type      = size_t;

            OrderedEnumMap() = default;

            OrderedEnumMap(const OrderedEnumMap &other)
            {
                for (const auto &[key, name] : other.entries) {
                    emplace(key, name);
                }
            }

            OrderedEnumMap &operator=(const OrderedEnumMap &other)
            {
                if (this == &other) {
                    return *this;
                }
                clear();
                for (const auto &[key, name] : other.entries) {
                    emplace(key, name);
                }
                return *this;
            }

            OrderedEnumMap(OrderedEnumMap &&) noexcept            = default;
            OrderedEnumMap &operator=(OrderedEnumMap &&) noexcept = default;

            iterator begin() noexcept { return entries.begin(); }
            iterator end() noexcept { return entries.end(); }
            const_iterator begin() const noexcept { return entries.begin(); }
            const_iterator end() const noexcept { return entries.end(); }
            const_iterator cbegin() const noexcept { return entries.cbegin(); }
            const_iterator cend() const noexcept { return entries.cend(); }

            size_type size() const noexcept { return entries.size(); }
            bool empty() const noexcept { return entries.empty(); }

            void clear() noexcept
            {
                index.clear();
                entries.clear();
                nameStorage.clear();
            }

            iterator find(uint64_t key)
            {
                const auto it = index.find(key);
                return it == index.end() ? entries.end() : entries.begin() + static_cast<std::ptrdiff_t>(it->second);
            }

            const_iterator find(uint64_t key) const
            {
                const auto it = index.find(key);
                return it == index.end() ? entries.end() : entries.begin() + static_cast<std::ptrdiff_t>(it->second);
            }

            bool contains(uint64_t key) const
            {
                return index.find(key) != index.end();
            }

            size_type count(uint64_t key) const
            {
                return contains(key) ? 1 : 0;
            }

            std::string_view at(uint64_t key) const
            {
                const auto it = index.find(key);
                SKY_ASSERT(it != index.end());
                return entries[it->second].second;
            }

            std::pair<iterator, bool> emplace(uint64_t key, std::string_view name)
            {
                if (const auto existing = index.find(key); existing != index.end()) {
                    return {entries.begin() + static_cast<std::ptrdiff_t>(existing->second), false};
                }
                const size_t pos = entries.size();
                nameStorage.emplace_back(name);
                const std::string_view ownedName(nameStorage.back());
                entries.emplace_back(key, ownedName);
                index.emplace(key, pos);
                return {entries.begin() + static_cast<std::ptrdiff_t>(pos), true};
            }

        private:
            std::deque<std::string>             nameStorage;
            std::deque<value_type>              entries;
            std::unordered_map<uint64_t, size_t> index;
        };

        // Insertion-ordered, pointer-stable function map owning null-terminated function names.
        class OrderedFunctionMap {
        public:
            using value_type     = std::pair<const std::string_view, MemberFunctionNode>;
            using iterator       = std::deque<value_type>::iterator;
            using const_iterator = std::deque<value_type>::const_iterator;
            using size_type      = size_t;

            OrderedFunctionMap() = default;

            OrderedFunctionMap(const OrderedFunctionMap &other)
            {
                for (const auto &[key, value] : other.entries) {
                    emplace(key, value);
                }
            }

            OrderedFunctionMap &operator=(const OrderedFunctionMap &other)
            {
                if (this == &other) {
                    return *this;
                }
                clear();
                for (const auto &[key, value] : other.entries) {
                    emplace(key, value);
                }
                return *this;
            }

            OrderedFunctionMap(OrderedFunctionMap &&) noexcept            = default;
            OrderedFunctionMap &operator=(OrderedFunctionMap &&) noexcept = default;

            iterator begin() noexcept { return entries.begin(); }
            iterator end() noexcept { return entries.end(); }
            const_iterator begin() const noexcept { return entries.begin(); }
            const_iterator end() const noexcept { return entries.end(); }
            const_iterator cbegin() const noexcept { return entries.cbegin(); }
            const_iterator cend() const noexcept { return entries.cend(); }

            size_type size() const noexcept { return entries.size(); }
            bool empty() const noexcept { return entries.empty(); }

            void clear() noexcept
            {
                index.clear();
                entries.clear();
                keyStorage.clear();
            }

            iterator find(std::string_view key)
            {
                const auto it = index.find(key);
                return it == index.end() ? entries.end() : entries.begin() + static_cast<std::ptrdiff_t>(it->second);
            }

            const_iterator find(std::string_view key) const
            {
                const auto it = index.find(key);
                return it == index.end() ? entries.end() : entries.begin() + static_cast<std::ptrdiff_t>(it->second);
            }

            bool contains(std::string_view key) const
            {
                return index.find(key) != index.end();
            }

            std::pair<iterator, bool> emplace(std::string_view key, MemberFunctionNode value)
            {
                if (const auto existing = index.find(key); existing != index.end()) {
                    return {entries.begin() + static_cast<std::ptrdiff_t>(existing->second), false};
                }
                const size_t pos = entries.size();
                keyStorage.emplace_back(key);
                const std::string_view ownedKey(keyStorage.back());
                entries.emplace_back(ownedKey, std::move(value));
                index.emplace(ownedKey, pos);
                return {entries.begin() + static_cast<std::ptrdiff_t>(pos), true};
            }

        private:
            std::deque<std::string>                      keyStorage;
            std::deque<value_type>                       entries;
            std::unordered_map<std::string_view, size_t> index;
        };

        using MemberMap     = OrderedMemberMap;
        using FunctionMap   = OrderedFunctionMap;
        using EnumMap       = OrderedEnumMap;
        using ConstructList = std::list<ConstructNode>;
        struct EnumValueRange {
            uint64_t first = 0, end = 0;
        };

    } // namespace serialize
    struct TypeNode {
        const TypeInfoRT                        *base = nullptr;
        const TypeInfoRT                        *info = nullptr;
        serialize::MemberMap                     members;
        serialize::EnumMap                       enums;
        serialize::PropertyMap                   properties;
        serialize::ConstructList                 constructList;
        serialize::SerializationNode             serialization;
        serialize::FunctionMap                   functions;
        std::optional<serialize::EnumValueRange> enumRange;
        serialize::RegistrationStatus            registrationStatus;
    };

    template <auto Func, typename Archive>
    auto SerializationInArchive()
    {
        using Type    = decltype(Func);
        using RetType = void (*)(void *p, Archive &archive);
        if constexpr (std::is_member_function_pointer_v<Type>) {
            using Cls = typename FuncTraits<Type>::CLASS_TYPE;
            return RetType{[](void *p, Archive &archive) {
                Cls *ptr = static_cast<Cls *>(p);
                std::invoke(Func, ptr, archive);
            }};
        } else {
            using Args = typename FuncTraits<Type>::ARGS_TYPE;
            using Cls  = std::remove_const_t<std::remove_reference_t<typename std::tuple_element_t<0, Args>>>;
            return RetType{[](void *p, Archive &archive) {
                Cls *ptr = static_cast<Cls *>(p);
                std::invoke(Func, *ptr, archive);
            }};
        }
    }

    template <auto Func, typename Archive>
    auto SerializationOutArchive()
    {
        using Type    = decltype(Func);
        using RetType = void (*)(const void *p, Archive &archive);
        if constexpr (std::is_member_function_pointer_v<Type>) {
            using Cls = typename FuncTraits<Type>::CLASS_TYPE;
            return RetType{[](const void *p, Archive &archive) {
                const Cls *ptr = static_cast<const Cls *>(p);
                std::invoke(Func, ptr, archive);
            }};
        } else {
            using Args = typename FuncTraits<Type>::ARGS_TYPE;
            using Cls  = std::remove_const_t<std::remove_reference_t<typename std::tuple_element_t<0, Args>>>;
            return RetType{[](const void *p, Archive &archive) {
                const Cls *ptr = static_cast<const Cls *>(p);
                std::invoke(Func, *ptr, archive);
            }};
        }
    }

    template <typename T, typename V, auto D>
    bool Setter(void *p, const void *value) noexcept
    {
        if (p == nullptr || value == nullptr) {
            return false;
        }
        if constexpr (std::is_member_object_pointer_v<decltype(D)>) {
            if constexpr (!std::is_const_v<V>) {
                std::invoke(D, *static_cast<T *>(p)) = *static_cast<const V *>(value);
                return true;
            }
        } else if constexpr (std::is_member_function_pointer_v<decltype(D)>) {
            if constexpr (std::is_same_v<std::invoke_result_t<decltype(D), T *, const V &>, bool>) {
                return std::invoke(D, static_cast<T *>(p), *static_cast<const V *>(value));
            } else {
                std::invoke(D, static_cast<T *>(p), *static_cast<const V *>(value));
                return true;
            }
        }
        return false;
    }

    template <typename T, auto D>
    Any Getter(void *p) noexcept
    {
        if (p == nullptr) {
            return Any{};
        }
        if constexpr (std::is_member_object_pointer_v<decltype(D)> || std::is_member_function_pointer_v<decltype(D)>) {
            return Any(std::invoke(D, static_cast<T *>(p)));
        }
        return Any{};
    }

    template <typename T, auto D>
    Any GetterConst(const void *p) noexcept
    {
        if (p == nullptr) {
            return Any{};
        }
        if constexpr (std::is_member_object_pointer_v<decltype(D)> || std::is_member_function_pointer_v<decltype(D)>) {
            if constexpr (std::is_invocable_v<decltype(D), const T *>) {
                return Any(std::invoke(D, static_cast<const T *>(p)));
            }
        }
        return Any{};
    }

    template <typename T, auto D>
    void ValueChanged_(void *p) noexcept
    {
        static_assert(std::is_member_function_pointer_v<decltype(D)>);
        if (p != nullptr) {
            std::invoke(D, static_cast<T *>(p));
        }
    }

    template <typename T, typename... Args, size_t... I>
    bool ConstructCheck(Any *args, std::index_sequence<I...>)
    {
        return ((args[I].GetAs<std::remove_cv_t<std::remove_reference_t<Args>>>() != nullptr) && ...);
    }

    template <typename T, typename... Args, size_t... I>
    Any Construct(Any *args, std::index_sequence<I...>)
    {
        return Any(std::in_place_type<T>, *args[I].GetAs<std::remove_cv_t<std::remove_reference_t<Args>>>()...);
    }

    template <typename Tuple, size_t... I>
    bool CheckMemberArgs(Any *args, std::index_sequence<I...>)
    {
        return (
            detail::SameTypeInfo(args[I].Info(),
                                 TypeInfoObj<std::remove_cv_t<std::remove_reference_t<std::tuple_element_t<I, Tuple>>>>::Get()->RtInfo()) &&
            ...);
    }

    template <typename... Args>
    serialize::TypeInfoList MakeArgTypes()
    {
        return serialize::TypeInfoList{TypeInfoObj<std::remove_cv_t<std::remove_reference_t<Args>>>::Get()->RtInfo()...};
    }

    template <typename Tuple, size_t... I>
    serialize::TypeInfoList MakeArgTypesFromTuple(std::index_sequence<I...>)
    {
        return serialize::TypeInfoList{TypeInfoObj<std::remove_cv_t<std::remove_reference_t<std::tuple_element_t<I, Tuple>>>>::Get()->RtInfo()...};
    }

    template <auto F, typename Tuple, typename Cls, size_t... I>
    Any InvokeMemberFunc(Cls *val, Any *args, std::index_sequence<I...>)
    {
        using Ret = typename FuncTraits<decltype(F)>::RET_TYPE;
        if constexpr (std::is_void_v<Ret>) {
            std::invoke(F, val, *args[I].GetAs<std::remove_cv_t<std::remove_reference_t<std::tuple_element_t<I, Tuple>>>>()...);
            return Any{};
        } else {
            return Any(std::invoke(F, val, *args[I].GetAs<std::remove_cv_t<std::remove_reference_t<std::tuple_element_t<I, Tuple>>>>()...));
        }
    }

    template <typename T>
    class MemberFactory;

    template <typename T>
    class TypeFactory {
    public:
        explicit TypeFactory(TypeNode &node) : type(node)
        {
        }

        ~TypeFactory() = default;

        // A definition retains its first error across fluent temporaries and sibling factories.
        const serialize::RegistrationStatus &GetStatus() const
        {
            return type.registrationStatus;
        }

        template <typename... Args>
        TypeFactory &Constructor()
        {
            if (!GetStatus()) {
                return *this;
            }
            using FuncType = FuncTraits<Any (*)(Args...)>;
            using ArgsType = typename FuncType::ARGS_TYPE;

            type.constructList.emplace_back(serialize::ConstructNode{
                std::tuple_size_v<ArgsType>,
                [](Any *args) -> bool { return ConstructCheck<T, Args...>(args, std::make_index_sequence<std::tuple_size_v<ArgsType>>{}); },
                [](Any *args) -> Any { return Construct<T, Args...>(args, std::make_index_sequence<std::tuple_size_v<ArgsType>>{}); },
                MakeArgTypes<Args...>()});
            return *this;
        }

        template <typename U>
        TypeFactory &Base()
        {
            if (GetStatus()) {
                type.base = TypeInfoObj<U>::Get()->RtInfo();
            }
            return *this;
        }

        template <auto M>
        MemberFactory<T> Member(const std::string_view &key);

        template <auto S, auto G>
        MemberFactory<T> Member(const std::string_view &key);

        template <auto G, auto N>
        MemberFactory<T> MemberNoSetter(const std::string_view &key);

        template <auto F>
        TypeFactory &MemberFunction(const std::string_view &key)
        {
            static_assert(std::is_member_function_pointer_v<decltype(F)>);
            if (!GetStatus()) {
                return *this;
            }

            using FuncType = FuncTraits<decltype(F)>;
            using ClsType  = typename FuncType::CLASS_TYPE;
            using ArgsType = typename FuncType::ARGS_TYPE;
            using RetType  = typename FuncType::RET_TYPE;

            const TypeInfoRT *retInfo = nullptr;
            if constexpr (!std::is_void_v<RetType>) {
                retInfo = TypeInfoObj<std::remove_cv_t<std::remove_reference_t<RetType>>>::Get()->RtInfo();
            }

            const auto [entry, inserted] = type.functions.emplace(
                key, serialize::MemberFunctionNode{
                         std::tuple_size_v<ArgsType>,
                         [](Any *args) -> bool { return CheckMemberArgs<ArgsType>(args, std::make_index_sequence<std::tuple_size_v<ArgsType>>{}); },
                         [](void *ptr, Any *args) -> Any {
                             return InvokeMemberFunc<F, ArgsType, ClsType>(static_cast<ClsType *>(ptr), args,
                                                                           std::make_index_sequence<std::tuple_size_v<ArgsType>>{});
                         },
                         MakeArgTypesFromTuple<ArgsType>(std::make_index_sequence<std::tuple_size_v<ArgsType>>{}),
                         FuncType::CONST,
                         retInfo});
            (void)entry;
            if (!inserted) {
                type.registrationStatus = {serialize::RegistrationError::DUPLICATE_FUNCTION, std::string(key)};
                const std::string name  = type.info ? std::string(type.info->name) : "<local definition>";
                LOG_E("Serialization", "Duplicate function '%s' in '%s'; registration rejected", type.registrationStatus.memberKey.c_str(),
                      name.c_str());
            }
            return *this;
        }

        template <typename E>
        TypeFactory &Enum(E val, const std::string_view &name)
        {
            static_assert(std::is_enum_v<E> && std::is_integral_v<std::underlying_type_t<E>>, "E must be enum type");
            if constexpr (std::is_enum_v<T>) {
                static_assert(std::is_same_v<E, T>, "Enum value type must match registered enum type");
            }
            if (!GetStatus()) {
                return *this;
            }
            const auto [entry, inserted] = type.enums.emplace(static_cast<uint64_t>(val), name);
            (void)entry;
            if (!inserted) {
                type.registrationStatus = {serialize::RegistrationError::DUPLICATE_ENUM, std::string(name)};
                const std::string typeName = type.info ? std::string(type.info->name) : "<local definition>";
                LOG_E("Serialization", "Duplicate enum value '%s' in '%s'; registration rejected", type.registrationStatus.memberKey.c_str(),
                      typeName.c_str());
            }
            return *this;
        }

        template <auto Func>
        TypeFactory &JsonLoad()
        {
            if (GetStatus()) {
                type.serialization.jsonLoad = SerializationInArchive<Func, JsonInputArchive>();
            }
            return *this;
        }

        TypeFactory &EnumRange(T first, T end)
        {
            static_assert(std::is_enum_v<T> && std::is_unsigned_v<std::underlying_type_t<T>>);
            SKY_ASSERT(first < end);
            if (GetStatus()) {
                type.enumRange = serialize::EnumValueRange{static_cast<uint64_t>(first), static_cast<uint64_t>(end)};
            }
            return *this;
        }

        template <auto Func>
        TypeFactory &JsonSave()
        {
            if (GetStatus()) {
                type.serialization.jsonSave = SerializationOutArchive<Func, JsonOutputArchive>();
            }
            return *this;
        }

        template <auto Func>
        TypeFactory &BinLoad()
        {
            if (GetStatus()) {
                type.serialization.binaryLoad = SerializationInArchive<Func, BinaryInputArchive>();
            }
            return *this;
        }

        template <auto Func>
        TypeFactory &BinSave()
        {
            if (GetStatus()) {
                type.serialization.binarySave = SerializationOutArchive<Func, BinaryOutputArchive>();
            }
            return *this;
        }

        TypeFactory &ExpectMemberCount(size_t expected)
        {
            if (!GetStatus()) {
                return *this;
            }
            size_t actual = 0;
            for (const auto &[memberName, member] : type.members) {
                (void)memberName;
                if (!member.isStatic) {
                    ++actual;
                }
            }
            if (actual != expected) {
                type.registrationStatus = {serialize::RegistrationError::INCOMPLETE_MEMBERS,
                                           std::to_string(actual) + "/" + std::to_string(expected)};
                const std::string name  = type.info ? std::string(type.info->name) : "<local definition>";
                LOG_E("Serialization", "Member count mismatch in '%s': registered %zu, expected %zu", name.c_str(), actual, expected);
            }
            return *this;
        }

        TypeFactory &VerifyAllMembersRegistered()
        {
            static_assert(std::is_aggregate_v<T>, "VerifyAllMembersRegistered requires an aggregate type; use ExpectMemberCount instead");
            return ExpectMemberCount(AggregateFieldCount<T>());
        }

        MemberFactory<T> operator()();

    protected:
        template <auto S, auto G>
        static serialize::TypeMemberNode MakeMember()
        {
            using Type = std::remove_reference_t<std::invoke_result_t<decltype(G), T &>>;
            serialize::TypeMemberNode member{TypeInfoObj<std::remove_const_t<Type>>::Get()->RtInfo(), std::is_const_v<Type>,
                                             !std::is_member_pointer_v<decltype(G)>};
            member.setterFn      = &Setter<T, Type, S>;
            member.getterConstFn = &GetterConst<T, G>;
            if constexpr (!std::is_const_v<Type>) {
                member.getterFn = &Getter<T, G>;
            }
            return member;
        }

        template <typename Type>
        static void SetSequenceValueType(serialize::TypeMemberNode &member)
        {
            if constexpr (ContainerTraits<Type>::IS_SEQUENCE) {
                if (member.info != nullptr && member.info->containerInfo != nullptr) {
                    const auto *elemInfo                   = TypeInfoObj<std::remove_cv_t<typename SequenceContainerMap<Type>::ValueType>>::Get()->RtInfo();
                    member.info->containerInfo->valueTypeInfo = elemInfo;
                    if (elemInfo != nullptr && static_cast<bool>(elemInfo->registeredId)) {
                        member.info->containerInfo->valueType = elemInfo->registeredId;
                    }
                }
            }
        }

        serialize::TypeMemberNode *InsertMember(const std::string_view &key, serialize::TypeMemberNode member)
        {
            if (!GetStatus()) {
                return nullptr;
            }
            const auto [entry, inserted] = type.members.emplace(key, std::move(member));
            if (!inserted) {
                type.registrationStatus = {serialize::RegistrationError::DUPLICATE_MEMBER, std::string(key)};
                const std::string name  = type.info ? std::string(type.info->name) : "<local definition>";
                LOG_E("Serialization", "Duplicate member '%s' in '%s'; registration rejected", type.registrationStatus.memberKey.c_str(),
                      name.c_str());
                return nullptr;
            }
            return &entry->second;
        }

        TypeNode &type;
    };

    template <typename T>
    class MemberFactory : public TypeFactory<T> {
    public:
        MemberFactory(TypeNode &node, serialize::PropertyMap &pMap, serialize::TypeMemberNode *inMember = nullptr)
            : MemberFactory(node, &pMap, inMember)
        {
        }

        MemberFactory(TypeNode &node, serialize::PropertyMap *pMap, serialize::TypeMemberNode *inMember = nullptr)
            : TypeFactory<T>(node), property(pMap), member(inMember)
        {
        }

        template <typename U>
        MemberFactory &Property(const U &key, const Any &any)
        {
            return Property(static_cast<uint32_t>(key), any);
        }

        MemberFactory &Property(uint32_t key, const Any &any)
        {
            if (this->GetStatus() && property != nullptr) {
                property->emplace(key, any);
            }
            return *this;
        }

        template <auto N>
        MemberFactory &OnChanged()
        {
            static_assert(std::is_member_function_pointer_v<decltype(N)>);
            if (this->GetStatus() && member != nullptr) {
                member->valueChangedFn = &ValueChanged_<T, N>;
            }
            return *this;
        }

        MemberFactory &Replicated(bool value = true)
        {
            return Property(CommonPropertyKey::REPLICATED, Any(value));
        }

        MemberFactory &AssetType(std::string_view assetType)
        {
            return Property(CommonPropertyKey::ASSET_TYPE, Any(std::string(assetType)));
        }

        template <typename V>
        MemberFactory &PersistenceDefault(V &&value)
        {
            return Property(CommonPropertyKey::PERSISTENCE_DEFAULT, Any(std::forward<V>(value)));
        }

    protected:
        serialize::PropertyMap    *property = nullptr;
        serialize::TypeMemberNode *member   = nullptr;
    };

    template <typename T>
    template <auto M>
    MemberFactory<T> TypeFactory<T>::Member(const std::string_view &key)
    {
        if constexpr (std::is_member_object_pointer_v<decltype(M)>) {
            using Type = std::remove_reference_t<std::invoke_result_t<decltype(M), T &>>;
            if (!GetStatus()) {
                return MemberFactory<T>(type, nullptr, nullptr);
            }
            auto member = MakeMember<M, M>();
            if constexpr (!std::is_const_v<Type>) {
                member.addressFn = [](void *object) -> void * { return object != nullptr ? &(static_cast<T *>(object)->*M) : nullptr; };
            }
            auto *inserted = InsertMember(key, std::move(member));
            if (inserted != nullptr) {
                SetSequenceValueType<std::remove_const_t<Type>>(*inserted);
            }
            return MemberFactory<T>(type, inserted ? &inserted->properties : nullptr, inserted);
        } else {
            using Type      = std::remove_pointer_t<decltype(M)>;
            using PlainType = std::remove_const_t<Type>;
            if (!GetStatus()) {
                return MemberFactory<T>(type, nullptr, nullptr);
            }
            serialize::TypeMemberNode member{TypeInfoObj<PlainType>::Get()->RtInfo(), std::is_const_v<Type>, true};
            member.getterConstFn = [](const void *) -> Any { return Any(*M); };
            if constexpr (!std::is_const_v<Type>) {
                member.getterFn = [](void *) -> Any { return Any(*M); };
                member.setterFn = [](void *, const void *value) -> bool {
                    if (value == nullptr) {
                        return false;
                    }
                    *M = *static_cast<const PlainType *>(value);
                    return true;
                };
            }
            auto *inserted = InsertMember(key, std::move(member));
            if (inserted != nullptr) {
                SetSequenceValueType<PlainType>(*inserted);
            }
            return MemberFactory<T>(type, inserted ? &inserted->properties : nullptr, inserted);
        }
    }

    template <typename T>
    template <auto S, auto G>
    MemberFactory<T> TypeFactory<T>::Member(const std::string_view &key)
    {
        using Type = std::remove_reference_t<std::invoke_result_t<decltype(G), T &>>;
        if (!GetStatus()) {
            return MemberFactory<T>(type, nullptr, nullptr);
        }
        auto *inserted = InsertMember(key, MakeMember<S, G>());
        if (inserted != nullptr) {
            SetSequenceValueType<std::remove_const_t<Type>>(*inserted);
        }
        return MemberFactory<T>(type, inserted ? &inserted->properties : nullptr, inserted);
    }

    template <typename T>
    template <auto G, auto N>
    MemberFactory<T> TypeFactory<T>::MemberNoSetter(const std::string_view &key)
    {
        using Type = std::remove_reference_t<std::invoke_result_t<decltype(G), T &>>;
        if (!GetStatus()) {
            return MemberFactory<T>(type, nullptr, nullptr);
        }
        serialize::TypeMemberNode member{TypeInfoObj<std::remove_const_t<Type>>::Get()->RtInfo(), std::is_const_v<Type>,
                                         !std::is_member_pointer_v<decltype(G)>};
        member.getterConstFn  = &GetterConst<T, G>;
        member.valueChangedFn = &ValueChanged_<T, N>;
        if constexpr (!std::is_const_v<Type>) {
            member.getterFn = &Getter<T, G>;
        }
        auto *inserted = InsertMember(key, std::move(member));
        if (inserted != nullptr) {
            SetSequenceValueType<std::remove_const_t<Type>>(*inserted);
        }
        return MemberFactory<T>(type, inserted ? &inserted->properties : nullptr, inserted);
    }

    template <typename T>
    MemberFactory<T> TypeFactory<T>::operator()()
    {
        return MemberFactory<T>(type, GetStatus() ? &type.properties : nullptr, nullptr);
    }

} // namespace sky
