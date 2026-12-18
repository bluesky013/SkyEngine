//
// Created on 2026/12/15.
//

#include <network/world/DynamicReplicatedComponent.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <network/detail/ByteCodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace sky::net {

    namespace {

        constexpr uint8_t DYNAMIC_WIRE_VERSION   = 2u;
        constexpr size_t  MAX_DYNAMIC_NAME_BYTES = 128u;
        constexpr size_t  MAX_DYNAMIC_BLOB_BYTES = 16384u;

        bool IsValidFieldType(DynamicFieldType type)
        {
            const uint8_t v = static_cast<uint8_t>(type);
            return v >= static_cast<uint8_t>(DynamicFieldType::Bool) &&
                   v < static_cast<uint8_t>(DynamicFieldType::Count);
        }

        struct DecodedSlot {
            std::string                                                                      name;
            DynamicFieldType                                                                 type = DynamicFieldType::Bool;
            std::variant<bool, int64_t, float, Vector3, std::string, std::vector<uint8_t>>   value{false};
        };

        template <typename VariantT>
        VariantT DefaultValueFor(DynamicFieldType type)
        {
            switch (type) {
            case DynamicFieldType::Bool:   return false;
            case DynamicFieldType::Int64:  return int64_t{0};
            case DynamicFieldType::Float:  return 0.0f;
            case DynamicFieldType::Vec3:   return Vector3{0.0f, 0.0f, 0.0f};
            case DynamicFieldType::String: return std::string{};
            case DynamicFieldType::Bytes:  return std::vector<uint8_t>{};
            case DynamicFieldType::Count:  break;
            }
            return false;
        }

        template <typename VariantT>
        bool SlotValueEquals(DynamicFieldType type, const VariantT &a, const VariantT &b)
        {
            switch (type) {
            case DynamicFieldType::Bool:
                return std::get<bool>(a) == std::get<bool>(b);
            case DynamicFieldType::Int64:
                return std::get<int64_t>(a) == std::get<int64_t>(b);
            case DynamicFieldType::Float: {
                const float fa = std::get<float>(a);
                const float fb = std::get<float>(b);
                return std::memcmp(&fa, &fb, sizeof(float)) == 0;
            }
            case DynamicFieldType::Vec3: {
                const Vector3 &va = std::get<Vector3>(a);
                const Vector3 &vb = std::get<Vector3>(b);
                return std::memcmp(&va, &vb, sizeof(Vector3)) == 0;
            }
            case DynamicFieldType::String:
                return std::get<std::string>(a) == std::get<std::string>(b);
            case DynamicFieldType::Bytes:
                return std::get<std::vector<uint8_t>>(a) == std::get<std::vector<uint8_t>>(b);
            case DynamicFieldType::Count:
                break;
            }
            return false;
        }

        template <typename VariantT>
        void EncodeSlotPayload(DynamicFieldType type, const VariantT &val, ByteWriter &writer)
        {
            writer.U8(static_cast<uint8_t>(type));
            switch (type) {
            case DynamicFieldType::Bool:
                writer.U8(std::get<bool>(val) ? 1u : 0u);
                break;
            case DynamicFieldType::Int64:
                writer.U64(static_cast<uint64_t>(std::get<int64_t>(val)));
                break;
            case DynamicFieldType::Float:
                writer.F32(std::get<float>(val));
                break;
            case DynamicFieldType::Vec3: {
                const Vector3 &v = std::get<Vector3>(val);
                writer.F32(v.x);
                writer.F32(v.y);
                writer.F32(v.z);
                break;
            }
            case DynamicFieldType::String: {
                const std::string &s   = std::get<std::string>(val);
                const size_t       len = std::min(s.size(), MAX_DYNAMIC_BLOB_BYTES);
                writer.U16(static_cast<uint16_t>(len));
                writer.Bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(s.data()), len));
                break;
            }
            case DynamicFieldType::Bytes: {
                const auto  &b   = std::get<std::vector<uint8_t>>(val);
                const size_t len = std::min(b.size(), MAX_DYNAMIC_BLOB_BYTES);
                writer.U16(static_cast<uint16_t>(len));
                writer.Bytes(std::span<const uint8_t>(b.data(), len));
                break;
            }
            case DynamicFieldType::Count:
                break;
            }
        }

        bool DecodeSlotPayload(DecodedSlot &slot, ByteReader &reader)
        {
            DynamicFieldType wireType = DynamicFieldType::Count;
            if (!ReadEnumChecked(reader, wireType, DynamicFieldType::Bool)) {
                return false;
            }
            slot.type = wireType;
            switch (wireType) {
            case DynamicFieldType::Bool: {
                uint8_t v = 0;
                if (!reader.U8(v) || v > 1u) {
                    return false;
                }
                slot.value = (v != 0u);
                return true;
            }
            case DynamicFieldType::Int64: {
                uint64_t v = 0;
                if (!reader.U64(v)) {
                    return false;
                }
                slot.value = static_cast<int64_t>(v);
                return true;
            }
            case DynamicFieldType::Float: {
                float v = 0.0f;
                if (!reader.F32(v) || !std::isfinite(v)) {
                    return false;
                }
                slot.value = v;
                return true;
            }
            case DynamicFieldType::Vec3: {
                Vector3 v{};
                if (!reader.F32(v.x) || !reader.F32(v.y) || !reader.F32(v.z) ||
                    !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
                    return false;
                }
                slot.value = v;
                return true;
            }
            case DynamicFieldType::String: {
                uint16_t                 len = 0;
                std::span<const uint8_t> bytes;
                if (!reader.U16(len) || len > MAX_DYNAMIC_BLOB_BYTES || !reader.Bytes(len, bytes)) {
                    return false;
                }
                slot.value = std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
                return true;
            }
            case DynamicFieldType::Bytes: {
                uint16_t                 len = 0;
                std::span<const uint8_t> bytes;
                if (!reader.U16(len) || len > MAX_DYNAMIC_BLOB_BYTES || !reader.Bytes(len, bytes)) {
                    return false;
                }
                slot.value = std::vector<uint8_t>(bytes.begin(), bytes.end());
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
        if (name.empty() || name.size() > MAX_DYNAMIC_NAME_BYTES || !IsValidFieldType(type) ||
            slots.size() >= MAX_SLOTS) {
            return INVALID_SLOT;
        }
        if (nameToSlot.find(name) != nameToSlot.end()) {
            return INVALID_SLOT;
        }
        const uint32_t idx = static_cast<uint32_t>(slots.size());
        Slot           slot;
        slot.name  = std::string(name);
        slot.type  = type;
        slot.value = DefaultValueFor<SlotValue>(type);
        nameToSlot.emplace(slot.name, idx);
        slots.push_back(std::move(slot));
        BumpRevision();
        return idx;
    }

    uint32_t DynamicReplicatedComponent::FindSlot(std::string_view name) const
    {
        const auto it = nameToSlot.find(name);
        return it == nameToSlot.end() ? INVALID_SLOT : it->second;
    }

    std::string_view DynamicReplicatedComponent::SlotName(uint32_t index) const
    {
        return index < slots.size() ? std::string_view(slots[index].name) : std::string_view{};
    }

    bool DynamicReplicatedComponent::TryGetSlotType(uint32_t index, DynamicFieldType &out) const
    {
        if (index >= slots.size()) {
            return false;
        }
        out = slots[index].type;
        return true;
    }

    void DynamicReplicatedComponent::BumpRevision()
    {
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
        auto &cur = std::get<bool>(slots[slot].value);
        if (cur != value) {
            cur = value;
            BumpRevision();
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetInt64(uint32_t slot, int64_t value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Int64) {
            return false;
        }
        auto &cur = std::get<int64_t>(slots[slot].value);
        if (cur != value) {
            cur = value;
            BumpRevision();
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetFloat(uint32_t slot, float value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Float || !std::isfinite(value)) {
            return false;
        }
        auto &cur = std::get<float>(slots[slot].value);
        if (std::memcmp(&cur, &value, sizeof(float)) != 0) {
            cur = value;
            BumpRevision();
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetVec3(uint32_t slot, const Vector3 &value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Vec3 ||
            !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
            return false;
        }
        auto &cur = std::get<Vector3>(slots[slot].value);
        if (std::memcmp(&cur, &value, sizeof(Vector3)) != 0) {
            cur = value;
            BumpRevision();
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetString(uint32_t slot, std::string_view value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::String ||
            value.size() > MAX_DYNAMIC_BLOB_BYTES) {
            return false;
        }
        auto &cur = std::get<std::string>(slots[slot].value);
        if (cur != value) {
            cur.assign(value.data(), value.size());
            BumpRevision();
        }
        return true;
    }

    bool DynamicReplicatedComponent::SetBytes(uint32_t slot, std::span<const uint8_t> value)
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Bytes ||
            value.size() > MAX_DYNAMIC_BLOB_BYTES) {
            return false;
        }
        auto &cur = std::get<std::vector<uint8_t>>(slots[slot].value);
        if (cur.size() != value.size() || (!value.empty() && std::memcmp(cur.data(), value.data(), value.size()) != 0)) {
            cur.assign(value.begin(), value.end());
            BumpRevision();
        }
        return true;
    }

    bool DynamicReplicatedComponent::GetBool(uint32_t slot, bool &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Bool) {
            return false;
        }
        out = std::get<bool>(slots[slot].value);
        return true;
    }

    bool DynamicReplicatedComponent::GetInt64(uint32_t slot, int64_t &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Int64) {
            return false;
        }
        out = std::get<int64_t>(slots[slot].value);
        return true;
    }

    bool DynamicReplicatedComponent::GetFloat(uint32_t slot, float &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Float) {
            return false;
        }
        out = std::get<float>(slots[slot].value);
        return true;
    }

    bool DynamicReplicatedComponent::GetVec3(uint32_t slot, Vector3 &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Vec3) {
            return false;
        }
        out = std::get<Vector3>(slots[slot].value);
        return true;
    }

    bool DynamicReplicatedComponent::GetString(uint32_t slot, std::string &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::String) {
            return false;
        }
        out = std::get<std::string>(slots[slot].value);
        return true;
    }

    bool DynamicReplicatedComponent::GetBytes(uint32_t slot, std::vector<uint8_t> &out) const
    {
        if (slot >= slots.size() || slots[slot].type != DynamicFieldType::Bytes) {
            return false;
        }
        out = std::get<std::vector<uint8_t>>(slots[slot].value);
        return true;
    }

    void DynamicReplicatedComponent::EncodeAll(std::vector<uint8_t> &out) const
    {
        out.clear();
        ByteWriter writer(out);
        writer.U8(DYNAMIC_WIRE_VERSION);
        writer.U8(static_cast<uint8_t>(slots.size()));
        for (const auto &slot : slots) {
            const size_t nameLen = std::min(slot.name.size(), MAX_DYNAMIC_NAME_BYTES);
            writer.U16(static_cast<uint16_t>(nameLen));
            writer.Bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(slot.name.data()), nameLen));
            EncodeSlotPayload(slot.type, slot.value, writer);
        }
    }

    bool DynamicReplicatedComponent::ApplyAll(std::span<const uint8_t> data, std::vector<uint32_t> *changedSlotsOut)
    {
        ByteReader reader(data);
        uint8_t    version = 0;
        uint8_t    count   = 0;
        if (!reader.U8(version) || version != DYNAMIC_WIRE_VERSION || !reader.U8(count) || count > MAX_SLOTS) {
            return false;
        }

        // Phase 1: parse and validate every slot (duplicate names, type compatibility, MAX_SLOTS) before mutating.
        std::vector<DecodedSlot>        parsed;
        std::unordered_set<std::string> seenNames;
        parsed.reserve(count);
        size_t newSlotsNeeded = 0;

        for (uint8_t i = 0; i < count; ++i) {
            uint16_t                 nameLen = 0;
            std::span<const uint8_t> nameBytes;
            if (!reader.U16(nameLen) || nameLen == 0u || nameLen > MAX_DYNAMIC_NAME_BYTES ||
                !reader.Bytes(nameLen, nameBytes)) {
                return false;
            }
            DecodedSlot slot;
            slot.name.assign(reinterpret_cast<const char *>(nameBytes.data()), nameBytes.size());
            if (!seenNames.insert(slot.name).second || !DecodeSlotPayload(slot, reader)) {
                return false;
            }
            const uint32_t existing = FindSlot(slot.name);
            if (existing == INVALID_SLOT) {
                ++newSlotsNeeded;
            } else if (slots[existing].type != slot.type) {
                return false;
            }
            parsed.push_back(std::move(slot));
        }
        if (!reader.Rest().empty() || slots.size() + newSlotsNeeded > MAX_SLOTS) {
            return false;
        }

        // Phase 2: commit atomically; all checks above guarantee every write succeeds.
        if (changedSlotsOut != nullptr) {
            changedSlotsOut->clear();
        }
        bool anyChanged = false;
        for (auto &incoming : parsed) {
            uint32_t idx = FindSlot(incoming.name);
            if (idx == INVALID_SLOT) {
                idx = static_cast<uint32_t>(slots.size());
                nameToSlot.emplace(incoming.name, idx);
                slots.push_back(Slot{std::move(incoming.name), incoming.type, std::move(incoming.value)});
                anyChanged = true;
                if (changedSlotsOut != nullptr) {
                    changedSlotsOut->push_back(idx);
                }
            } else if (!SlotValueEquals(slots[idx].type, slots[idx].value, incoming.value)) {
                slots[idx].value = std::move(incoming.value);
                anyChanged       = true;
                if (changedSlotsOut != nullptr) {
                    changedSlotsOut->push_back(idx);
                }
            }
        }
        if (anyChanged) {
            BumpRevision();
        }
        return true;
    }

} // namespace sky::net
