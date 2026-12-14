//
// Created on 2026/12/13.
//

#include <network/prediction/PredictionHost.h>

#include <network/detail/ByteCodec.h>

#include <algorithm>

namespace sky::net {

    bool PredictionCodec::BuildInputBundle(ReplicatedEntityId entity, std::span<const InputCommand> commands,
                                           std::vector<uint8_t> &out)
    {
        if (commands.empty() || commands.size() > 255u) {
            return false;
        }
        out.clear();
        ByteWriter writer(out);
        writer.U8(static_cast<uint8_t>(PredictionMessage::InputBundle));
        writer.U64(entity);
        writer.U8(static_cast<uint8_t>(commands.size()));
        for (const auto &cmd : commands) {
            if (cmd.payload.size() > 65535u) {
                out.clear();
                return false;
            }
            writer.U32(cmd.sequence);
            writer.U16(static_cast<uint16_t>(cmd.payload.size()));
            if (!cmd.payload.empty()) {
                writer.Bytes(cmd.payload);
            }
        }
        return true;
    }

    bool PredictionCodec::ParseInputBundle(std::span<const uint8_t> payload, ReplicatedEntityId &entity,
                                           std::vector<InputCommand> &commands, uint32_t maxPayloadBytes)
    {
        ByteReader        reader(payload);
        PredictionMessage kind = PredictionMessage::Count;
        if (!ReadEnumChecked(reader, kind, PredictionMessage::InputBundle) || kind != PredictionMessage::InputBundle) {
            return false;
        }
        ReplicatedEntityId parsedEntity = 0;
        uint8_t            count        = 0;
        if (!reader.U64(parsedEntity) || !reader.U8(count) || count == 0u) {
            return false;
        }
        std::vector<InputCommand> parsed;
        parsed.reserve(count);
        for (uint8_t i = 0; i < count; ++i) {
            InputSequence seq = 0;
            uint16_t      len = 0;
            if (!reader.U32(seq) || !reader.U16(len)) {
                return false;
            }
            if (len > maxPayloadBytes) {
                return false;
            }
            std::span<const uint8_t> bytes;
            if (len > 0u && !reader.Bytes(len, bytes)) {
                return false;
            }
            InputCommand cmd;
            cmd.sequence = seq;
            cmd.payload.assign(bytes.begin(), bytes.end());
            parsed.push_back(std::move(cmd));
        }
        if (!reader.Rest().empty()) {
            return false;
        }
        entity   = parsedEntity;
        commands = std::move(parsed);
        return true;
    }

    bool PredictionCodec::BuildAuthState(ReplicatedEntityId entity, InputSequence lastProcessedInput,
                                         std::span<const uint8_t> state, std::vector<uint8_t> &out)
    {
        if (state.size() > 65535u) {
            return false;
        }
        out.clear();
        ByteWriter writer(out);
        writer.U8(static_cast<uint8_t>(PredictionMessage::AuthState));
        writer.U64(entity);
        writer.U32(lastProcessedInput);
        writer.U16(static_cast<uint16_t>(state.size()));
        if (!state.empty()) {
            writer.Bytes(state);
        }
        return true;
    }

    bool PredictionCodec::ParseAuthState(std::span<const uint8_t> payload, ReplicatedEntityId &entity,
                                         InputSequence &lastProcessedInput, std::span<const uint8_t> &state)
    {
        ByteReader        reader(payload);
        PredictionMessage kind = PredictionMessage::Count;
        if (!ReadEnumChecked(reader, kind, PredictionMessage::InputBundle) || kind != PredictionMessage::AuthState) {
            return false;
        }
        ReplicatedEntityId       parsedEntity = 0;
        InputSequence            parsedSeq    = 0;
        uint16_t                 len          = 0;
        std::span<const uint8_t> parsedState;
        if (!reader.U64(parsedEntity) || !reader.U32(parsedSeq) || !reader.U16(len)) {
            return false;
        }
        if (len > 0u && !reader.Bytes(len, parsedState)) {
            return false;
        }
        if (!reader.Rest().empty()) {
            return false;
        }
        entity             = parsedEntity;
        lastProcessedInput = parsedSeq;
        state              = parsedState;
        return true;
    }

    void PredictionCodec::EncodeSnapshotRecord(InputSequence lastProcessedInput, std::span<const uint8_t> state,
                                               std::vector<uint8_t> &out)
    {
        out.clear();
        out.reserve(sizeof(InputSequence) + state.size());
        ByteWriter writer(out);
        writer.U32(lastProcessedInput);
        if (!state.empty()) {
            writer.Bytes(state);
        }
    }

