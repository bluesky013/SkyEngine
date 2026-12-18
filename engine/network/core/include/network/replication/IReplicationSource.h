//
// Created on 2026/09/25.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/replication/ReplicationTypes.h>

#include <functional>
#include <span>
#include <vector>

namespace sky::net {

    // One replicated component instance moving opaque encoded state and optional per-field masks.
    class IReplicationRecord {
    public:
        virtual ~IReplicationRecord() = default;

        virtual ReplicatedEntityId Entity() const = 0;
        virtual ReplicationTypeId  Type() const   = 0;

        virtual void Encode(std::vector<uint8_t> &out) const = 0;

        virtual FieldMask DirtyMask() const { return 0; }

        // Non-zero monotonic revision skips re-encoding unchanged records; 0 disables tracking.
        virtual uint32_t Revision() const { return 0; }

        virtual void Apply(std::span<const uint8_t> data) = 0;

        // Fallible apply hooks used by SnapshotCodec and handover to detect malformed payloads.
        virtual bool TryApply(std::span<const uint8_t> data)
        {
            Apply(data);
            return true;
        }

        virtual uint32_t FieldCount() const { return 0; }

        virtual void EncodeField(uint32_t index, std::vector<uint8_t> &out) const
        {
            (void)index;
            (void)out;
        }

        virtual void ApplyField(uint32_t index, std::span<const uint8_t> data)
        {
            (void)index;
            (void)data;
        }

        virtual bool TryApplyField(uint32_t index, std::span<const uint8_t> data)
        {
            ApplyField(index, data);
            return true;
        }
    };

    // Data-driven source seam; iteration order is deterministic and stabilized by entity id.
    class IReplicationSource {
    public:
        virtual ~IReplicationSource() = default;

        virtual void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) = 0;

        virtual float Priority(const IReplicationRecord &record) const
        {
            (void)record;
            return 1.0f;
        }

        virtual bool IsRelevant(const IReplicationRecord &record) const
        {
            (void)record;
            return true;
        }

        virtual bool IsRelevantFor(const IReplicationRecord &record, ConnectionId connection) const
        {
            (void)connection;
            return IsRelevant(record);
        }

        virtual float PriorityFor(const IReplicationRecord &record, ConnectionId connection) const
        {
            (void)connection;
            return Priority(record);
        }

        // Optional per-field condition mask for connection-aware filtering (e.g. OwnerOnly / SkipOwner).
        virtual FieldMask AllowedFieldsFor(const IReplicationRecord &record, ConnectionId connection,
                                           bool isInitialSync) const
        {
            (void)record;
            (void)connection;
            (void)isInitialSync;
            return ~static_cast<FieldMask>(0);
        }

        virtual IReplicationRecord *CreateReplica(ReplicatedEntityId entity, ReplicationTypeId type)  = 0;
        virtual bool                DestroyReplica(ReplicatedEntityId entity, ReplicationTypeId type) = 0;
        virtual IReplicationRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId type)    = 0;
    };

} // namespace sky::net
