//
// Created on 2026/12/15.
//

#include <network/world/DynamicReplicatedComponent.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <network/detail/ByteCodec.h>

#include <cstring>

namespace sky::net {

    namespace {

        constexpr size_t MAX_DYNAMIC_BLOB_BYTES = 16384u;

        bool IsValidFieldType(DynamicFieldType type)
        {
            const uint8_t v = static_cast<uint8_t>(type);
            return v >= static_cast<uint8_t>(DynamicFieldType::Bool) &&
                   v < static_cast<uint8_t>(DynamicFieldType::Count);
        }

        void EncodeSlotPayload(const DynamicFieldSlot &slot, ByteWriter &writer)
        {
            writer.U8(static_cast<uint8_t>(slot.type));
            switch (slot.type) {
            case DynamicFieldType::Bool:
                writer.U8(slot.boolVal ? 1u : 0u);
                break;
            case DynamicFieldType::Int64:
                writer.U64(static_cast<uint64_t>(slot.intVal));
                break;
            case DynamicFieldType::Float:
                writer.F32(slot.floatVal);
                break;
            case DynamicFieldType::Vec3:
                writer.F32(slot.vec3Val.x);
                writer.F32(slot.vec3Val.y);
                writer.F32(slot.vec3Val.z);
                break;
            case DynamicFieldType::String: {
                const size_t len = slot.stringVal.size() > MAX_DYNAMIC_BLOB_BYTES ? MAX_DYNAMIC_BLOB_BYTES
                                                                                   : slot.stringVal.size();
                writer.U16(static_cast<uint16_t>(len));
                writer.Bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(slot.stringVal.data()), len));
                break;
            }
            case DynamicFieldType::Bytes: {
                const size_t len = slot.bytesVal.size() > MAX_DYNAMIC_BLOB_BYTES ? MAX_DYNAMIC_BLOB_BYTES
                                                                                  : slot.bytesVal.size();
                writer.U16(static_cast<uint16_t>(len));
                writer.Bytes(std::span<const uint8_t>(slot.bytesVal.data(), len));
                break;
            }
            case DynamicFieldType::Count:
                break;
            }
        }

        bool DecodeSlotPayload(DynamicFieldSlot &slot, ByteReader &reader)
        {
            DynamicFieldType wireType = DynamicFieldType::Count;
            if (!ReadEnumChecked(reader, wireType, DynamicFieldType::Bool) || wireType != slot.type) {
                return false;
            }
            switch (wireType) {
            case DynamicFieldType::Bool: {
                uint8_t v = 0;
                if (!reader.U8(v) || v > 1u) {
                    return false;
                }
                slot.boolVal = (v != 0u);
                return true;
            }
            case DynamicFieldType::Int64: {
                uint64_t v = 0;
                if (!reader.U64(v)) {
                    return false;
                }
                slot.intVal = static_cast<int64_t>(v);
                return true;
            }
            case DynamicFieldType::Float: {
                float v = 0.0f;
                if (!reader.F32(v)) {
                    return false;
                }
                slot.floatVal = v;
                return true;
            }
            case DynamicFieldType::Vec3: {
                Vector3 v{};
                if (!reader.F32(v.x) || !reader.F32(v.y) || !reader.F32(v.z)) {
                    return false;
                }
                slot.vec3Val = v;
                return true;
            }
            case DynamicFieldType::String: {
                uint16_t len = 0;
                std::span<const uint8_t> bytes;
                if (!reader.U16(len) || len > MAX_DYNAMIC_BLOB_BYTES || !reader.Bytes(len, bytes)) {
                    return false;
                }
                slot.stringVal.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
                return true;
            }
            case DynamicFieldType::Bytes: {
                uint16_t len = 0;
                std::span<const uint8_t> bytes;
                if (!reader.U16(len) || len > MAX_DYNAMIC_BLOB_BYTES || !reader.Bytes(len, bytes)) {
                    return false;
                }
                slot.bytesVal.assign(bytes.begin(), bytes.end());
                return true;
            }
            case DynamicFieldType::Count:
                break;
            }
            return false;
        }

    } // namespace

    void DynamicReplicatedComponent::Reflect(SerializationContext *context)
    {
        if (context == nullptr) {
            return;
        }
        context->Register<DynamicReplicatedComponent>("DynamicReplicatedComponent");
        ComponentFactory::Get()->RegisterComponent<DynamicReplicatedComponent>(*context, "Network");
    }

    uint32_t DynamicReplicatedComponent::DeclareSlot(std::string_view name, DynamicFieldType type)
    {
        if (name.empty() || !IsValidFieldType(type) || slots.size() >= MAX_SLOTS) {
            return INVALID_SLOT;
        }
        const std::string key(name);
        if (nameToSlot.find(key) != nameToSlot.end()) {
            return INVALID_SLOT;
        }
        const uint32_t idx = static_cast<uint32_t>(slots.size());
        DynamicFieldSlot slot;
        slot.name = key;
        slot.type = type;
        slots.push_back(std::move(slot));
        nameToSlot.emplace(key, idx);
        TouchSlot(idx);
        return idx;
    }

    uint32_t DynamicReplicatedComponent::FindSlot(std::string_view name) const
    {
        const auto it = nameToSlot.find(std::string(name));
        return it == nameToSlot.end() ? INVALID_SLOT : it->second;
    }

    std::string_view DynamicReplicatedComponent::SlotName(uint32_t index) const
    {
        return index < slots.size() ? std::string_view(slots[index].name) : std::string_view{};
    }

    DynamicFieldType DynamicReplicatedComponent::SlotType(uint32_t index) const
    {
        return index < slots.size() ? slots[index].type : DynamicFieldType::Count;
    }

    void DynamicReplicatedComponent::TouchSlot(uint32_t slot)
    {
        if (slot < MAX_SLOTS) {
            dirtyMask |= (static_cast<FieldMask>(1u) << slot);
        }
        ++revision;
        if (revision == 0u) {
            revision = 1u;
        }
    }

    bool DynamicReplicatedComponent::SetBool(uint32_t slot, bool value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Bool) {
            return false;
        }
        if (slots[slot].boolVal != value) {
            slots[slot].boolVal = value;
            TouchSlot(slot);
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetInt64(uint32_t slot, int64_t value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Int64) {
            return false;
        }
        if (slots[slot].intVal != value) {
            slots[slot].intVal = value;
            TouchSlot(slot);
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetFloat(uint32_t slot, float value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Float) {
            return false;
        }
        if (std::memcmp(&slots[slot].floatVal, &value, sizeof(float)) != 0) {
            slots[slot].floatVal = value;
            TouchSlot(slot);
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetVec3(uint32_t slot, const Vector3 &value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Vec3) {
            return false;
        }
        if (std::memcmp(&slots[slot].vec3Val, &value, sizeof(Vector3)) != 0) {
            slots[slot].vec3Val = value;
            TouchSlot(slot);
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetString(uint32_t slot, std::string_view value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::String || value.size() > MAX_DYNAMIC_BLOB_BYTES) {
            return false;
        }
        if (slots[slot].stringVal != value) {
            slots[slot].stringVal.assign(value.data(), value.size());
            TouchSlot(slot);
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetBytes(uint32_t slot, std::span<const uint8_t> value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Bytes || value.size() > MAX_DYNAMIC_BLOB_BYTES) {
            return false;
        }
        if (slots[slot].bytesVal.size() != value.size() ||
            (!value.empty() && std::memcmp(slots[slot].bytesVal.data(), value.data(), value.size()) != 0)) {
            slots[slot].bytesVal.assign(value.begin(), value.end());
            TouchSlot(slot);
        }
        return true;
    }

    bool DynamicReplicatedComponent::GetBool(uint32_t slot, bool &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Bool) {
            return false;
        }
        out = slots[slot].boolVal;
        return true;
    }

    bool DynamicReplicatedComponent::GetInt64(uint32_t slot, int64_t &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Int64) {
            return false;
        }
        out = slots[slot].intVal;
        return true;
    }

    bool DynamicReplicatedComponent::GetFloat(uint32_t slot, float &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Float) {
            return false;
        }
        out = slots[slot].floatVal;
        return true;
    }

    bool DynamicReplicatedComponent::GetVec3(uint32_t slot, Vector3 &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Vec3) {
            return false;
        }
        out = slots[slot].vec3Val;
        return true;
    }

    bool DynamicReplicatedComponent::GetString(uint32_t slot, std::string &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::String) {
            return false;
        }
        out = slots[slot].stringVal;
        return true;
    }

    bool DynamicReplicatedComponent::GetBytes(uint32_t slot, std::vector<uint8_t> &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Bytes) {
            return false;
        }
        out = slots[slot].bytesVal;
        return true;
    }

    void DynamicReplicatedComponent::EncodeSlot(uint32_t index, std::vector<uint8_t> &out) const
    {
        out.clear();
        if (index >= slots.size()) {
            return;
        }
        ByteWriter writer(out);
        EncodeSlotPayload(slots[index], writer);
    }

    bool DynamicReplicatedComponent::ApplySlot(uint32_t index, std::span<const uint8_t> data)
    {
        if (index >= slots.size()) {
            return false;
        }
        ByteReader reader(data);
        if (!DecodeSlotPayload(slots[index], reader) || !reader.Rest().empty()) {
            return false;
        }
        return true;
    }

    void DynamicReplicatedComponent::EncodeAll(std::vector<uint8_t> &out) const
    {
        out.clear();
        ByteWriter writer(out);
        writer.U8(static_cast<uint8_t>(slots.size()));
        for (const auto &slot : slots) {
            EncodeSlotPayload(slot, writer);
        }
    }

    bool DynamicReplicatedComponent::ApplyAll(std::span<const uint8_t> data)
    {
        ByteReader reader(data);
        uint8_t    count = 0;
        if (!reader.U8(count) || count != slots.size()) {
            return false;
        }
        for (uint8_t i = 0; i < count; ++i) {
            if (!DecodeSlotPayload(slots[i], reader)) {
                return false;
            }
        }
        return reader.Rest().empty();
    }

} // namespace sky::net
