//
// Created by Zach Lee on 2023/1/18.
//

#include <framework/serialization/JsonArchive.h>

#include <cmath>
#include <cstring>
#include <framework/serialization/SerializationContext.h>
#include <framework/serialization/SerializationUtil.h>
#include <limits>
#include <type_traits>

namespace sky {

    namespace {
        constexpr uint32_t MAX_JSON_DEPTH = 32;

        bool SaveJsonPrimitive(JsonOutputArchive &archive, const void *ptr, PrimitiveKind kind)
        {
            switch (kind) {
            case PrimitiveKind::BOOL: archive.SaveValue(*static_cast<const bool *>(ptr)); return true;
            case PrimitiveKind::CHAR: archive.SaveValue(static_cast<int32_t>(*static_cast<const char *>(ptr))); return true;
            case PrimitiveKind::INT8: archive.SaveValue(static_cast<int32_t>(*static_cast<const int8_t *>(ptr))); return true;
            case PrimitiveKind::UINT8: archive.SaveValue(static_cast<uint32_t>(*static_cast<const uint8_t *>(ptr))); return true;
            case PrimitiveKind::INT16: archive.SaveValue(static_cast<int32_t>(*static_cast<const int16_t *>(ptr))); return true;
            case PrimitiveKind::UINT16: archive.SaveValue(static_cast<uint32_t>(*static_cast<const uint16_t *>(ptr))); return true;
            case PrimitiveKind::INT32: archive.SaveValue(*static_cast<const int32_t *>(ptr)); return true;
            case PrimitiveKind::UINT32: archive.SaveValue(*static_cast<const uint32_t *>(ptr)); return true;
            case PrimitiveKind::INT64: archive.SaveValue(*static_cast<const int64_t *>(ptr)); return true;
            case PrimitiveKind::UINT64: archive.SaveValue(*static_cast<const uint64_t *>(ptr)); return true;
            case PrimitiveKind::FLOAT: archive.SaveValue(static_cast<double>(*static_cast<const float *>(ptr))); return true;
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
    } // namespace

    void JsonOutputArchive::SaveCompositeContainer(const void *storage, const ContainerInfo *containerInfo, uint32_t depth)
    {
        if (storage == nullptr || containerInfo == nullptr || depth > MAX_JSON_DEPTH) {
            SaveValue(nullptr);
            return;
        }
        if (containerInfo->sequenceView != nullptr) {
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            struct SaveSeqCtx {
                JsonOutputArchive *archive;
                const TypeInfoRT  *elemInfo;
                uint32_t           depth;
            };
            StartArray();
            if (elemInfo != nullptr) {
                SaveSeqCtx ctx{this, elemInfo, depth + 1};
                containerInfo->sequenceView->ForEachConst(
                    storage,
                    [](const void *elem, void *user) {
                        auto *c = static_cast<SaveSeqCtx *>(user);
                        c->archive->SaveValueByInfo(elem, c->elemInfo, c->depth);
                    },
                    &ctx);
            }
            EndArray();
        } else if (containerInfo->fixedArrayView != nullptr) {
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            struct SaveArrCtx {
                JsonOutputArchive *archive;
                const TypeInfoRT  *elemInfo;
                uint32_t           depth;
            };
            StartArray();
            if (elemInfo != nullptr) {
                SaveArrCtx ctx{this, elemInfo, depth + 1};
                containerInfo->fixedArrayView->ForEachConst(
                    storage,
                    [](const void *elem, void *user) {
                        auto *c = static_cast<SaveArrCtx *>(user);
                        c->archive->SaveValueByInfo(elem, c->elemInfo, c->depth);
                    },
                    &ctx);
            }
            EndArray();
        } else if (containerInfo->optionalView != nullptr) {
            if (!containerInfo->optionalView->HasValue(storage)) {
                SaveValue(nullptr);
            } else {
                const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
                SaveValueByInfo(containerInfo->optionalView->GetConstValue(storage), elemInfo, depth + 1);
            }
        } else if (containerInfo->associativeView != nullptr) {
            auto       *view    = containerInfo->associativeView;
            const auto *keyInfo = ResolveTypeInfo(containerInfo->keyTypeInfo, containerInfo->GetKeyTypeId());
            const auto *valInfo = view->IsMap() ? ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId()) : nullptr;
            if (view->IsMap() && detail::SameTypeInfo(keyInfo, TypeInfo<std::string>::RtInfo())) {
                struct SaveStrMapCtx {
                    JsonOutputArchive *archive;
                    const TypeInfoRT  *valInfo;
                    uint32_t           depth;
                };
                StartObject();
                if (valInfo != nullptr) {
                    SaveStrMapCtx ctx{this, valInfo, depth + 1};
                    view->ForEachConst(
                        storage,
                        [](const void *key, const void *val, void *user) {
                            auto *c = static_cast<SaveStrMapCtx *>(user);
                            c->archive->Key(static_cast<const std::string *>(key)->c_str());
                            c->archive->SaveValueByInfo(val, c->valInfo, c->depth);
                        },
                        &ctx);
                }
                EndObject();
            } else if (view->IsMap()) {
                struct SaveMapCtx {
                    JsonOutputArchive *archive;
                    const TypeInfoRT  *keyInfo;
                    const TypeInfoRT  *valInfo;
                    uint32_t           depth;
                };
                StartArray();
                if (keyInfo != nullptr && valInfo != nullptr) {
                    SaveMapCtx ctx{this, keyInfo, valInfo, depth + 1};
                    view->ForEachConst(
                        storage,
                        [](const void *key, const void *val, void *user) {
                            auto *c = static_cast<SaveMapCtx *>(user);
                            c->archive->StartObject();
                            c->archive->Key("key");
                            c->archive->SaveValueByInfo(key, c->keyInfo, c->depth);
                            c->archive->Key("value");
                            c->archive->SaveValueByInfo(val, c->valInfo, c->depth);
                            c->archive->EndObject();
                        },
                        &ctx);
                }
                EndArray();
            } else {
                struct SaveSetCtx {
                    JsonOutputArchive *archive;
                    const TypeInfoRT  *keyInfo;
                    uint32_t           depth;
                };
                StartArray();
                if (keyInfo != nullptr) {
                    SaveSetCtx ctx{this, keyInfo, depth + 1};
                    view->ForEachConst(
                        storage,
                        [](const void *key, const void *, void *user) {
                            auto *c = static_cast<SaveSetCtx *>(user);
                            c->archive->SaveValueByInfo(key, c->keyInfo, c->depth);
                        },
                        &ctx);
                }
                EndArray();
            }
        }
    }

