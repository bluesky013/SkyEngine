//
// Created on 2026/12/15.
//

#pragma once

#include <core/math/Vector3.h>
#include <framework/world/Component.h>
#include <network/replication/ReplicationTypes.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::net {

    enum class DynamicFieldType : uint8_t {
        Bool   = 1,
        Int64  = 2,
        Float  = 3,
        Vec3   = 4,
        String = 5,
        Bytes  = 6,
        Count
    };

    struct DynamicFieldSlot {
        std::string          name;
        DynamicFieldType     type       = DynamicFieldType::Bool;
        bool                 boolVal    = false;
        int64_t              intVal     = 0;
        float                floatVal   = 0.0f;
        Vector3              vec3Val    = {0.0f, 0.0f, 0.0f};
        std::string          stringVal;
        std::vector<uint8_t> bytesVal;
    };

    // Script-agnostic dynamic property-bag component (up to 64 typed slots) for field-level delta replication.
    class DynamicReplicatedComponent final : public ComponentBase {
    public:
        static constexpr uint32_t MAX_SLOTS    = 64u;
        static constexpr uint32_t INVALID_SLOT = 0xFFFFFFFFu;

        DynamicReplicatedComponent()           = default;
        ~DynamicReplicatedComponent() override = default;

        static void Reflect(SerializationContext *context);

        COMPONENT_RUNTIME_INFO(DynamicReplicatedComponent)

        uint32_t DeclareSlot(std::string_view name, DynamicFieldType type);
        uint32_t FindSlot(std::string_view name) const;
        uint32_t SlotCount() const { return static_cast<uint32_t>(slots.size()); }

        std::string_view SlotName(uint32_t index) const;
        DynamicFieldType SlotType(uint32_t index) const;

        bool SetBool(uint32_t slot, bool value);
        bool SetInt64(uint32_t slot, int64_t value);
        bool SetFloat(uint32_t slot, float value);
        bool SetVec3(uint32_t slot, const Vector3 &value);
        bool SetString(uint32_t slot, std::string_view value);
        bool SetBytes(uint32_t slot, std::span<const uint8_t> value);

        bool GetBool(uint32_t slot, bool &out) const;
        bool GetInt64(uint32_t slot, int64_t &out) const;
        bool GetFloat(uint32_t slot, float &out) const;
        bool GetVec3(uint32_t slot, Vector3 &out) const;
        bool GetString(uint32_t slot, std::string &out) const;
        bool GetBytes(uint32_t slot, std::vector<uint8_t> &out) const;

        FieldMask DirtyMask() const { return dirtyMask; }
        uint32_t  Revision() const { return revision; }
        void      ClearDirtyMask() { dirtyMask = 0; }

        void EncodeSlot(uint32_t index, std::vector<uint8_t> &out) const;
        bool ApplySlot(uint32_t index, std::span<const uint8_t> data);

        void EncodeAll(std::vector<uint8_t> &out) const;
        bool ApplyAll(std::span<const uint8_t> data);

    private:
        void TouchSlot(uint32_t slot);

        std::vector<DynamicFieldSlot>               slots;
        std::unordered_map<std::string, uint32_t>   nameToSlot;
        FieldMask                                   dirtyMask = 0;
        uint32_t                                    revision  = 1;
    };

} // namespace sky::net
