//
// Created by Zach Lee on 2023/2/19.
//

#include <algorithm>
#include <core/logger/Logger.h>
#include <cstring>
#include <framework/serialization/ArrayVisitor.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/serialization/SerializationUtil.h>

namespace sky {

    static const char *TAG = "BinaryArchive";

    namespace {
        constexpr uint32_t MAX_BINARY_DEPTH              = 32;
        constexpr uint32_t MAX_BINARY_CONTAINER_ELEMENTS = 1u << 24;

        bool LoadPrimitive(BinaryInputArchive &archive, void *ptr, PrimitiveKind kind)
        {
            switch (kind) {
            case PrimitiveKind::BOOL: archive.LoadValue(*static_cast<bool *>(ptr)); return true;
            case PrimitiveKind::CHAR: archive.LoadValue(*static_cast<char *>(ptr)); return true;
            case PrimitiveKind::INT8: archive.LoadValue(*static_cast<int8_t *>(ptr)); return true;
            case PrimitiveKind::UINT8: archive.LoadValue(*static_cast<uint8_t *>(ptr)); return true;
            case PrimitiveKind::INT16: archive.LoadValue(*static_cast<int16_t *>(ptr)); return true;
            case PrimitiveKind::UINT16: archive.LoadValue(*static_cast<uint16_t *>(ptr)); return true;
            case PrimitiveKind::INT32: archive.LoadValue(*static_cast<int32_t *>(ptr)); return true;
            case PrimitiveKind::UINT32: archive.LoadValue(*static_cast<uint32_t *>(ptr)); return true;
            case PrimitiveKind::INT64: archive.LoadValue(*static_cast<int64_t *>(ptr)); return true;
            case PrimitiveKind::UINT64: archive.LoadValue(*static_cast<uint64_t *>(ptr)); return true;
            case PrimitiveKind::FLOAT: archive.LoadValue(*static_cast<float *>(ptr)); return true;
            case PrimitiveKind::DOUBLE: archive.LoadValue(*static_cast<double *>(ptr)); return true;
            case PrimitiveKind::NONE:
            case PrimitiveKind::END:
            default: return false;
            }
        }

        bool SavePrimitive(BinaryOutputArchive &archive, const void *ptr, PrimitiveKind kind)
        {
            switch (kind) {
            case PrimitiveKind::BOOL: archive.SaveValue(*static_cast<const bool *>(ptr)); return true;
            case PrimitiveKind::CHAR: archive.SaveValue(*static_cast<const char *>(ptr)); return true;
            case PrimitiveKind::INT8: archive.SaveValue(*static_cast<const int8_t *>(ptr)); return true;
            case PrimitiveKind::UINT8: archive.SaveValue(*static_cast<const uint8_t *>(ptr)); return true;
            case PrimitiveKind::INT16: archive.SaveValue(*static_cast<const int16_t *>(ptr)); return true;
            case PrimitiveKind::UINT16: archive.SaveValue(*static_cast<const uint16_t *>(ptr)); return true;
            case PrimitiveKind::INT32: archive.SaveValue(*static_cast<const int32_t *>(ptr)); return true;
            case PrimitiveKind::UINT32: archive.SaveValue(*static_cast<const uint32_t *>(ptr)); return true;
            case PrimitiveKind::INT64: archive.SaveValue(*static_cast<const int64_t *>(ptr)); return true;
            case PrimitiveKind::UINT64: archive.SaveValue(*static_cast<const uint64_t *>(ptr)); return true;
            case PrimitiveKind::FLOAT: archive.SaveValue(*static_cast<const float *>(ptr)); return true;
            case PrimitiveKind::DOUBLE: archive.SaveValue(*static_cast<const double *>(ptr)); return true;
            case PrimitiveKind::NONE:
            case PrimitiveKind::END:
            default: return false;
            }
        }
        bool HasCompositeContainer(const ContainerInfo *containerInfo)
        {
            return containerInfo != nullptr &&
                   (containerInfo->sequenceView != nullptr || containerInfo->fixedArrayView != nullptr ||
                    containerInfo->optionalView != nullptr || containerInfo->associativeView != nullptr);
        }

        const TypeInfoRT *ResolveTypeInfo(const TypeInfoRT *direct, const Uuid &id)
        {
            if (direct != nullptr) {
                return direct;
            }
            const auto *node = static_cast<bool>(id) ? GetTypeNode(id) : nullptr;
            return node != nullptr ? node->info : nullptr;
        }

