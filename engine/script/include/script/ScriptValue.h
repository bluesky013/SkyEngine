//
// Created on 2026/12/14.
//

#pragma once

#include <framework/serialization/Any.h>

#include <cstdint>
#include <memory>
#include <utility>

namespace sky::script {

    enum class ScriptStorageKind : uint8_t {
        NONE = 0,
        OWNED_VALUE,
        BORROWED_MUTABLE,
        BORROWED_CONST,
        END
    };

    // Represents either a script-owned Any value or an in-place borrowed view anchored to a parent storage.
    class ScriptObject {
    public:
        ScriptObject() = default;

        static ScriptObject FromOwned(Any value)
        {
            ScriptObject obj;
            if (!value) {
                return obj;
            }
            obj.kind       = ScriptStorageKind::OWNED_VALUE;
            obj.ownerAnchor = std::make_shared<Any>(std::move(value));
            auto *stored   = static_cast<Any *>(obj.ownerAnchor.get());
            obj.mutablePtr = stored->Data();
            obj.constPtr   = stored->Data();
            obj.typeInfo   = stored->Info();
            return obj;
        }

        static ScriptObject BorrowMutable(void *ptr, const TypeInfoRT *info, std::shared_ptr<void> anchor = {})
        {
            ScriptObject obj;
            if (ptr == nullptr || info == nullptr) {
                return obj;
            }
            obj.kind        = ScriptStorageKind::BORROWED_MUTABLE;
            obj.ownerAnchor = std::move(anchor);
            obj.mutablePtr  = ptr;
            obj.constPtr    = ptr;
            obj.typeInfo    = info;
            return obj;
        }

        static ScriptObject BorrowConst(const void *ptr, const TypeInfoRT *info, std::shared_ptr<void> anchor = {})
        {
            ScriptObject obj;
            if (ptr == nullptr || info == nullptr) {
                return obj;
            }
            obj.kind        = ScriptStorageKind::BORROWED_CONST;
            obj.ownerAnchor = std::move(anchor);
            obj.mutablePtr  = nullptr;
            obj.constPtr    = ptr;
            obj.typeInfo    = info;
            return obj;
        }

        template <typename T>
        static ScriptObject Borrow(T &value, std::shared_ptr<void> anchor = {})
        {
            return BorrowMutable(std::addressof(value), TypeInfo<T>::RtInfo(), std::move(anchor));
        }

        template <typename T>
        static ScriptObject Borrow(const T &value, std::shared_ptr<void> anchor = {})
        {
            return BorrowConst(std::addressof(value), TypeInfo<T>::RtInfo(), std::move(anchor));
        }

        ScriptStorageKind Kind() const
        {
            return kind;
        }

        bool IsValid() const
        {
            return constPtr != nullptr && typeInfo != nullptr && kind != ScriptStorageKind::NONE;
        }

        bool IsMutable() const
        {
            return mutablePtr != nullptr && kind != ScriptStorageKind::BORROWED_CONST && kind != ScriptStorageKind::NONE;
        }

        bool IsConst() const
        {
            return !IsMutable();
        }

        void *MutableData() const
        {
            return IsMutable() ? mutablePtr : nullptr;
        }

        const void *ConstData() const
        {
            return constPtr;
        }

        const TypeInfoRT *Info() const
        {
            return typeInfo;
        }

        const std::shared_ptr<void> &Anchor() const
        {
            return ownerAnchor;
        }

        Any ToAny() const
        {
            return IsValid() ? Any::Create(typeInfo, constPtr) : Any();
        }

        explicit operator bool() const
        {
            return IsValid();
        }

    private:
        ScriptStorageKind     kind       = ScriptStorageKind::NONE;
        std::shared_ptr<void> ownerAnchor;
        void                 *mutablePtr = nullptr;
        const void           *constPtr   = nullptr;
        const TypeInfoRT     *typeInfo   = nullptr;
    };

} // namespace sky::script
