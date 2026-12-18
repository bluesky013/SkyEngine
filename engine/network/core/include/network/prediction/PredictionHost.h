//
// Created on 2026/12/13.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/NetworkTypes.h>
#include <network/prediction/PredictionTypes.h>
#include <network/prediction/RewindHistoryBuffer.h>
#include <network/prediction/VisualErrorSmoother.h>

#include <cstdint>
#include <deque>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::net {

    class IPredictedEntity;
    class NetworkHost;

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

        static void EncodeSnapshotRecord(InputSequence lastProcessedInput, std::span<const uint8_t> state,
                                         std::vector<uint8_t> &out);
        static bool DecodeSnapshotRecord(std::span<const uint8_t> data, InputSequence &lastProcessedInput,
                                         std::span<const uint8_t> &state);
    };

    // Coordinates local prediction, redundant input streaming, server token-bucket pacing, and rewind history.
    class PredictionHost {
    public:
        explicit PredictionHost(NetworkHost &host, const PredictionConfig &config = {});
        ~PredictionHost();

        void SetServer(bool isServer) { server = isServer; }
        bool IsServer() const { return server; }

        const PredictionConfig &GetConfig() const { return config; }
        const PredictionStats  &GetStats() const { return stats; }

        void RegisterLocalPredictedEntity(ReplicatedEntityId entity, IPredictedEntity *target);
        void UnregisterLocalPredictedEntity(ReplicatedEntityId entity);
        bool IsLocallyPredicted(ReplicatedEntityId entity) const;

        InputSequence SubmitLocalInput(ReplicatedEntityId entity, ConnectionId serverConn,
                                       std::span<const uint8_t> inputPayload);
        bool          FlushPendingInputs(ReplicatedEntityId entity, ConnectionId serverConn);
        bool          OnAuthoritativeSnapshot(ReplicatedEntityId entity, InputSequence lastProcessedInput,
                                              std::span<const uint8_t> authState);

        void           UpdateVisualSmoothing(double deltaSeconds);
        PredictionVec3 GetVisualOffset(ReplicatedEntityId entity) const;
        PredictionVec3 GetDisplayPosition(ReplicatedEntityId entity) const;
        InputSequence  GetLastAckedInput(ReplicatedEntityId entity) const;
        size_t         GetPendingInputCount(ReplicatedEntityId entity) const;

        void RegisterServerEntity(ReplicatedEntityId entity, ConnectionId ownerConn, IPredictedEntity *target);
        void UnregisterServerEntity(ReplicatedEntityId entity);

        uint32_t      StepServer(double serverTimeSec = 0.0);
        InputSequence GetLastProcessedInput(ReplicatedEntityId entity) const;
        NetResult     SendAuthoritativeState(ReplicatedEntityId entity, ConnectionId targetConn);

        const RewindHistoryBuffer &GetRewindHistory() const { return rewindHistory; }
        RewindHistoryBuffer       &GetRewindHistory() { return rewindHistory; }

    private:
        struct ClientHistoryEntry {
            InputSequence        sequence = 0;
            std::vector<uint8_t> input;
            std::vector<uint8_t> predictedState;
        };

        struct ClientPredictedState {
            IPredictedEntity               *target       = nullptr;
            InputSequence                   nextSequence = 1;
            InputSequence                   lastAcked    = 0;
            std::vector<uint8_t>            lastAckedState;
            std::deque<ClientHistoryEntry>  history;
            VisualErrorSmoother             smoother;
        };

        struct ServerEntityState {
            ConnectionId              ownerConn       = INVALID_CONNECTION_ID;
            IPredictedEntity         *target          = nullptr;
            InputSequence             lastProcessed   = 0;
            float                     inputTokens     = 0.0f;
            bool                      tokensSeeded    = false;
            std::vector<InputCommand> pendingInputs;
        };

        DeliveryMode InputDeliveryMode() const;
        void         HandleDisconnect(ConnectionId id);
        void         HandleMessage(ConnectionId id, ChannelId channel, MessageSequence sequence,
                                   std::span<const uint8_t> payload);

        NetworkHost     &host;
        PredictionConfig config;
        PredictionStats  stats;
        bool             server             = false;
        ObserverToken    disconnectObserver = 0;

        std::unordered_map<ReplicatedEntityId, ClientPredictedState> clientEntities;
        std::unordered_map<ReplicatedEntityId, ServerEntityState>    serverEntities;
        RewindHistoryBuffer                                          rewindHistory;
    };

} // namespace sky::net