    void JsonOutputArchive::SaveValueObject(const Any &any)
    {
        if (!any || any.Info() == nullptr) {
            return;
        }
        SaveValueByInfo(any.Data(), any.Info(), 0);
    }

    void JsonOutputArchive::SaveValueObject(const void *ptr, const Uuid &typeId)
    {
        if (ptr == nullptr) {
            return;
        }
        const auto *node = GetTypeNode(typeId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr || node->info == nullptr || node->info->staticInfo == nullptr) {
            return;
        }
        SaveValueByInfo(ptr, node->info, 0);
    }

    void JsonOutputArchive::SaveValueByInfo(const void *ptr, const TypeInfoRT *info, uint32_t depth)
    {
        if (ptr == nullptr || info == nullptr || info->staticInfo == nullptr || depth > MAX_JSON_DEPTH) {
            SaveValue(nullptr);
            return;
        }
        if (HasCompositeContainer(info->containerInfo)) {
            SaveCompositeContainer(ptr, info->containerInfo, depth + 1);
            return;
        }
        if (SaveJsonPrimitive(*this, ptr, info->staticInfo->primitiveKind)) {
            return;
        }
        if (detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo())) {
            SaveValue(*static_cast<const std::string *>(ptr));
            return;
        }

        const auto *node = GetTypeNode(info->registeredId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr) {
            SaveValue(nullptr);
            return;
        }
        if (node->serialization.jsonSave != nullptr) {
            node->serialization.jsonSave(ptr, *this);
            return;
        }

        if (info->staticInfo->isEnum) {
            SaveValueObject(ptr, info->underlyingTypeId);
            return;
        }

        StartObject();
        Key("classId");
        SaveValue(info->registeredId.ToString());

