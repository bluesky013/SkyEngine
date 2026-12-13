//
// Created by Zach Lee on 2023/2/19.
//

#include <framework/serialization/SerializationUtil.h>

namespace sky {

    Any GetValueRaw(void *ptr, const Uuid &typeId, const std::string_view &memberName)
    {
        auto *node = GetTypeMember(memberName, typeId);
        if (node != nullptr && node->getterFn != nullptr) {
            return node->getterFn(ptr);
        }
        return Any{};
    }

    Any GetValueRawConst(const void *ptr, const Uuid &typeId, const std::string_view &memberName)
    {
        auto *node = GetTypeMember(memberName, typeId);
        if (node != nullptr && node->getterConstFn != nullptr) {
            return node->getterConstFn(ptr);
        }
        return Any{};
    }

    AnyRef GetMemberRef(void *ptr, const Uuid &typeId, const std::string_view &memberName)
    {
        auto *node = GetTypeMember(memberName, typeId);
        if (node == nullptr || node->addressFn == nullptr || ptr == nullptr) {
            return {};
        }
        return AnyRef(node->addressFn(ptr), node->info);
    }

    AnyConstRef GetMemberConstRef(const void *ptr, const Uuid &typeId, const std::string_view &memberName)
    {
        auto *node = GetTypeMember(memberName, typeId);
        if (node == nullptr || node->addressFn == nullptr || ptr == nullptr) {
            return {};
        }
        return AnyConstRef(node->addressFn(const_cast<void *>(ptr)), node->info);
    }

    bool SetValueRaw(void *ptr, const Uuid &typeId, const std::string_view &memberName, const void *data)
    {
        auto *node = GetTypeMember(memberName, typeId);
        if (node != nullptr && node->setterFn != nullptr) {
            return node->setterFn(ptr, data);
        }
        return false;
    }

    bool SetValueRawChecked(void *ptr, const Uuid &typeId, const std::string_view &memberName, const TypeInfoRT *valueType, const void *data)
    {
        auto *node = GetTypeMember(memberName, typeId);
        if (node == nullptr || node->setterFn == nullptr || data == nullptr || !detail::SameTypeInfo(node->info, valueType)) {
            return false;
        }
        return node->setterFn(ptr, data);
    }

    bool SetValueAny(void *ptr, const Uuid &typeId, const std::string_view &memberName, const Any &value)
    {
        if (!value) {
            return false;
        }
        return SetValueRawChecked(ptr, typeId, memberName, value.Info(), value.Data());
    }

    const Any &GetTypeProperty(const Uuid &typeId, uint32_t key)
    {
        static const Any Empty;

        const auto *node = GetTypeNode(typeId);
        if (node != nullptr) {
            auto iter = node->properties.find(key);
            if (iter != node->properties.end()) {
                return iter->second;
            }
        }
        return Empty;
    }
}