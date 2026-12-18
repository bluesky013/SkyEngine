//
// Created on 2026/09/25.
//

#pragma once

#include <cstdint>

namespace sky::net {

    using ReplicationTypeId  = uint32_t;
    using ReplicatedEntityId = uint64_t;
    using SnapshotSequence   = uint32_t;
    using FieldMask          = uint64_t;

    inline constexpr uint32_t MAX_FIELD_COUNT = 64;

    enum class ReplicationMessage : uint8_t {
        Snapshot = 1,
        Spawn    = 2,
        Despawn  = 3,
        Ack      = 4,
        Count
    };

    // Per-member replication filter condition (modeled on UE ELifetimeCondition / Godot Synchronizer).
    enum class ReplicationCondition : uint8_t {
        Always = 0,
        InitialOnly,
        OwnerOnly,
        SkipOwner,
        OnChange,
        Count
    };

    struct ReplicationConfig {
        uint32_t tickRateHz                = 30;
        uint32_t maxEntitiesPerSnapshot    = 256;
        uint32_t bandwidthBudgetBytes      = 8192;
        uint32_t baselineRepairTicks       = 60;
        uint32_t maxMessageBytes           = 1200;
        float    starvationBoostPerTick    = 0.25f;
        uint32_t pendingSnapshotWindow     = 64;
        bool     enableCompression         = false;
        uint32_t compressionThresholdBytes = 256;
    };

} // namespace sky::net