        Key("elements");
        StartObject();
        const auto *seqVisitorInfo = TypeInfo<SequenceVisitor>::RtInfo();
        for (const auto &[memberName, member] : node->members) {
            if (member.isStatic || member.info == nullptr || detail::SameTypeInfo(member.info, seqVisitorInfo)) {
                continue;
            }
            const void *memberPtr = nullptr;
            Any         owned;
            if (member.addressFn != nullptr) {
                memberPtr = member.addressFn(const_cast<void *>(ptr));
            } else if (member.getterConstFn != nullptr) {
                owned     = member.getterConstFn(ptr);
                memberPtr = owned.Data();
            }
            if (memberPtr == nullptr) {
                continue;
            }
            Key(memberName.data());
            SaveValueByInfo(memberPtr, member.info, depth + 1);
        }
        EndObject();
        EndObject();
    }

    const JsonInputArchive::Value *JsonInputArchive::ScalarValue()
    {
        if (!error.empty())
            return nullptr;
        const auto *value = CurrentValue();
        if (!value || arrays.back().named || value->IsArray() || value->IsObject()) {
            SetError("Expected a scalar JSON value");
            return nullptr;
        }
        return value;
    }

    template <typename T>
    bool JsonInputArchive::LoadScalarValue(T &output)
    {
        const auto *value = ScalarValue();
        if (!value)
            return false;
        if constexpr (std::is_same_v<T, bool>) {
            if (!value->IsBool()) {
                SetError("Expected a boolean JSON value");
                return false;
            }
            output = value->GetBool();
        } else if constexpr (std::is_floating_point_v<T>) {
            if (!value->IsNumber()) {
                SetError("Expected a numeric JSON value");
                return false;
            }
            const double candidate = value->GetDouble();
            if (!std::isfinite(candidate) || std::abs(candidate) > std::numeric_limits<T>::max()) {
                SetError("JSON number exceeds the finite destination range");
                return false;
            }
            output = static_cast<T>(candidate);
        } else if constexpr (std::is_integral_v<T> && std::is_unsigned_v<T>) {
            if (!value->IsUint64() || value->GetUint64() > std::numeric_limits<T>::max()) {
                SetError("Expected an unsigned JSON integer within the destination range");
                return false;
            }
            output = static_cast<T>(value->GetUint64());
        } else if constexpr (std::is_integral_v<T>) {
            if (!value->IsInt64() || value->GetInt64() < std::numeric_limits<T>::lowest() || value->GetInt64() > std::numeric_limits<T>::max()) {
                SetError("Expected a signed JSON integer within the destination range");
                return false;
            }
            output = static_cast<T>(value->GetInt64());
        } else {
            static_assert(std::is_same_v<T, std::string>);
            if (!value->IsString()) {
                SetError("Expected a string JSON value");
                return false;
            }
            output = value->GetString();
        }
        return true;
    }

