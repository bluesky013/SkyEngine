//
// Created by Zach Lee on 2021/12/9.
//

#pragma once

#include <array>
#include <core/environment/Singleton.h>
#include <core/platform/Platform.h>
#include <cstdlib>
#include <deque>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationFactory.h>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

namespace sky {

    class SerializationContext : public Singleton<SerializationContext> {
    public:
        template <typename T>
        auto Register(std::string_view name, const Uuid &uuid)
        {
            auto underlyingTypeId = uuid;
            if constexpr (std::is_enum_v<T>) {
                using UnderlyingType = std::underlying_type_t<T>;
                underlyingTypeId     = TypeInfoObj<UnderlyingType>::Get()->RtInfo()->registeredId;
            }

            std::unique_lock<std::shared_mutex> lock(contextMutex);
            const auto existingId   = types.find(uuid);
            const auto existingName = lookupTable.find(name);
            if (existingId != types.end() || existingName != lookupTable.end()) {
                LOG_E("Serialization", "Duplicate type registration for '%.*s'; each type must have a single metadata owner",
                      static_cast<int>(name.size()), name.data());
                SKY_ASSERT(false && "Duplicate type registration");
                std::abort();
            }

            const auto *info = TypeInfoObj<T>::Get()->Register(name, uuid, underlyingTypeId);
            auto       &type = types[info->registeredId];
            type.info        = info;
            if constexpr (std::is_default_constructible_v<T>) {
                type.constructList.emplace_back(
                    serialize::ConstructNode{0, [](Any *) { return true; }, [](Any *) -> Any { return Any(std::in_place_type<T>); }});
            }

            typeNameStorage.emplace_back(name);
            lookupTable.emplace(std::string_view(typeNameStorage.back()), &type);
            return TypeFactory<T>(type);
        }

        template <typename T>
        auto Register(std::string_view name)
        {
            return Register<T>(name, MakeTypeId(name));
        }

        bool Unregister(const Uuid &id);

        TypeNode *FindType(const std::string_view &key);
        TypeNode *FindTypeById(const Uuid &id);

        const std::unordered_map<std::string_view, TypeNode *> &GetAllTypes() const
        {
            return lookupTable;
        }

    private:
        friend class Singleton<SerializationContext>;

        SerializationContext();
        ~SerializationContext() override = default;

        mutable std::shared_mutex                        contextMutex;
        std::deque<std::string>                          typeNameStorage;
        std::unordered_map<Uuid, TypeNode>               types;
        std::unordered_map<std::string_view, TypeNode *> lookupTable;
    };

    template <typename... Args>
    Any MakeAny(const Uuid &typeId, Args &&...args)
    {
        auto     *context = SerializationContext::Get();
        TypeNode *node    = context->FindTypeById(typeId);
        if (node == nullptr || node->constructList.empty()) {
            return {};
        }
        std::array<Any, sizeof...(Args)> anyArgs{Any(std::forward<Args>(args))...};
        for (auto &ctr : node->constructList) {
            if (ctr.argsNum == sizeof...(Args) && ctr.checkFn(anyArgs.data())) {
                return ctr.constructFn(anyArgs.data());
            }
        }

        return {};
    }

    template <typename T, typename... Args>
    inline Any MakeAny(Args &&...args)
    {
        return MakeAny(TypeInfo<T>::RegisteredId(), std::forward<Args>(args)...);
    }

    inline const TypeNode *GetTypeNode(const Uuid &typeId)
    {
        auto *context = SerializationContext::Get();
        return context->FindTypeById(typeId);
    }

    template <typename T, typename... Args>
    inline bool InvokeMemberFunction(T &val, std::string_view func, Any *outResult, Args &&...args)
    {
        auto     *context = SerializationContext::Get();
        TypeNode *node    = context->FindTypeById(TypeInfo<std::remove_cv_t<T>>::RegisteredId());
        if (node == nullptr) {
            return false;
        }
        auto iter = node->functions.find(func);
        if (iter == node->functions.end()) {
            return false;
        }
        if constexpr (std::is_const_v<T>) {
            if (!iter->second.isConst) {
                return false;
            }
        }
        if (iter->second.argsNum != sizeof...(Args)) {
            return false;
        }
        std::array<Any, sizeof...(Args)> anyArgs{Any(std::forward<Args>(args))...};
        if (iter->second.checkFn != nullptr && !iter->second.checkFn(anyArgs.data())) {
            return false;
        }
        Any result = iter->second.memberFun(const_cast<void *>(static_cast<const void *>(&val)), anyArgs.data());
        if (outResult != nullptr) {
            *outResult = std::move(result);
        }
        return true;
    }

    template <typename T, typename... Args>
    inline Any InvokeMemberFunctionResult(T &val, std::string_view func, Args &&...args)
    {
        Any result;
        InvokeMemberFunction(val, func, &result, std::forward<Args>(args)...);
        return result;
    }

    inline const TypeNode *GetTypeNode(const Any &any)
    {
        const auto *rtInfo = any.Info();
        if (rtInfo == nullptr) {
            return nullptr;
        }
        auto *context = SerializationContext::Get();
        return context->FindTypeById(rtInfo->registeredId);
    }

    inline const TypeNode *GetTypeNode(const TypeInfoRT *rtInfo)
    {
        if (rtInfo == nullptr) {
            return nullptr;
        }
        auto *context = SerializationContext::Get();
        return context->FindTypeById(rtInfo->registeredId);
    }

    inline serialize::TypeMemberNode *GetTypeMember(const std::string_view &member, const Uuid &typeId)
    {
        auto *context = SerializationContext::Get();
        auto *node    = context->FindTypeById(typeId);
        if (node == nullptr) {
            return nullptr;
        }

        auto it = node->members.find(member);
        if (it == node->members.end()) {
            return nullptr;
        }

        return &it->second;
    }

    inline bool IsReplicated(const serialize::TypeMemberNode &member)
    {
        return member.properties.find(static_cast<uint32_t>(CommonPropertyKey::REPLICATED)) != member.properties.end();
    }

    enum class SerializeOption : uint8_t { BIN, JSON };

} // namespace sky

#define REGISTER_BEGIN(NAME, context)                  context->Register<MY_CLASS>(#NAME)
#define REGISTER_MEMBER(NAME, Setter, Getter)          .Member<&MY_CLASS::Setter, &MY_CLASS::Getter>(#NAME)
#define REGISTER_MEMBER_NS(NAME, Getter, ValueChanged) .MemberNoSetter<&MY_CLASS::Getter, &MY_CLASS::ValueChanged>(#NAME)
#define SET_ASSET_TYPE(TYPE)                           .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(TYPE))
#define SET_REPLICATED()                               .Property(static_cast<uint32_t>(CommonPropertyKey::REPLICATED), Any(true))