        Any MakeDefaultAny(const TypeInfoRT *info)
        {
            if (info == nullptr) {
                return {};
            }
            if (static_cast<bool>(info->registeredId)) {
                if (Any created = MakeAny(info->registeredId); created) {
                    return created;
                }
            }
            if (info->newFunc != nullptr && info->deleteFunc != nullptr) {
                void *raw = info->newFunc();
                if (raw == nullptr) {
                    return {};
                }
                Any res = Any::Create(info, raw);
                info->deleteFunc(raw);
                return res;
            }
            return {};
        }

        bool CanMoveOrCopyAssign(const TypeInfoRT *info)
        {
            return info != nullptr &&
                   (info->moveAssign != nullptr || info->copyAssign != nullptr || info->move != nullptr || info->copy != nullptr ||
                    (info->staticInfo != nullptr && info->staticInfo->isTrivial && info->staticInfo->size > 0));
        }

        bool MoveOrCopyAssign(const TypeInfoRT *info, void *src, void *dst)
        {
            if (info == nullptr || src == nullptr || dst == nullptr) {
                return false;
            }
            if (info->moveAssign != nullptr) {
                info->moveAssign(src, dst);
                return true;
            }
            if (info->copyAssign != nullptr) {
                info->copyAssign(src, dst);
                return true;
            }
            if (info->move != nullptr) {
                if (info->destructor != nullptr) {
                    info->destructor(dst);
                }
                info->move(src, dst);
                return true;
            }
            if (info->copy != nullptr) {
                if (info->destructor != nullptr) {
                    info->destructor(dst);
                }
                info->copy(src, dst);
                return true;
            }
            if (info->staticInfo != nullptr && info->staticInfo->isTrivial && info->staticInfo->size > 0) {
                std::memcpy(dst, src, info->staticInfo->size);
                return true;
            }
            return false;
        }