    void JsonInputArchive::LoadCompositeContainer(void *storage, const ContainerInfo *containerInfo, uint32_t depth)
    {
        if (!error.empty() || storage == nullptr || containerInfo == nullptr) {
            return;
        }
        if (depth > MAX_JSON_DEPTH) {
            SetError("JSON container nesting exceeds depth limit");
            return;
        }
        if (containerInfo->sequenceView != nullptr) {
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            if (elemInfo == nullptr) {
                SetError("Sequence element type is not registered");
                return;
            }
            uint32_t size = 0;
            if (!EnterCurrentArray(size)) {
                SetError("Expected a JSON array for sequence member");
                return;
            }
            SequenceVisitor visitor(containerInfo, storage);
            visitor.Clear();
            visitor.Reserve(size);
            for (uint32_t i = 0; i < size; ++i) {
                auto *arrayInst = visitor.Emplace();
                if (arrayInst == nullptr) {
                    SetError("Failed to emplace sequence element");
                    break;
                }
                LoadValueByInfo(arrayInst, elemInfo, depth + 1);
                if (!error.empty()) {
                    break;
                }
                NextArrayElement();
            }
            End();
        } else if (containerInfo->fixedArrayView != nullptr) {
            const auto *elemInfo = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
            if (elemInfo == nullptr) {
                SetError("Fixed array element type is not registered");
                return;
            }
            uint32_t size = 0;
            if (!EnterCurrentArray(size)) {
                SetError("Expected a JSON array for fixed array member");
                return;
            }
            if (size != containerInfo->fixedArrayView->Count()) {
                SetError("JSON fixed array length does not match destination size");
                End();
                return;
            }
            for (uint32_t i = 0; i < size; ++i) {
                LoadValueByInfo(containerInfo->fixedArrayView->GetByIndex(storage, i), elemInfo, depth + 1);
                if (!error.empty()) {
                    break;
                }
                NextArrayElement();
            }
            End();
        } else if (containerInfo->optionalView != nullptr) {
            if (IsCurrentNull()) {
                containerInfo->optionalView->Reset(storage);
            } else {
                const auto *elemInfo  = ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId());
                Any         candidate = MakeDefaultAny(elemInfo);
                if (!candidate) {
                    SetError("Failed to construct optional value");
                } else {
                    LoadValueByInfo(candidate.Data(), elemInfo, depth + 1);
                    if (error.empty()) {
                        if (!CanMoveOrCopyAssign(elemInfo)) {
                            SetError("Failed to assign optional value");
                        } else {
                            void *slot = containerInfo->optionalView->EmplaceDefault(storage);
                            if (slot == nullptr || !MoveOrCopyAssign(elemInfo, candidate.Data(), slot)) {
                                SetError("Failed to assign optional value");
                            }
                        }
                    }
                }
            }
        } else if (containerInfo->associativeView != nullptr) {
            auto       *view    = containerInfo->associativeView;
            const auto *keyInfo = ResolveTypeInfo(containerInfo->keyTypeInfo, containerInfo->GetKeyTypeId());
            const auto *valInfo = view->IsMap() ? ResolveTypeInfo(containerInfo->valueTypeInfo, containerInfo->GetValueTypeId()) : nullptr;
            if (keyInfo == nullptr || (view->IsMap() && valInfo == nullptr)) {
                SetError("Associative container element type is not registered");
                return;
            }
            if (view->IsMap() && detail::SameTypeInfo(keyInfo, TypeInfo<std::string>::RtInfo())) {
                const auto *mapObj = CurrentValue();
                if (mapObj == nullptr || arrays.back().named || !mapObj->IsObject()) {
                    SetError("Expected a JSON object for string-keyed map member");
                    return;
                }
                view->Clear(storage);
                std::vector<std::string> keys;
                ForEachMember([&](const std::string &k) { keys.push_back(k); });
                for (const auto &k : keys) {
                    if (!Start(k)) {
                        continue;
                    }
                    void *slot = view->EmplaceDefault(storage, &k);
                    if (slot == nullptr) {
                        SetError("Failed to emplace map entry");
                    } else {
                        LoadValueByInfo(slot, valInfo, depth + 1);
                    }
                    End();
                    if (!error.empty()) {
                        break;
                    }
                }
            } else if (view->IsMap()) {
                uint32_t size = 0;
                if (!EnterCurrentArray(size)) {
                    SetError("Expected a JSON array for associative map member");
                    return;
                }
                view->Clear(storage);
                for (uint32_t i = 0; i < size; ++i) {
                    Any keyVal = MakeDefaultAny(keyInfo);
                    if (!keyVal) {
                        SetError("Associative map key type is not default constructible");
                        break;
                    }
                    if (!Start("key")) {
                        SetError("Missing 'key' in associative map entry");
                        break;
                    }
                    LoadValueByInfo(keyVal.Data(), keyInfo, depth + 1);
                    End();
                    if (!error.empty()) {
                        break;
                    }
                    if (!Start("value")) {
                        SetError("Missing 'value' in associative map entry");
                        break;
                    }
                    void *slot = view->EmplaceDefault(storage, keyVal.Data());
                    if (slot == nullptr) {
                        SetError("Failed to emplace associative map entry");
                    } else {
                        LoadValueByInfo(slot, valInfo, depth + 1);
                    }
                    End();
                    if (!error.empty()) {
                        break;
                    }
                    NextArrayElement();
                }
                End();
            } else {
                uint32_t size = 0;
                if (!EnterCurrentArray(size)) {
                    SetError("Expected a JSON array for associative set member");
                    return;
                }
                view->Clear(storage);
                for (uint32_t i = 0; i < size; ++i) {
                    Any keyVal = MakeDefaultAny(keyInfo);
                    if (!keyVal) {
                        SetError("Associative set key type is not default constructible");
                        break;
                    }
                    LoadValueByInfo(keyVal.Data(), keyInfo, depth + 1);
                    if (!error.empty()) {
                        break;
                    }
                    if (!view->InsertKey(storage, keyVal.Data())) {
                        SetError("Failed to insert associative set entry");
                        break;
                    }
                    NextArrayElement();
                }
                End();
            }
        }
    }

    void JsonInputArchive::LoadValueById(void *ptr, const Uuid &typeId)
    {
        if (!error.empty() || ptr == nullptr) {
            return;
        }
        const auto *node = GetTypeNode(typeId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr || node->info == nullptr || node->info->staticInfo == nullptr) {
            SetError("Reflected JSON type is not registered");
            return;
        }
        LoadValueByInfo(ptr, node->info, 0);
    }

    void JsonInputArchive::LoadValueByInfo(void *ptr, const TypeInfoRT *info, uint32_t depth)
    {
        if (!error.empty() || ptr == nullptr) {
            return;
        }
        if (info == nullptr || info->staticInfo == nullptr) {
            SetError("Reflected JSON type is not registered");
            return;
        }
        if (depth > MAX_JSON_DEPTH) {
            SetError("JSON object nesting exceeds depth limit");
            return;
        }
        if (HasCompositeContainer(info->containerInfo)) {
            LoadCompositeContainer(ptr, info->containerInfo, depth + 1);
            return;
        }

        const auto *value        = CurrentValue();
        const bool  inNamedArray = !arrays.empty() && arrays.back().named;
        if (!value && !inNamedArray) {
            SetError("JSON input has no current value");
            return;
        }

        switch (info->staticInfo->primitiveKind) {
        case PrimitiveKind::BOOL: LoadScalarValue(*static_cast<bool *>(ptr)); return;
        case PrimitiveKind::CHAR: LoadScalarValue(*static_cast<char *>(ptr)); return;
        case PrimitiveKind::INT8: LoadScalarValue(*static_cast<int8_t *>(ptr)); return;
        case PrimitiveKind::UINT8: LoadScalarValue(*static_cast<uint8_t *>(ptr)); return;
        case PrimitiveKind::INT16: LoadScalarValue(*static_cast<int16_t *>(ptr)); return;
        case PrimitiveKind::UINT16: LoadScalarValue(*static_cast<uint16_t *>(ptr)); return;
        case PrimitiveKind::INT32: LoadScalarValue(*static_cast<int32_t *>(ptr)); return;
        case PrimitiveKind::UINT32: LoadScalarValue(*static_cast<uint32_t *>(ptr)); return;
        case PrimitiveKind::INT64: LoadScalarValue(*static_cast<int64_t *>(ptr)); return;
        case PrimitiveKind::UINT64: LoadScalarValue(*static_cast<uint64_t *>(ptr)); return;
        case PrimitiveKind::FLOAT: LoadScalarValue(*static_cast<float *>(ptr)); return;
        case PrimitiveKind::DOUBLE: LoadScalarValue(*static_cast<double *>(ptr)); return;
        case PrimitiveKind::NONE:
        case PrimitiveKind::END:
        default: break;
        }

        if (detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo())) {
            LoadScalarValue(*static_cast<std::string *>(ptr));
            return;
        }

        const auto *node = GetTypeNode(info->registeredId);
        SKY_ASSERT(node != nullptr && "type not registered");
        if (node == nullptr) {
            SetError("Reflected JSON type is not registered");
            return;
        }

        if (node->serialization.jsonLoad != nullptr) {
            node->serialization.jsonLoad(ptr, *this);
            return;
        }

        if (info->staticInfo->isEnum) {
            if (node->enumRange.has_value() && info->readEnum != nullptr && info->writeEnum != nullptr) {
                alignas(uint64_t) uint8_t temp[8] = {0};
                if (info->staticInfo->size > sizeof(temp)) {
                    SetError("Unsupported enum size");
                    return;
                }
                LoadValueById(temp, info->underlyingTypeId);
                if (!error.empty()) {
                    return;
                }
                int64_t  signedVal   = 0;
                uint64_t unsignedVal = 0;
                if (!info->readEnum(temp, signedVal, unsignedVal) || unsignedVal < node->enumRange->first ||
                    unsignedVal >= node->enumRange->end) {
                    SetError("JSON enum value is outside the valid range");
                    return;
                }
                info->writeEnum(ptr, signedVal);
                return;
            }
            LoadValueById(ptr, info->underlyingTypeId);
            return;
        }

        if (!value || inNamedArray || !value->IsObject()) {
            SetError("Expected a reflected JSON object");
            return;
        }
        if (!Start("classId")) {
            SetError("Missing reflected JSON classId");
            return;
        }
        const auto classId = LoadString();
        End();
        if (!error.empty()) {
            return;
        }
        if (Uuid::CreateFromString(classId) != info->registeredId) {
            SetError("Reflected JSON classId does not match the destination type");
            return;
        }

        if (!Start("elements")) {
            SetError("Missing reflected JSON elements");
            return;
        }
        const auto *elements = CurrentValue();
        if (!elements || arrays.back().named || !elements->IsObject()) {
            SetError("Expected a reflected JSON elements object");
            End();
            return;
        }
        const auto *seqVisitorInfo = TypeInfo<SequenceVisitor>::RtInfo();
        for (const auto &[memberName, member] : node->members) {
            if (member.isStatic || member.info == nullptr || detail::SameTypeInfo(member.info, seqVisitorInfo)) {
                continue;
            }
            const std::string keyName(memberName);
            if (!HasMember(keyName)) {
                continue;
            }
            if (Start(keyName)) {
                if (member.addressFn != nullptr) {
                    LoadValueByInfo(member.addressFn(ptr), member.info, depth + 1);
                } else if ((member.getterFn != nullptr || member.getterConstFn != nullptr) && member.setterFn != nullptr) {
                    Any any = member.getterFn != nullptr ? member.getterFn(ptr) : member.getterConstFn(ptr);
                    if (!any) {
                        SetError("Failed to read reflected member storage");
                    } else {
                        LoadValueByInfo(any.Data(), member.info, depth + 1);
                        if (error.empty() && !member.setterFn(ptr, any.Data())) {
                            SetError("Reflected setter rejected JSON value");
                        }
                    }
                }
                End();
            }
            if (!error.empty()) {
                break;
            }
        }
        End();
    }

    bool JsonInputArchive::TryLoadRegisteredEnum(void *ptr, const Uuid &typeId)
    {
        if (GetTypeNode(typeId) == nullptr)
            return false;
        LoadValueById(ptr, typeId);
        return true;
    }

    Any JsonInputArchive::LoadValueById(const Uuid &typeId)
    {
        auto res = MakeAny(typeId);
        LoadValueById(res.Data(), typeId);
        return res;
    }

    bool JsonInputArchive::LoadBool()
    {
        bool value = false;
        LoadScalarValue(value);
        return value;
    }

    int32_t JsonInputArchive::LoadInt()
    {
        int32_t value = 0;
        LoadScalarValue(value);
        return value;
    }

    uint32_t JsonInputArchive::LoadUint()
    {
        uint32_t value = 0;
        LoadScalarValue(value);
        return value;
    }

    int64_t JsonInputArchive::LoadInt64()
    {
        int64_t value = 0;
        LoadScalarValue(value);
        return value;
    }

    uint64_t JsonInputArchive::LoadUint64()
    {
        uint64_t value = 0;
        LoadScalarValue(value);
        return value;
    }

    bool JsonInputArchive::TryLoadUint64(uint64_t &value)
    {
        return LoadScalarValue(value);
    }

    double JsonInputArchive::LoadDouble()
    {
        double value = 0;
        LoadScalarValue(value);
        return value;
    }

    std::string JsonInputArchive::LoadString()
    {
        std::string value;
        LoadScalarValue(value);
        return value;
    }

} // namespace sky
