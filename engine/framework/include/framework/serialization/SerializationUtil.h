//
// Created by Zach Lee on 2023/2/19.
//

#pragma once

#include <framework/serialization/SerializationContext.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/ArrayVisitor.h>

namespace sky {

    Any         GetValueRaw(void *ptr, const Uuid &typeId, const std::string_view &memberName);
    Any         GetValueRawConst(const void *ptr, const Uuid &typeId, const std::string_view &memberName);
    AnyRef      GetMemberRef(void *ptr, const Uuid &typeId, const std::string_view &memberName);
    AnyConstRef GetMemberConstRef(const void *ptr, const Uuid &typeId, const std::string_view &memberName);

    template <typename T>
    Any GetValue(T &ptr, const std::string_view &memberName)
    {
        return GetValueRaw(static_cast<void *>(std::addressof(ptr)), TypeInfo<T>::RegisteredId(), memberName);
    }

    template <typename T>
    Any GetValueConst(const T &ptr, const std::string_view &memberName)
    {
        return GetValueRawConst(static_cast<const void *>(std::addressof(ptr)), TypeInfo<T>::RegisteredId(), memberName);
    }

    template <typename T>
    AnyRef GetMemberRef(T &ptr, const std::string_view &memberName)
    {
        return GetMemberRef(static_cast<void *>(std::addressof(ptr)), TypeInfo<T>::RegisteredId(), memberName);
    }

    template <typename T>
    AnyConstRef GetMemberConstRef(const T &ptr, const std::string_view &memberName)
    {
        return GetMemberConstRef(static_cast<const void *>(std::addressof(ptr)), TypeInfo<T>::RegisteredId(), memberName);
    }

    bool SetValueRaw(void *ptr, const Uuid &typeId, const std::string_view &memberName, const void *data);
    bool SetValueRawChecked(void *ptr, const Uuid &typeId, const std::string_view &memberName, const TypeInfoRT *valueType, const void *data);
    bool SetValueAny(void *ptr, const Uuid &typeId, const std::string_view &memberName, const Any &value);

    template <typename M>
    bool SetValue(void *ptr, const Uuid &typeId, const std::string_view &memberName, const M &data)
    {
        using PlainM = std::remove_cv_t<M>;
        if (SetValueRawChecked(ptr, typeId, memberName, TypeInfo<PlainM>::RtInfo(), std::addressof(data))) {
            return true;
        }
        if constexpr (std::is_pointer_v<PlainM> && !std::is_const_v<std::remove_pointer_t<PlainM>>) {
            return SetValueRawChecked(ptr, typeId, memberName, TypeInfo<const std::remove_pointer_t<PlainM> *>::RtInfo(), std::addressof(data));
        }
        return false;
    }

    template <typename T, typename M>
    bool SetValue(T &ptr, const std::string_view &memberName, const M &data)
    {
        return SetValue<M>(static_cast<void *>(std::addressof(ptr)), TypeInfo<T>::RegisteredId(), memberName, data);
    }

    const Any &GetTypeProperty(const Uuid &typeId, uint32_t key);
}