        size_t MinSerializedBytes(const TypeInfoRT *info)
        {
            if (info == nullptr || info->staticInfo == nullptr) {
                return 0;
            }
            if (info->staticInfo->primitiveKind != PrimitiveKind::NONE && info->staticInfo->primitiveKind != PrimitiveKind::END) {
                return std::max<size_t>(info->staticInfo->size, 1);
            }
            if (detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo())) {
                return sizeof(uint32_t);
            }
            if (info->staticInfo->isEnum) {
                return std::max<size_t>(info->staticInfo->size, 1);
            }
            if (info->containerInfo != nullptr) {
                if (info->containerInfo->optionalView != nullptr) {
                    return sizeof(uint8_t);
                }
                if (info->containerInfo->sequenceView != nullptr || info->containerInfo->fixedArrayView != nullptr ||
                    info->containerInfo->associativeView != nullptr) {
                    return sizeof(uint32_t);
                }
            }
            return 0;
        }
    } // namespace

    void BinaryInputArchive::LoadCompositeContainer(void *storage, const ContainerInfo *containerInfo, uint32_t depth)
    {
        if (storage == nullptr || containerInfo == nullptr || !valid) {
            return;
        }
        if (depth > MAX_BINARY_DEPTH) {
            Invalidate();
            return;
        }
        if (containerInfo->sequenceView != nullptr) {
            uint32_t count = 0;
            LoadValue(count);
            if (!valid) {
                return;
            }
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            if (elemInfo == nullptr || count > MAX_BINARY_CONTAINER_ELEMENTS) {
                Invalidate();
                return;
            }
            const uint64_t remaining    = GetRemainingBytes();
            const size_t   minElemBytes = MinSerializedBytes(elemInfo);
            if (!valid || (minElemBytes > 0 && count > remaining / minElemBytes)) {
                Invalidate();
                return;
            }
            SequenceVisitor visitor(containerInfo, storage);
            visitor.Clear();
            visitor.Reserve(std::min<size_t>(count, minElemBytes > 0 ? static_cast<size_t>(remaining / minElemBytes) : 4096u));
            for (uint32_t i = 0; i < count && valid; ++i) {
                auto *element = visitor.Emplace();
                if (element == nullptr) {
                    Invalidate();
                    return;
                }
                LoadObjectByInfo(element, elemInfo, depth + 1);
            }
        } else if (containerInfo->fixedArrayView != nullptr) {
            uint32_t count = 0;
            LoadValue(count);
            if (!valid || count != containerInfo->fixedArrayView->Count()) {
                Invalidate();
                return;
            }
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            if (elemInfo == nullptr) {
                Invalidate();
                return;
            }
            for (uint32_t i = 0; i < count && valid; ++i) {
                LoadObjectByInfo(containerInfo->fixedArrayView->GetByIndex(storage, i), elemInfo, depth + 1);
            }
        } else if (containerInfo->optionalView != nullptr) {
            uint8_t hasValue = 0;
            LoadValue(hasValue);
            if (!valid || hasValue > 1) {
                Invalidate();
                return;
            }
            if (hasValue == 0) {
                containerInfo->optionalView->Reset(storage);
            } else {
                const auto *elemInfo  = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
                Any         candidate = MakeDefaultAny(elemInfo);
                if (!candidate) {
                    Invalidate();
                    return;
                }
                LoadObjectByInfo(candidate.Data(), elemInfo, depth + 1);
                if (!valid || !CanMoveOrCopyAssign(elemInfo)) {
                    Invalidate();
                    return;
                }
                void *slot = containerInfo->optionalView->EmplaceDefault(storage);
                if (slot == nullptr || !MoveOrCopyAssign(elemInfo, candidate.Data(), slot)) {
                    Invalidate();
                    return;
                }
            }
        } else if (containerInfo->associativeView != nullptr) {
            auto    *view  = containerInfo->associativeView;
            uint32_t count = 0;
            LoadValue(count);
            if (!valid) {
                return;
            }
            const auto *keyInfo = ResolveTypeInfo(containerInfo->keyTypeInfo, containerInfo->GetKeyTypeId());
            const auto *valInfo = view->IsMap() ? ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId()) : nullptr;
            if (keyInfo == nullptr || (view->IsMap() && valInfo == nullptr) || count > MAX_BINARY_CONTAINER_ELEMENTS) {
                Invalidate();
                return;
            }
            const uint64_t remaining     = GetRemainingBytes();
            const size_t   minEntryBytes = MinSerializedBytes(keyInfo) + (view->IsMap() ? MinSerializedBytes(valInfo) : 0);
            if (!valid || (minEntryBytes > 0 && count > remaining / minEntryBytes)) {
                Invalidate();
                return;
            }
            view->Clear(storage);
            for (uint32_t i = 0; i < count && valid; ++i) {
                Any keyVal = MakeDefaultAny(keyInfo);
                if (!keyVal) {
                    Invalidate();
                    return;
                }
                LoadObjectByInfo(keyVal.Data(), keyInfo, depth + 1);
                if (!valid) {
                    return;
                }
                if (view->IsMap()) {
                    void *slot = view->EmplaceDefault(storage, keyVal.Data());
                    if (slot == nullptr) {
                        Invalidate();
                        return;
                    }
                    LoadObjectByInfo(slot, valInfo, depth + 1);
                } else if (!view->InsertKey(storage, keyVal.Data())) {
                    Invalidate();
                    return;
                }
            }
        }
    }

    void BinaryOutputArchive::SaveCompositeContainer(const void *storage, const ContainerInfo *containerInfo, uint32_t depth)
    {
        if (storage == nullptr || containerInfo == nullptr || !valid) {
            return;
        }
        if (depth > MAX_BINARY_DEPTH) {
            Invalidate();
            return;
        }
        if (containerInfo->sequenceView != nullptr) {
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            if (elemInfo == nullptr) {
                Invalidate();
                return;
            }
            struct SaveSeqCtx {
                BinaryOutputArchive *archive;
                const TypeInfoRT    *elemInfo;
                uint32_t             depth;
            };
            auto count = static_cast<uint32_t>(containerInfo->sequenceView->Count(storage));
            SaveValue(count);
            SaveSeqCtx ctx{this, elemInfo, depth + 1};
            containerInfo->sequenceView->ForEachConst(
                storage,
                [](const void *elem, void *user) {
                    auto *c = static_cast<SaveSeqCtx *>(user);
                    if (c->archive->IsValid()) {
                        c->archive->SaveObjectByInfo(elem, c->elemInfo, c->depth);
                    }
                },
                &ctx);
        } else if (containerInfo->fixedArrayView != nullptr) {
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            if (elemInfo == nullptr) {
                Invalidate();
                return;
            }
            struct SaveArrCtx {
                BinaryOutputArchive *archive;
                const TypeInfoRT    *elemInfo;
                uint32_t             depth;
            };
            auto count = static_cast<uint32_t>(containerInfo->fixedArrayView->Count());
            SaveValue(count);
            SaveArrCtx ctx{this, elemInfo, depth + 1};
            containerInfo->fixedArrayView->ForEachConst(
                storage,
                [](const void *elem, void *user) {
                    auto *c = static_cast<SaveArrCtx *>(user);
                    if (c->archive->IsValid()) {
                        c->archive->SaveObjectByInfo(elem, c->elemInfo, c->depth);
                    }
                },
                &ctx);
        } else if (containerInfo->optionalView != nullptr) {
            const bool hasValue = containerInfo->optionalView->HasValue(storage);
            SaveValue(static_cast<uint8_t>(hasValue ? 1 : 0));
            if (hasValue) {
                const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
                if (elemInfo == nullptr) {
                    Invalidate();
                    return;
                }
                SaveObjectByInfo(containerInfo->optionalView->GetConstValue(storage), elemInfo, depth + 1);
            }
        } else if (containerInfo->associativeView != nullptr) {
            auto       *view    = containerInfo->associativeView;
            const auto *keyInfo = ResolveTypeInfo(containerInfo->keyTypeInfo, containerInfo->GetKeyTypeId());
            const auto *valInfo = view->IsMap() ? ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId()) : nullptr;
            if (keyInfo == nullptr || (view->IsMap() && valInfo == nullptr)) {
                Invalidate();
                return;
            }
            auto count = static_cast<uint32_t>(view->Count(storage));
            SaveValue(count);
            struct SaveAssocCtx {
                BinaryOutputArchive *archive;
                const TypeInfoRT    *keyInfo;
                const TypeInfoRT    *valInfo;
                bool                 isMap;
                uint32_t             depth;
            };
            SaveAssocCtx ctx{this, keyInfo, valInfo, view->IsMap(), depth + 1};
            view->ForEachConst(
                storage,
                [](const void *key, const void *val, void *user) {
                    auto *c = static_cast<SaveAssocCtx *>(user);
                    if (!c->archive->IsValid()) {
                        return;
                    }
                    c->archive->SaveObjectByInfo(key, c->keyInfo, c->depth);
                    if (c->isMap && c->archive->IsValid()) {
                        c->archive->SaveObjectByInfo(val, c->valInfo, c->depth);
                    }
                },
                &ctx);
        }
    }

    void BinaryInputArchive::LoadObject(void *ptr, const Uuid &typeId)
    {
        if (!valid || ptr == nullptr) {
            return;
        }
        const auto *node = GetTypeNode(typeId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr || node->info == nullptr || node->info->staticInfo == nullptr) {
            Invalidate();
            return;
        }
        LoadObjectByInfo(ptr, node->info, 0);
    }

    void BinaryInputArchive::LoadObjectByInfo(void *ptr, const TypeInfoRT *info, uint32_t depth)
    {
        if (!valid || ptr == nullptr) {
            return;
        }
        if (info == nullptr || info->staticInfo == nullptr || depth > MAX_BINARY_DEPTH) {
            Invalidate();
            return;
        }
        if (HasCompositeContainer(info->containerInfo)) {
            LoadCompositeContainer(ptr, info->containerInfo, depth + 1);
            return;
        }
        if (LoadPrimitive(*this, ptr, info->staticInfo->primitiveKind)) {
            return;
        }
        if (detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo())) {
            LoadValue(*static_cast<std::string *>(ptr));
            return;
        }

        const auto *node = GetTypeNode(info->registeredId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr) {
            Invalidate();
            return;
        }

        if (node->serialization.binaryLoad != nullptr) {
            node->serialization.binaryLoad(ptr, *this);
            return;
        }

        if (info->staticInfo->isEnum) {
            if (node->enumRange.has_value() && info->readEnum != nullptr && info->writeEnum != nullptr) {
                alignas(uint64_t) uint8_t temp[8] = {0};
                if (info->staticInfo->size > sizeof(temp)) {
                    Invalidate();
                    return;
                }
                LoadObject(temp, info->underlyingTypeId);
                if (!valid) {
                    return;
                }
                int64_t  signedVal   = 0;
                uint64_t unsignedVal = 0;
                if (!info->readEnum(temp, signedVal, unsignedVal) || unsignedVal < node->enumRange->first ||
                    unsignedVal >= node->enumRange->end) {
                    Invalidate();
                    return;
                }
                info->writeEnum(ptr, signedVal);
                return;
            }
            LoadObject(ptr, info->underlyingTypeId);
            return;
        }

        const auto *seqVisitorInfo = TypeInfo<SequenceVisitor>::RtInfo();
        for (const auto &[memberName, member] : node->members) {
            if (!valid) {
                return;
            }
            if (member.isStatic || member.info == nullptr) {
                continue;
            }
            if (detail::SameTypeInfo(member.info, seqVisitorInfo)) {
                LOG_W(TAG, "member '%s' of type '%s' is not serializable", memberName.data(), info->name.data());
                continue;
            }

            if (member.addressFn != nullptr) {
                LoadObjectByInfo(member.addressFn(ptr), member.info, depth + 1);
            } else if ((member.getterFn != nullptr || member.getterConstFn != nullptr) && member.setterFn != nullptr) {
                Any value = member.getterFn != nullptr ? member.getterFn(ptr) : member.getterConstFn(ptr);
                if (!value) {
                    Invalidate();
                    return;
                }
                LoadObjectByInfo(value.Data(), member.info, depth + 1);
                if (valid) {
                    member.setterFn(ptr, value.Data());
                }
            } else if (HasCompositeContainer(member.info->containerInfo)) {
                LOG_W(TAG, "container member '%s' of type '%s' is not serializable", memberName.data(), info->name.data());
            }
        }
    }

    void BinaryOutputArchive::SaveObject(const void *ptr, const Uuid &typeId)
    {
        if (!valid || ptr == nullptr) {
            return;
        }
        const auto *node = GetTypeNode(typeId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr || node->info == nullptr || node->info->staticInfo == nullptr) {
            Invalidate();
            return;
        }
        SaveObjectByInfo(ptr, node->info, 0);
    }

    void BinaryOutputArchive::SaveObjectByInfo(const void *ptr, const TypeInfoRT *info, uint32_t depth)
    {
        if (!valid || ptr == nullptr) {
            return;
        }
        if (info == nullptr || info->staticInfo == nullptr || depth > MAX_BINARY_DEPTH) {
            Invalidate();
            return;
        }
        if (HasCompositeContainer(info->containerInfo)) {
            SaveCompositeContainer(ptr, info->containerInfo, depth + 1);
            return;
        }
        if (SavePrimitive(*this, ptr, info->staticInfo->primitiveKind)) {
            return;
        }
        if (detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo())) {
            SaveValue(*static_cast<const std::string *>(ptr));
            return;
        }

        const auto *node = GetTypeNode(info->registeredId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr) {
            Invalidate();
            return;
        }

        if (node->serialization.binarySave != nullptr) {
            node->serialization.binarySave(ptr, *this);
            return;
        }

        if (info->staticInfo->isEnum) {
            SaveObject(ptr, info->underlyingTypeId);
            return;
        }

        const auto *seqVisitorInfo = TypeInfo<SequenceVisitor>::RtInfo();
        for (const auto &[memberName, member] : node->members) {
            if (!valid) {
                return;
            }
            if (member.isStatic || member.info == nullptr) {
                continue;
            }
            if (detail::SameTypeInfo(member.info, seqVisitorInfo)) {
                LOG_W(TAG, "member '%s' of type '%s' is not serializable", memberName.data(), info->name.data());
                continue;
            }

            if (member.addressFn != nullptr) {
                SaveObjectByInfo(member.addressFn(const_cast<void *>(ptr)), member.info, depth + 1);
            } else if (member.getterConstFn != nullptr) {
                Any value = member.getterConstFn(ptr);
                if (!value) {
                    Invalidate();
                    return;
                }
                SaveObjectByInfo(value.Data(), member.info, depth + 1);
            } else if (HasCompositeContainer(member.info->containerInfo)) {
                LOG_W(TAG, "container member '%s' of type '%s' is not serializable", memberName.data(), info->name.data());
            }
        }
    }
} // namespace sky