    bool PredictionCodec::DecodeSnapshotRecord(std::span<const uint8_t> data, InputSequence &lastProcessedInput,
                                               std::span<const uint8_t> &state)
    {
        ByteReader    reader(data);
        InputSequence parsedSeq = 0;
        if (!reader.U32(parsedSeq)) {
            return false;
        }
        lastProcessedInput = parsedSeq;
        state              = reader.Rest();
        return true;
    }

    PredictionHost::PredictionHost(NetworkHost &host, const PredictionConfig &config)
        : host(host), config(config), rewindHistory(config.rewindWindowSeconds)
    {
        disconnectObserver =
            host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason) { HandleDisconnect(id); });
        host.RegisterChannelHandler(
            PREDICTION_INPUT_CHANNEL,
            [this](ConnectionId id, ChannelId channel, MessageSequence seq, std::span<const uint8_t> payload) {
                HandleMessage(id, channel, seq, payload);
            });
    }

    PredictionHost::~PredictionHost()
    {
        host.UnregisterChannelHandler(PREDICTION_INPUT_CHANNEL);
        host.RemoveDisconnectObserver(disconnectObserver);
    }

    void PredictionHost::RegisterLocalPredictedEntity(ReplicatedEntityId entity, IPredictedEntity *target)
    {
        if (target == nullptr) {
            return;
        }
        auto &entry = clientEntities[entity];
        entry.target = target;
    }

    void PredictionHost::UnregisterLocalPredictedEntity(ReplicatedEntityId entity)
    {
        clientEntities.erase(entity);
    }

    bool PredictionHost::IsLocallyPredicted(ReplicatedEntityId entity) const
    {
        return clientEntities.find(entity) != clientEntities.end();
    }

    InputSequence PredictionHost::SubmitLocalInput(ReplicatedEntityId entity, ConnectionId serverConn,
                                                   std::span<const uint8_t> inputPayload)
    {
        const auto it = clientEntities.find(entity);
        if (it == clientEntities.end() || it->second.target == nullptr) {
            return 0;
        }
        if (inputPayload.size() > config.maxInputPayloadBytes) {
            return 0;
        }
        auto &state = it->second;
        const InputSequence seq = state.nextSequence++;

        // Simulate locally right away before server confirmation arrives.
        state.target->SimulateInput(inputPayload, config.fixedDeltaSeconds);

        ClientHistoryEntry record;
        record.sequence = seq;
        record.input.assign(inputPayload.begin(), inputPayload.end());
        state.target->CapturePredictedState(record.predictedState);
        state.history.push_back(std::move(record));

        const uint32_t maxHist = config.maxInputHistory > 0u ? config.maxInputHistory : 1u;
        while (state.history.size() > maxHist) {
            state.history.pop_front();
        }

        // Pack the most recent N unacknowledged inputs in ascending sequence order for loss resilience.
        FlushPendingInputs(entity, serverConn);
        return seq;
    }

    bool PredictionHost::FlushPendingInputs(ReplicatedEntityId entity, ConnectionId serverConn)
    {
        const auto it = clientEntities.find(entity);
        if (it == clientEntities.end() || it->second.history.empty() || !IsValid(serverConn)) {
            return false;
        }
        const auto    &history    = it->second.history;
        const uint32_t redundancy = std::max<uint32_t>(1u, config.inputRedundancyCount);
        const size_t   count      = std::min<size_t>(redundancy, history.size());
        const size_t   startIdx   = history.size() - count;

        std::vector<InputCommand> bundle;
        bundle.reserve(count);
        for (size_t i = startIdx; i < history.size(); ++i) {
            InputCommand cmd;
            cmd.sequence = history[i].sequence;
            cmd.payload  = history[i].input;
            bundle.push_back(std::move(cmd));
        }

        std::vector<uint8_t> wire;
        if (!PredictionCodec::BuildInputBundle(entity, bundle, wire)) {
            return false;
        }
        const NetResult res = host.Send(serverConn, PREDICTION_INPUT_CHANNEL, wire, DeliveryMode::UnreliableSequenced);
        if (res == NetResult::Ok) {
            ++stats.inputsSent;
            return true;
        }
        return false;
    }

    bool PredictionHost::OnAuthoritativeSnapshot(ReplicatedEntityId entity, InputSequence lastProcessedInput,
                                                 std::span<const uint8_t> authState)
    {
        const auto it = clientEntities.find(entity);
        if (it == clientEntities.end() || it->second.target == nullptr) {
            return false;
        }
        auto &state = it->second;
        if (lastProcessedInput < state.lastAcked) {
            return false; // Ignore out-of-order older authoritative snapshots.
        }

        // Peek matching checkpoint without mutating history until authoritative state is accepted.
        size_t dropCount         = 0;
        bool   matchedPrediction = false;
        while (dropCount < state.history.size() && state.history[dropCount].sequence < lastProcessedInput) {
            ++dropCount;
        }
        if (dropCount < state.history.size() && state.history[dropCount].sequence == lastProcessedInput) {
            const auto &predicted = state.history[dropCount].predictedState;
            if (predicted.size() == authState.size() &&
                std::equal(predicted.begin(), predicted.end(), authState.begin())) {
                matchedPrediction = true;
            }
            ++dropCount;
        }
        if (matchedPrediction) {
            state.lastAcked = lastProcessedInput;
            for (size_t i = 0; i < dropCount; ++i) {
                state.history.pop_front();
            }
            return true;
        }
        if (dropCount >= state.history.size()) {
            std::vector<uint8_t> currentState;
            state.target->CapturePredictedState(currentState);
            if (currentState.size() == authState.size() &&
                std::equal(currentState.begin(), currentState.end(), authState.begin())) {
                state.lastAcked = lastProcessedInput;
                state.history.clear();
                return true;
            }
        }

        // Misprediction or missing checkpoint: validate and restore BEFORE committing ack/history trim.
        const PredictionVec3 prevPos = state.target->GetLogicalPosition();
        if (!state.target->RestorePredictedState(authState)) {
            return false;
        }
        state.lastAcked = lastProcessedInput;
        for (size_t i = 0; i < dropCount; ++i) {
            state.history.pop_front();
        }
        ++stats.reconciliations;

        if (state.history.size() > config.maxReplayInputs) {
            // Excessive unacknowledged backlog: fall back to full authoritative reset and snap display offset.
            state.history.clear();
            state.smoother.Reset();
            ++stats.snapCorrections;
            return true;
        }

        for (auto &entry : state.history) {
            state.target->SimulateInput(entry.input, config.fixedDeltaSeconds);
            state.target->CapturePredictedState(entry.predictedState);
            ++stats.replayedInputs;
        }

        const PredictionVec3 nextPos = state.target->GetLogicalPosition();
        const PredictionVec3 errorDelta = prevPos - nextPos;
        if (!state.smoother.AddCorrection(errorDelta, config.snapThreshold, config.errorEpsilon)) {
            ++stats.snapCorrections;
        }
        return true;
    }

    void PredictionHost::UpdateVisualSmoothing(double deltaSeconds)
    {
        for (auto &entry : clientEntities) {
            entry.second.smoother.Update(deltaSeconds, config.smoothingTimeConstant, config.errorEpsilon);
        }
    }

    PredictionVec3 PredictionHost::GetVisualOffset(ReplicatedEntityId entity) const
    {
        const auto it = clientEntities.find(entity);
        return it == clientEntities.end() ? PredictionVec3{} : it->second.smoother.CurrentOffset();
    }

    PredictionVec3 PredictionHost::GetDisplayPosition(ReplicatedEntityId entity) const
    {
        const auto it = clientEntities.find(entity);
        if (it == clientEntities.end() || it->second.target == nullptr) {
            return {};
        }
        return it->second.target->GetLogicalPosition() + it->second.smoother.CurrentOffset();
    }

    InputSequence PredictionHost::GetLastAckedInput(ReplicatedEntityId entity) const
    {
        const auto it = clientEntities.find(entity);
        return it == clientEntities.end() ? 0 : it->second.lastAcked;
    }

    size_t PredictionHost::GetPendingInputCount(ReplicatedEntityId entity) const
    {
        const auto it = clientEntities.find(entity);
        return it == clientEntities.end() ? 0u : it->second.history.size();
    }

    void PredictionHost::RegisterServerEntity(ReplicatedEntityId entity, ConnectionId ownerConn,
                                              IPredictedEntity *target)
    {
        if (target == nullptr) {
            return;
        }
        auto &entry = serverEntities[entity];
        entry.ownerConn = ownerConn;
        entry.target    = target;
    }

    void PredictionHost::UnregisterServerEntity(ReplicatedEntityId entity)
    {
        serverEntities.erase(entity);
        rewindHistory.RemoveEntity(entity);
    }

    uint32_t PredictionHost::StepServer(double serverTimeSec)
    {
        uint32_t totalApplied = 0;
        const uint32_t perTickCap = std::max<uint32_t>(1u, config.maxInputsPerTick);
        for (auto &pair : serverEntities) {
            auto &entry = pair.second;
            if (entry.target == nullptr) {
                continue;
            }
            uint32_t processedThisTick = 0;
            while (!entry.pendingInputs.empty() && processedThisTick < perTickCap) {
                auto it = entry.pendingInputs.begin();
                const InputSequence seq = it->first;
                if (seq <= entry.lastProcessed) {
                    ++stats.inputsDeduplicated;
                    entry.pendingInputs.erase(it);
                    continue;
                }
                std::vector<uint8_t> sanitized;
                if (entry.target->ValidateInput(it->second, sanitized)) {
                    entry.target->SimulateInput(sanitized, config.fixedDeltaSeconds);
                    ++stats.inputsApplied;
                    ++totalApplied;
                } else {
                    ++stats.inputsRejected;
                }
                entry.lastProcessed = seq;
                entry.pendingInputs.erase(it);
                ++processedThisTick;
            }
            std::vector<uint8_t> state;
            entry.target->CapturePredictedState(state);
            rewindHistory.Record(pair.first, serverTimeSec, entry.target->GetLogicalPosition(), state);
        }
        return totalApplied;
    }

    InputSequence PredictionHost::GetLastProcessedInput(ReplicatedEntityId entity) const
    {
        const auto it = serverEntities.find(entity);
        return it == serverEntities.end() ? 0 : it->second.lastProcessed;
    }

    NetResult PredictionHost::SendAuthoritativeState(ReplicatedEntityId entity, ConnectionId targetConn)
    {
        const auto it = serverEntities.find(entity);
        if (it == serverEntities.end() || it->second.target == nullptr) {
            return NetResult::InvalidArgument;
        }
        std::vector<uint8_t> state;
        it->second.target->CapturePredictedState(state);
        std::vector<uint8_t> wire;
        if (!PredictionCodec::BuildAuthState(entity, it->second.lastProcessed, state, wire)) {
            return NetResult::PayloadTooLarge;
        }
        return host.Send(targetConn, PREDICTION_INPUT_CHANNEL, wire, DeliveryMode::UnreliableSequenced);
    }

    void PredictionHost::HandleDisconnect(ConnectionId id)
    {
        if (!server) {
            return;
        }
        for (auto &pair : serverEntities) {
            if (pair.second.ownerConn == id) {
                pair.second.pendingInputs.clear();
            }
        }
    }

    void PredictionHost::HandleMessage(ConnectionId id, ChannelId channel, MessageSequence /*sequence*/,
                                       std::span<const uint8_t> payload)
    {
        if (channel != PREDICTION_INPUT_CHANNEL || payload.empty()) {
            return;
        }
        ByteReader        peek(payload);
        PredictionMessage kind = PredictionMessage::Count;
        if (!ReadEnumChecked(peek, kind, PredictionMessage::InputBundle)) {
            ++stats.protocolErrors;
            return;
        }

        if (server && kind == PredictionMessage::InputBundle) {
            ReplicatedEntityId        entity = 0;
            std::vector<InputCommand> commands;
            if (!PredictionCodec::ParseInputBundle(payload, entity, commands, config.maxInputPayloadBytes)) {
                ++stats.protocolErrors;
                return;
            }
            const auto it = serverEntities.find(entity);
            if (it == serverEntities.end() || it->second.ownerConn != id) {
                ++stats.inputsRejected;
                return;
            }
            auto &state = it->second;
            for (auto &cmd : commands) {
                if (cmd.sequence == 0u || cmd.sequence <= state.lastProcessed) {
                    ++stats.inputsDeduplicated;
                    continue;
                }
                if (state.pendingInputs.find(cmd.sequence) != state.pendingInputs.end()) {
                    ++stats.inputsDeduplicated;
                    continue;
                }
                if (state.pendingInputs.size() >= config.maxServerInputQueue) {
                    ++stats.inputsRejected;
                    continue;
                }
                state.pendingInputs.emplace(cmd.sequence, std::move(cmd.payload));
            }
            return;
        }

        if (!server && kind == PredictionMessage::AuthState) {
            ReplicatedEntityId       entity   = 0;
            InputSequence            lastProc = 0;
            std::span<const uint8_t> authState;
            if (!PredictionCodec::ParseAuthState(payload, entity, lastProc, authState)) {
                ++stats.protocolErrors;
                return;
            }
            OnAuthoritativeSnapshot(entity, lastProc, authState);
            return;
        }

        ++stats.protocolErrors;
    }

} // namespace sky::net
