//
// Created by Zach Lee on 2021/12/9.
//

#pragma once

#include <core/logger/Logger.h>
#include <core/type/Type.h>
#include <framework/serialization/Any.h>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace sky {
    class JsonInputArchive;
    class JsonOutputArchive;

    class BinaryInputArchive;
    class BinaryOutputArchive;

    namespace serialize {
        using PropertyMap = std::unordered_map<uint32_t, Any>;

        enum class RegistrationError : uint8_t { OK, DUPLICATE_MEMBER, END };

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
            const uint32_t  argsNum;
            CheckMemberFunc checkFn   = nullptr;
            MemberFun       memberFun = nullptr;
            TypeInfoList    argTypes;
        };

        struct SerializationNode {
            JsonInFn    jsonLoad   = nullptr;
            JsonOutFn   jsonSave   = nullptr;
            BinaryInFn  binaryLoad = nullptr;
            BinaryOutFn binarySave = nullptr;
        };

        using MemberMap     = std::map<std::string_view, TypeMemberNode>;
        using FunctionMap   = std::map<std::string_view, MemberFunctionNode>;
        using EnumMap       = std::map<uint64_t, std::string_view>;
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
        if constexpr (std::is_member_object_pointer_v<decltype(D)>) {
            if constexpr (!std::is_const_v<V>) {
                if (auto ptr = static_cast<T *>(p); ptr != nullptr) {
                    std::invoke(D, *ptr) = *static_cast<const V *>(value);
                    return true;
                }
            }
        } else if constexpr (std::is_member_function_pointer_v<decltype(D)>) {
            if (p == nullptr || value == nullptr) {
                return false;
            }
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
        if constexpr (std::is_member_object_pointer_v<decltype(D)> || std::is_member_function_pointer_v<decltype(D)>) {
            return Any(std::invoke(D, static_cast<T *>(p)));
        }
        return Any{};
    }

    template <typename T, auto D>
    Any GetterConst(const void *p) noexcept
    {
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
        std::invoke(D, static_cast<T *>(p));
    }

    template <typename T, typename... Args, size_t... I>
    bool ConstructCheck(Any *args, std::index_sequence<I...>)
    {
        return ((args[I].GetAs<Args>() != nullptr) && ...);
    }

    template <typename T, typename... Args, size_t... I>
    Any Construct(Any *args, std::index_sequence<I...>)
    {
        return Any(std::in_place_type<T>, *args[I].GetAs<Args>()...);
    }

    template <typename Tuple, size_t... I>
    bool CheckMemberArgs(Any *args, std::index_sequence<I...>)
    {
        return (
            (args[I].Info() != nullptr &&
             args[I].Info()->registeredId == TypeInfo<std::remove_cv_t<std::remove_reference_t<std::tuple_element_t<I, Tuple>>>>::RegisteredId()) &&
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
        return Any(std::invoke(F, val, *args[I].GetAs<std::tuple_element_t<I, Tuple>>()...));
    }

    template <typename...>
    class TypeFactory;

    template <typename T>
    class TypeFactory<T> {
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
            if (!GetStatus())
                return *this;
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
            if (GetStatus())
                type.base = TypeInfoObj<U>::Get()->RtInfo();
            return *this;
        }

        template <auto M>
        auto Member(const std::string_view &key)
        {
            if constexpr (std::is_member_object_pointer_v<decltype(M)>) {
                using Type    = std::remove_reference_t<std::invoke_result_t<decltype(M), T &>>;
                using Factory = TypeFactory<T, std::integral_constant<decltype(M), M>, std::integral_constant<decltype(M), M>>;
                if (!GetStatus())
                    return Factory(type, nullptr);
                auto member = MakeMember<M, M>();
                if constexpr (!std::is_const_v<Type>)
                    member.addressFn = [](void *object) -> void * { return &(static_cast<T *>(object)->*M); };
                auto *inserted = InsertMember(key, std::move(member));
                if (inserted)
                    SetSequenceValueType<Type>(*inserted);
                return Factory(type, inserted ? &inserted->properties : nullptr);
            } else {
                using Type    = std::remove_pointer_t<decltype(M)>;
                using Factory = TypeFactory<T, std::integral_constant<decltype(M), M>>;
                if (!GetStatus())
                    return Factory(type, nullptr);
                auto *inserted = InsertMember(
                    key, serialize::TypeMemberNode{TypeInfoObj<std::remove_const_t<Type>>::Get()->RtInfo(), std::is_const_v<Type>, true});
                return Factory(type, inserted ? &inserted->properties : nullptr);
            }
        }

        template <auto S, auto G>
        auto Member(const std::string_view &key)
        {
            using Type    = std::remove_reference_t<std::invoke_result_t<decltype(G), T &>>;
            using Factory = TypeFactory<T, std::integral_constant<decltype(S), S>, std::integral_constant<decltype(G), G>>;
            if (!GetStatus())
                return Factory(type, nullptr);
            auto *inserted = InsertMember(key, MakeMember<S, G>());
            if (inserted)
                SetSequenceValueType<Type>(*inserted);
            return Factory(type, inserted ? &inserted->properties : nullptr);
        }

        template <auto G, auto N>
        auto MemberNoSetter(const std::string_view &key)
        {
            using Type    = std::remove_reference_t<std::invoke_result_t<decltype(G), T &>>;
            using Factory = TypeFactory<T, std::integral_constant<decltype(G), G>>;
            if (!GetStatus())
                return Factory(type, nullptr);
            serialize::TypeMemberNode member{TypeInfoObj<std::remove_const_t<Type>>::Get()->RtInfo(), std::is_const_v<Type>,
                                             !std::is_member_pointer_v<decltype(G)>};
            member.getterConstFn  = &GetterConst<T, G>;
            member.valueChangedFn = &ValueChanged_<T, N>;
            if constexpr (!std::is_const_v<Type>)
                member.getterFn = &Getter<T, G>;
            auto *inserted = InsertMember(key, std::move(member));
            return Factory(type, inserted ? &inserted->properties : nullptr);
        }

        template <auto F>
        TypeFactory &MemberFunction(const std::string_view &key)
        {
            static_assert(std::is_member_function_pointer_v<decltype(F)>);
            if (!GetStatus())
                return *this;

            using FuncType = FuncTraits<decltype(F)>;
            using ClsType  = typename FuncType::CLASS_TYPE;
            using ArgsType = typename FuncType::ARGS_TYPE;

            type.functions.emplace(
                key, serialize::MemberFunctionNode{
                         std::tuple_size_v<ArgsType>,
                         [](Any *args) -> bool { return CheckMemberArgs<ArgsType>(args, std::make_index_sequence<std::tuple_size_v<ArgsType>>{}); },
                         [](void *ptr, Any *args) -> Any {
                             return InvokeMemberFunc<F, ArgsType, ClsType>(static_cast<ClsType *>(ptr), args,
                                                                           std::make_index_sequence<std::tuple_size_v<ArgsType>>{});
                         },
                         MakeArgTypesFromTuple<ArgsType>(std::make_index_sequence<std::tuple_size_v<ArgsType>>{})});
            return *this;
        }

        template <typename E>
        TypeFactory &Enum(E val, const std::string_view &name)
        {
            static_assert(std::is_integral_v<std::underlying_type_t<E>>, "T must be integral type");
            if (!GetStatus())
                return *this;
            type.enums.emplace(static_cast<uint64_t>(val), name);
            return *this;
        }

        template <auto Func>
        auto JsonLoad()
        {
            if (GetStatus())
                type.serialization.jsonLoad = SerializationInArchive<Func, JsonInputArchive>();
            return *this;
        }
        TypeFactory &EnumRange(T first, T end)
        {
            static_assert(std::is_enum_v<T> && std::is_unsigned_v<std::underlying_type_t<T>>);
            SKY_ASSERT(first < end);
            type.enumRange = serialize::EnumValueRange{static_cast<uint64_t>(first), static_cast<uint64_t>(end)};
            return *this;
        }
        template <auto Func>
        auto JsonSave()
        {
            if (GetStatus())
                type.serialization.jsonSave = SerializationOutArchive<Func, JsonOutputArchive>();
            return *this;
        }

        template <auto Func>
        auto BinLoad()
        {
            if (GetStatus())
                type.serialization.binaryLoad = SerializationInArchive<Func, BinaryInputArchive>();
            return *this;
        }
        template <auto Func>
        auto BinSave()
        {
            if (GetStatus())
                type.serialization.binarySave = SerializationOutArchive<Func, BinaryOutputArchive>();
            return *this;
        }

        auto operator()()
        {
            return TypeFactory<T, T>(type, GetStatus() ? &type.properties : nullptr);
        }

    protected:
        template <auto S, auto G>
        static serialize::TypeMemberNode MakeMember()
        {
            using Type = std::remove_reference_t<std::invoke_result_t<decltype(G), T &>>;
            serialize::TypeMemberNode member{TypeInfoObj<std::remove_const_t<Type>>::Get()->RtInfo(), std::is_const_v<Type>,
                                             !std::is_member_pointer_v<decltype(G)>};
            member.setterFn      = &Setter<T, Type, S>;
            member.getterConstFn = &GetterConst<T, G>;
            if constexpr (!std::is_const_v<Type>)
                member.getterFn = &Getter<T, G>;
            return member;
        }

        template <typename Type>
        static void SetSequenceValueType(serialize::TypeMemberNode &member)
        {
            if constexpr (ContainerTraits<Type>::IS_SEQUENCE)
                member.info->containerInfo->valueType =
                    TypeInfoObj<std::remove_cv_t<typename SequenceContainerMap<Type>::ValueType>>::Get()->RtInfo()->registeredId;
        }

        serialize::TypeMemberNode *InsertMember(const std::string_view &key, serialize::TypeMemberNode member)
        {
            if (!GetStatus())
                return nullptr;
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

    template <typename T, typename... S>
    class TypeFactory<T, S...> : public TypeFactory<T> {
    public:
        TypeFactory(TypeNode &node, serialize::PropertyMap &pMap) : TypeFactory(node, &pMap)
        {
        }
        TypeFactory(TypeNode &node, serialize::PropertyMap *pMap) : TypeFactory<T>(node), property(pMap)
        {
        }

        template <typename U>
        TypeFactory &Property(const U &key, const Any &any)
        {
            return Property(static_cast<uint32_t>(key), any);
        }

        TypeFactory &Property(uint32_t key, const Any &any)
        {
            if (this->GetStatus() && property)
                property->emplace(key, any);
            return *this;
        }

    protected:
        serialize::PropertyMap *property;
    };
} // namespace sky
