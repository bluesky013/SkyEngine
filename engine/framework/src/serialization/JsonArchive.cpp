//
// Created by Zach Lee on 2023/1/18.
//

#include <framework/serialization/JsonArchive.h>

#include <cmath>
#include <framework/serialization/SerializationContext.h>
#include <framework/serialization/SerializationUtil.h>
#include <limits>
#include <type_traits>

namespace sky {

    void JsonOutputArchive::SaveValueObject(const Any &any)
    {
        SaveValueObject(any.Data(), any.Info()->registeredId);
    }

    void JsonOutputArchive::SaveValueObject(const void *ptr, const Uuid &typeId)
    {
        if (typeId == TypeInfo<bool>::RegisteredId()) {
            SaveValue(*static_cast<const bool *>(ptr));
        } else if (typeId == TypeInfo<uint64_t>::RegisteredId()) {
            SaveValue(*static_cast<const uint64_t *>(ptr));
        } else if (typeId == TypeInfo<uint32_t>::RegisteredId()) {
            SaveValue(*static_cast<const uint32_t *>(ptr));
        } else if (typeId == TypeInfo<uint16_t>::RegisteredId()) {
            SaveValue(*static_cast<const uint16_t *>(ptr));
        } else if (typeId == TypeInfo<uint8_t>::RegisteredId()) {
            SaveValue(*static_cast<const uint8_t *>(ptr));
        } else if (typeId == TypeInfo<int64_t>::RegisteredId()) {
            SaveValue(*static_cast<const int64_t *>(ptr));
        } else if (typeId == TypeInfo<int32_t>::RegisteredId()) {
            SaveValue(*static_cast<const int32_t *>(ptr));
        } else if (typeId == TypeInfo<int16_t>::RegisteredId()) {
            SaveValue(*static_cast<const int16_t *>(ptr));
        } else if (typeId == TypeInfo<int8_t>::RegisteredId()) {
            SaveValue(*static_cast<const int8_t *>(ptr));
        } else if (typeId == TypeInfo<char>::RegisteredId()) {
            SaveValue(*static_cast<const char *>(ptr));
        } else if (typeId == TypeInfo<float>::RegisteredId()) {
            SaveValue(*static_cast<const float *>(ptr));
        } else if (typeId == TypeInfo<double>::RegisteredId()) {
            SaveValue(*static_cast<const double *>(ptr));
        } else if (typeId == TypeInfo<std::string>::RegisteredId()) {
            SaveValue(*static_cast<const std::string *>(ptr));
        } else {
            auto *context = SerializationContext::Get();
            auto *node    = context->FindTypeById(typeId);
            SKY_ASSERT(node != nullptr && "type not registered");
            if (node == nullptr) {
                return;
            }
            if (node->serialization.jsonSave != nullptr) {
                node->serialization.jsonSave(ptr, *this);
                return;
            }

            if (node->info->staticInfo->isEnum) {
                SaveValueObject(ptr, node->info->underlyingTypeId);
            } else {
                StartObject();
                Key("classId");
                SaveValue(typeId.ToString());

                Key("elements");
                StartObject();
                for (auto &member : node->members) {
                    std::string memberName = member.first.data();
                    Key(memberName.c_str());
                    Any value = GetValueRawConst(ptr, typeId, memberName);

                    if (member.second.info->containerInfo != nullptr &&
                        member.second.info->containerInfo->valueType != TypeInfo<char>::RegisteredId()) {

                        auto *containerInfo = member.second.info->containerInfo;
                        if (containerInfo->sequenceView != nullptr) {
                            SequenceVisitor visitor(containerInfo, value.Data());
                            StartArray();
                            auto count = visitor.Count();
                            for (size_t i = 0; i < count; ++i) {
                                SaveValueObject(visitor.GetByIndex(i), visitor.GetValueType());
                            }
                            EndArray();
                        }
                    } else {
                        SaveValueObject(value.Data(), member.second.info->registeredId);
                    }
                }
                EndObject();
                EndObject();
            }
        }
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

    void JsonInputArchive::LoadValueById(void *ptr, const Uuid &typeId)
    {
        if (!error.empty())
            return;
        const auto *value = CurrentValue();
        if (!value) {
            SetError("JSON input has no current value");
            return;
        }

        if (typeId == TypeInfo<bool>::RegisteredId()) {
            LoadScalarValue(*static_cast<bool *>(ptr));
        } else if (typeId == TypeInfo<uint64_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<uint64_t *>(ptr));
        } else if (typeId == TypeInfo<uint32_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<uint32_t *>(ptr));
        } else if (typeId == TypeInfo<uint16_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<uint16_t *>(ptr));
        } else if (typeId == TypeInfo<uint8_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<uint8_t *>(ptr));
        } else if (typeId == TypeInfo<int64_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<int64_t *>(ptr));
        } else if (typeId == TypeInfo<int32_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<int32_t *>(ptr));
        } else if (typeId == TypeInfo<int16_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<int16_t *>(ptr));
        } else if (typeId == TypeInfo<int8_t>::RegisteredId()) {
            LoadScalarValue(*static_cast<int8_t *>(ptr));
        } else if (typeId == TypeInfo<char>::RegisteredId()) {
            LoadScalarValue(*static_cast<char *>(ptr));
        } else if (typeId == TypeInfo<float>::RegisteredId()) {
            LoadScalarValue(*static_cast<float *>(ptr));
        } else if (typeId == TypeInfo<double>::RegisteredId()) {
            LoadScalarValue(*static_cast<double *>(ptr));
        } else if (typeId == TypeInfo<std::string>::RegisteredId()) {
            LoadScalarValue(*static_cast<std::string *>(ptr));
        } else {
            const auto *node = GetTypeNode(typeId);
            SKY_ASSERT(node != nullptr && "type not registered");
            if (node == nullptr) {
                return;
            }

            if (node->serialization.jsonLoad != nullptr) {
                node->serialization.jsonLoad(ptr, *this);
                return;
            }

            if (node->info->staticInfo->isEnum) {
                LoadValueById(ptr, node->info->underlyingTypeId);
            } else {
                if (arrays.back().named || !value->IsObject()) {
                    SetError("Expected a reflected JSON object");
                    return;
                }
                if (!Start("classId")) {
                    SetError("Missing reflected JSON classId");
                    return;
                }
                const auto classId = LoadString();
                End();
                if (!error.empty())
                    return;
                if (Uuid::CreateFromString(classId) != typeId) {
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
                for (const auto &member : node->members) {
                    std::string memberName = member.first.data();
                    auto       *memberNode = GetTypeMember(memberName, typeId);
                    if (memberNode == nullptr) {
                        continue;
                    }

                    Any any = GetValueRawConst(ptr, typeId, memberName);
                    if (member.second.info->containerInfo != nullptr &&
                        member.second.info->containerInfo->valueType != TypeInfo<char>::RegisteredId()) {

                        auto *containerInfo = member.second.info->containerInfo;
                        auto  size          = StartArray(memberName);
                        if (containerInfo->sequenceView != nullptr) {
                            SequenceVisitor visitor(containerInfo, any.Data());
                            for (uint32_t i = 0; i < size; ++i) {
                                auto *arrayInst = visitor.Emplace();
                                LoadValueById(arrayInst, visitor.GetValueType());
                                if (!error.empty())
                                    break;
                                NextArrayElement();
                            }
                        }
                        if (error.empty())
                            SetValueRaw(ptr, typeId, memberName, any.Data());
                        End();
                    } else if (Start(memberName)) {
                        LoadValueById(any.Data(), member.second.info->registeredId);
                        if (error.empty())
                            SetValueRaw(ptr, typeId, memberName, any.Data());
                        End();
                    }
                    if (!error.empty())
                        break;
                }
                End();
            }
        }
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
