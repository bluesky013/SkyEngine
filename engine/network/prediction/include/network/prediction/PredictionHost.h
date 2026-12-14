//
// Created on 2026/12/13.
//

#pragma once

#include <network/prediction/IPredictedEntity.h>
#include <network/prediction/PredictionTypes.h>
#include <network/prediction/RewindHistoryBuffer.h>
#include <network/prediction/VisualErrorSmoother.h>

#include <network/ConnectionId.h>
#include <network/NetworkHost.h>

#include <cstdint>
#include <deque>
#include <map>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::net {

    // Wire codec for redundant client input bundles, standalone auth states, and replicated snapshot prefixes.
    class PredictionCodec {
    public:
        static bool BuildInputBundle(ReplicatedEntityId entity, std::span<const InputCommand> commands,
                                     std::vector<uint8_t> &out);
        static bool ParseInputBundle(std::span<const uint8_t> payload, ReplicatedEntityId &entity,
                                     std::vector<InputCommand> &commands, uint32_t maxPayloadBytes);

        static bool BuildAuthState(ReplicatedEntityId entity, InputSequence lastProcessedInput,
                                   std::span<const uint8_t> state, std::vector<uint8_t> &out);
        static bool ParseAuthState(std::span<const uint8_t> payload, ReplicatedEntityId &entity,
                                   InputSequence &lastProcessedInput, std::span<const uint8_t> &state);

        // Encodes/decodes [lastProcessedInputSeq (u32) | entityStateBytes] for embedding inside IReplicationRecord.
        static void EncodeSnapshotRecord(InputSequence lastProcessedInput, std::span<const uint8_t> state,
                                         std::vector<uint8_t> &out);
        static bool DecodeSnapshotRecord(std::span<const uint8_t> data, InputSequence &lastProcessedInput,
                                         std::span<const uint8_t> &state);
    };

    // Coordinates client-side local prediction, redundant input streaming, server-side ordered deduplicated
    // input application, reset-and-replay reconciliation, visual error smoothing, and server rewind history.
    class PredictionHost {
    public:
        explicit PredictionHost(NetworkHost &host, const PredictionConfig &config = {});
        ~PredictionHost();

        void SetServer(bool isServer) { server = isServer; }
        bool IsServer() const { return server; }

        const PredictionConfig &GetConfig() const { return config; }
        const PredictionStats  &GetStats() const { return stats; }

        // Client API: opt-in only locally controlled entities.
        void RegisterLocalPredictedEntity(ReplicatedEntityId entity, IPredictedEntity *target);
        void UnregisterLocalPredictedEntity(ReplicatedEntityId entity);
        bool IsLocallyPredicted(ReplicatedEntityId entity) const;

        // Client API: simulates input immediately, records history, and sends redundant unreliable input bundle.
        InputSequence SubmitLocalInput(ReplicatedEntityId entity, ConnectionId serverConn,
                                       std::span<const uint8_t> inputPayload);

        // Client API: re-transmits the redundant bundle of still-unacknowledged inputs without creating a new tick.
        bool FlushPendingInputs(ReplicatedEntityId entity, ConnectionId serverConn);

        // Client API: reconciles local predicted entity against authoritative server state and acked input seq.
        bool OnAuthoritativeSnapshot(ReplicatedEntityId entity, InputSequence lastProcessedInput,
                                     std::span<const uint8_t> authState);

        // Client API: advances visual error smoothing without modifying logical entity state.
        void           UpdateVisualSmoothing(double deltaSeconds);
        PredictionVec3 GetVisualOffset(ReplicatedEntityId entity) const;
        PredictionVec3 GetDisplayPosition(ReplicatedEntityId entity) const;
        InputSequence  GetLastAckedInput(ReplicatedEntityId entity) const;
        size_t         GetPendingInputCount(ReplicatedEntityId entity) const;

        // Server API: register predicted entity owned by a specific client connection.
        void RegisterServerEntity(ReplicatedEntityId entity, ConnectionId ownerConn, IPredictedEntity *target);
        void UnregisterServerEntity(ReplicatedEntityId entity);

        // Server API: applies queued validated inputs in ascending sequence order (bounded by maxInputsPerTick)
        // and records rewind history samples at serverTimeSec.
        uint32_t StepServer(double serverTimeSec = 0.0);

        InputSequence GetLastProcessedInput(ReplicatedEntityId entity) const;

        // Optional standalone authoritative push on PREDICTION_INPUT_CHANNEL (alternative to ReplicationHost).
        NetResult SendAuthoritativeState(ReplicatedEntityId entity, ConnectionId targetConn);

        const RewindHistoryBuffer &GetRewindHistory() const { return rewindHistory; }
        RewindHistoryBuffer       &GetRewindHistory() { return rewindHistory; }

    private:
        struct ClientHistoryEntry {
            InputSequence        sequence = 0;
            std::vector<uint8_t> input;
            std::vector<uint8_t> predictedState;
        };

        struct ClientPredictedState {
            IPredictedEntity               *target        = nullptr;
            InputSequence                   nextSequence  = 1;
            InputSequence                   lastAcked     = 0;
            std::deque<ClientHistoryEntry>  history;
            VisualErrorSmoother             smoother;
        };

        struct ServerEntityState {
            ConnectionId                                  ownerConn     = INVALID_CONNECTION_ID;
            IPredictedEntity                             *target        = nullptr;
            InputSequence                                 lastProcessed = 0;
            std::map<InputSequence, std::vector<uint8_t>> pendingInputs;
        };

        void HandleDisconnect(ConnectionId id);
        void HandleMessage(ConnectionId id, ChannelId channel, MessageSequence sequence,
                           std::span<const uint8_t> payload);

        NetworkHost               &host;
        PredictionConfig           config;
        PredictionStats            stats;
        bool                       server             = false;
        NetworkHost::ObserverToken disconnectObserver = 0;

        std::unordered_map<ReplicatedEntityId, ClientPredictedState> clientEntities;
        std::unordered_map<ReplicatedEntityId, ServerEntityState>    serverEntities;
        RewindHistoryBuffer                                          rewindHistory;
    };

} // namespace sky::net
