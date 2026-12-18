//
// Created on 2026/12/13.
//

#include <network/prediction/PredictionHost.h>

#include <network/NetworkHost.h>
#include <network/detail/ByteCodec.h>
#include <network/prediction/IPredictedEntity.h>

#include <algorithm>

namespace sky::net {

    namespace {

        InputSequence NextNonZeroSeq(InputSequence seq)
        {
            const InputSequence next = seq + 1u;
            return next == 0u ? 1u : next;
        }

        bool SeqBefore(InputSequence a, InputSequence b) { return SeqGreater(b, a); }

    } // namespace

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
        if (reader.Remaining() < static_cast<size_t>(count) * 6u) {
            return false;
        }
        std::vector<InputCommand> parsed;
        parsed.reserve(count);
        for (uint8_t i = 0; i < count; ++i) {
            InputSequence seq = 0;
            uint16_t      len = 0;
            if (!reader.U32(seq) || !reader.U16(len) || len > maxPayloadBytes) {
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

    DeliveryMode PredictionHost::InputDeliveryMode() const
    {
        for (uint8_t r = 0; r < static_cast<uint8_t>(NetworkRole::Count); ++r) {
            ITransport *transport = host.GetTransport(static_cast<NetworkRole>(r));
            if (transport != nullptr) {
                return transport->GetCaps().Supports(DeliveryMode::UnreliableSequenced)
                           ? DeliveryMode::UnreliableSequenced
                           : DeliveryMode::ReliableOrdered;
            }
        }
        return DeliveryMode::UnreliableSequenced;
    }

    void PredictionHost::RegisterLocalPredictedEntity(ReplicatedEntityId entity, IPredictedEntity *target)
    {
        if (target == nullptr) {
            return;
        }
        ClientPredictedState state;
        state.target = target;
        clientEntities[entity] = std::move(state);
    }

    void PredictionHost::UnregisterLocalPredictedEntity(ReplicatedEntityId entity) { clientEntities.erase(entity); }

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
        auto               &state = it->second;
        const InputSequence seq   = state.nextSequence;
        state.nextSequence        = NextNonZeroSeq(seq);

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
        const uint32_t redundancy = std::clamp<uint32_t>(config.inputRedundancyCount, 1u, 255u);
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
        const NetResult res = host.Send(serverConn, PREDICTION_INPUT_CHANNEL, wire, InputDeliveryMode());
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
        if (state.lastAcked != 0u && (lastProcessedInput == 0u || SeqBefore(lastProcessedInput, state.lastAcked))) {
            return false;
        }
        if (lastProcessedInput == state.lastAcked && !state.lastAckedState.empty() &&
            state.lastAckedState.size() == authState.size() &&
            std::equal(state.lastAckedState.begin(), state.lastAckedState.end(), authState.begin())) {
            return true;
        }

        size_t dropCount         = 0;
        bool   matchedPrediction = false;
        while (dropCount < state.history.size() &&
               (lastProcessedInput != 0u && SeqBefore(state.history[dropCount].sequence, lastProcessedInput))) {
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
            state.lastAckedState.assign(authState.begin(), authState.end());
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
                state.lastAckedState.assign(authState.begin(), authState.end());
                state.history.clear();
                return true;
            }
        }

        const PredictionVec3 prevPos = state.target->GetLogicalPosition();
        if (!state.target->RestorePredictedState(authState)) {
            return false;
        }
        state.lastAcked = lastProcessedInput;
        state.lastAckedState.assign(authState.begin(), authState.end());
        for (size_t i = 0; i < dropCount; ++i) {
            state.history.pop_front();
        }
        ++stats.reconciliations;

        // If trimmed history has a gap after lastProcessedInput or exceeds maxReplayInputs, snap cleanly.
        const bool hasGap = !state.history.empty() && lastProcessedInput != 0u &&
                            state.history.front().sequence != NextNonZeroSeq(lastProcessedInput);
        if (hasGap || state.history.size() > config.maxReplayInputs) {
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

        const PredictionVec3 nextPos    = state.target->GetLogicalPosition();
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
        ServerEntityState state;
        state.ownerConn    = ownerConn;
        state.target       = target;
        state.inputTokens  = static_cast<float>(std::max<uint32_t>(1u, config.maxInputsPerTick));
        state.tokensSeeded = true;
        serverEntities[entity] = std::move(state);
    }

    void PredictionHost::UnregisterServerEntity(ReplicatedEntityId entity)
    {
        serverEntities.erase(entity);
        rewindHistory.RemoveEntity(entity);
    }

    uint32_t PredictionHost::StepServer(double serverTimeSec)
    {
        uint32_t       totalApplied = 0;
        const uint32_t perTickCap   = std::max<uint32_t>(1u, config.maxInputsPerTick);
        const float    maxBurst     = static_cast<float>(perTickCap);

        for (auto &pair : serverEntities) {
            auto &entry = pair.second;
            if (entry.target == nullptr) {
                continue;
            }
            // Rolling token bucket: allows bounded jitter catch-up up to maxInputsPerTick while capping sustained rate to 1/tick.
            if (!entry.tokensSeeded) {
                entry.inputTokens  = maxBurst;
                entry.tokensSeeded = true;
            } else {
                entry.inputTokens = std::min(maxBurst, entry.inputTokens + 1.0f);
            }

            std::sort(entry.pendingInputs.begin(), entry.pendingInputs.end(),
                      [](const InputCommand &a, const InputCommand &b) { return SeqBefore(a.sequence, b.sequence); });

            uint32_t processedThisTick = 0;
            size_t   consumed          = 0;
            while (consumed < entry.pendingInputs.size() && processedThisTick < perTickCap &&
                   entry.inputTokens >= 1.0f) {
                const InputCommand &cmd = entry.pendingInputs[consumed];
                if (entry.lastProcessed != 0u && !SeqGreater(cmd.sequence, entry.lastProcessed)) {
                    ++stats.inputsDeduplicated;
                    ++consumed;
                    continue;
                }
                std::vector<uint8_t> sanitized;
                if (entry.target->ValidateInput(cmd.payload, sanitized)) {
                    entry.target->SimulateInput(sanitized, config.fixedDeltaSeconds);
                    ++stats.inputsApplied;
                    ++totalApplied;
                } else {
                    ++stats.inputsRejected;
                }
                entry.lastProcessed = cmd.sequence;
                entry.inputTokens -= 1.0f;
                ++processedThisTick;
                ++consumed;
            }
            if (consumed > 0) {
                entry.pendingInputs.erase(entry.pendingInputs.begin(),
                                          entry.pendingInputs.begin() + static_cast<std::ptrdiff_t>(consumed));
            }
            rewindHistory.Record(pair.first, serverTimeSec, entry.target->GetLogicalPosition());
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
        return host.Send(targetConn, PREDICTION_INPUT_CHANNEL, wire, InputDeliveryMode());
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
            auto          &state        = it->second;
            const uint32_t maxQueue     = std::max<uint32_t>(2u, config.maxServerInputQueue);
            for (auto &cmd : commands) {
                if (cmd.sequence == 0u ||
                    (state.lastProcessed != 0u && !SeqGreater(cmd.sequence, state.lastProcessed))) {
                    ++stats.inputsDeduplicated;
                    continue;
                }
                // Reject far-future sequence injections that would freeze input progression.
                const int32_t ahead = (state.lastProcessed == 0u) ? static_cast<int32_t>(cmd.sequence)
                                                                  : SeqDiff(cmd.sequence, state.lastProcessed);
                if (ahead <= 0 || static_cast<uint32_t>(ahead) > maxQueue) {
                    ++stats.inputsRejected;
                    continue;
                }
                const bool dup = std::any_of(state.pendingInputs.begin(), state.pendingInputs.end(),
                                             [&](const InputCommand &existing) {
                                                 return existing.sequence == cmd.sequence;
                                             });
                if (dup) {
                    ++stats.inputsDeduplicated;
                    continue;
                }
                if (state.pendingInputs.size() >= maxQueue) {
                    ++stats.inputsRejected;
                    continue;
                }
                state.pendingInputs.push_back(std::move(cmd));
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
