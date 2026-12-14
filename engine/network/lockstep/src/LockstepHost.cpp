//
// Created on 2026/10/01.
//

#include <network/lockstep/LockstepHost.h>

#include <network/detail/ByteCodec.h>

#include <algorithm>
#include <chrono>

namespace sky::net {

    LockstepHost::LockstepHost(NetworkHost &host, ILockstepSimulation &sim, const LockstepConfig &config)
        : host(host), sim(sim), config(config), tick(config.tickRateHz)
    {
        if (playerCount > 0) {
            lastKnownInputs.resize(playerCount);
        }
        connectObserver = host.AddConnectObserver([this](ConnectionId id) { HandleConnect(id); });
        disconnectObserver =
            host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason) { HandleDisconnect(id); });
        host.RegisterChannelHandler(LOCKSTEP_CHANNEL,
                                    [this](ConnectionId id, ChannelId channel, MessageSequence sequence,
                                           std::span<const uint8_t> payload) {
                                        HandleMessage(id, channel, sequence, payload);
                                    });
    }

    LockstepHost::~LockstepHost()
    {
        host.UnregisterChannelHandler(LOCKSTEP_CHANNEL);
        host.RemoveConnectObserver(connectObserver);
        host.RemoveDisconnectObserver(disconnectObserver);
    }

    LockstepResult LockstepHost::Start()
    {
        const LockstepResult result = ValidateLockstepConfig(config);
        deterministicMode = (result == LockstepResult::Ok);
        nextSubmitFrame = config.inputDelayFrames;
        lastKnownInputs.assign(playerCount, {});
        return result;
    }

    void LockstepHost::SubmitInput(std::span<const uint8_t> input)
    {
        const LockstepFrame frame = nextSubmitFrame++;
        std::vector<uint8_t> bytes(input.begin(), input.end());
        localInputs[frame] = bytes;

        if (authority) {
            if (localPlayer >= playerCount) {
                return;
            }
            auto &slot = collected[frame];
            slot.resize(playerCount);
            auto &present = collectedPresent[frame];
            present.resize(playerCount, false);
            slot[localPlayer] = bytes;
            if (!present[localPlayer]) {
                present[localPlayer] = true;
                ++collectedCount[frame];
            }
        } else if (IsValid(authorityConn)) {
            std::vector<uint8_t> message;
            ByteWriter writer(message);
            writer.U8(static_cast<uint8_t>(LockstepMessage::Input));
            writer.U64(frame);
            writer.U16(static_cast<uint16_t>(bytes.size()));
            writer.Bytes(bytes);
            host.Send(authorityConn, LOCKSTEP_CHANNEL, message, DeliveryMode::ReliableOrdered);
        }
    }

    void LockstepHost::Update(double deltaSeconds)
    {
        if (authority) {
            const uint32_t ticks = tick.Advance(deltaSeconds);
            for (uint32_t i = 0; i < ticks; ++i) {
                const LockstepFrame frame = currentFrame;
                if (!ReadyToAdvance(frame)) {
                    waitingForInputs = true;
                    break;
                }
                const auto inputs = collected[frame];
                AdvanceFrame(frame, inputs);
                BroadcastFrame(frame, inputs);
                if (config.hashCadenceFrames > 0 && (frame + 1) % config.hashCadenceFrames == 0) {
                    BroadcastHash(frame, lastStateHash);
                }
                collected.erase(frame);
                collectedCount.erase(frame);
                collectedPresent.erase(frame);
                ++currentFrame;
                waitingForInputs = false;
            }
            return;
        }

        if (config.enablePrediction) {
            // Advance locally using predicted remote inputs while we have our own input for the frame.
            while (true) {
                const LockstepFrame frame = currentFrame;
                auto local = localInputs.find(frame);
                if (local == localInputs.end()) {
                    waitingForInputs = true;
                    break;
                }
                std::vector<std::vector<uint8_t>> inputs(playerCount);
                for (LockstepPlayerId p = 0; p < playerCount; ++p) {
                    if (p == localPlayer) {
                        inputs[p] = local->second;
                    } else if (p < lastKnownInputs.size()) {
                        inputs[p] = lastKnownInputs[p];
                    }
                }
                AdvanceFrame(frame, inputs);
                ++currentFrame;
                waitingForInputs = false;
            }
            return;
        }

        // Non-predicting client: advance only when the authoritative frame for the next frame arrives.
        while (true) {
            auto it = incoming.find(currentFrame);
            if (it == incoming.end()) {
                waitingForInputs = true;
                break;
            }
            const LockstepFrame frame = currentFrame;
            const auto inputs = it->second;
            incoming.erase(it);
            AdvanceFrame(frame, inputs);
            ++currentFrame;
            waitingForInputs = false;
        }
    }

    LockstepResult LockstepHost::ApplyCorrection(LockstepFrame frame, LockstepPlayerId player,
                                                 std::span<const uint8_t> input)
    {
        if (!deterministicMode) {
            return LockstepResult::RollbackUnavailable;
        }
        if (currentFrame > frame && currentFrame - frame > config.rollbackMaxFrames) {
            RequestResync();
            return LockstepResult::RollbackDepthExceeded;
        }
        FrameRecord *record = FindFrame(frame);
        if (record == nullptr) {
            return LockstepResult::InvalidArgument;
        }
        std::vector<std::vector<uint8_t>> inputs = record->inputs;
        if (player >= inputs.size()) {
            inputs.resize(player + 1);
        }
        inputs[player].assign(input.begin(), input.end());
        return RollbackTo(frame, inputs);
    }

    void LockstepHost::AdvanceFrame(LockstepFrame frame, const std::vector<std::vector<uint8_t>> &inputs)
    {
        FrameRecord record;
        record.frame  = frame;
        record.inputs = inputs;
        sim.CaptureState(record.stateBefore);
        sim.Advance(frame, inputs);
        record.hashAfter = sim.StateHash();
        lastStateHash = record.hashAfter;
        if (traceRecorder != nullptr) {
            traceRecorder->Record(frame, lastStateHash);
        }

        if (!authority) {
            auto hashIt = authoritativeHashes.find(frame);
            if (hashIt != authoritativeHashes.end()) {
                if (hashIt->second != record.hashAfter) {
                    ++desyncCount;
                    RequestResync();
                }
                authoritativeHashes.erase(hashIt);
            }
        }

        ring.push_back(std::move(record));
        TrimRing();
        PruneLocalInputs();
    }

    LockstepStats LockstepHost::GetStats() const
    {
        LockstepStats s;
        s.rollbackCount           = rollbackCount;
        s.rollbackFramesSimulated = rollbackFramesSimulated;
        s.lastRollbackMs          = lastRollbackMs;
        s.maxRollbackMs           = maxRollbackMs;
        s.budgetExceededResyncs   = budgetExceededResyncs;
        s.desyncCount             = desyncCount;
        s.resyncCount             = resyncCount;
        return s;
    }

    LockstepResult LockstepHost::RollbackTo(LockstepFrame frame, const std::vector<std::vector<uint8_t>> &correctedInputs)
    {
        if (!deterministicMode) {
            return LockstepResult::RollbackUnavailable;
        }
        if (currentFrame > frame && currentFrame - frame > config.rollbackMaxFrames) {
            RequestResync();
            return LockstepResult::RollbackDepthExceeded;
        }
        FrameRecord *record = FindFrame(frame);
        if (record == nullptr) {
            return LockstepResult::InvalidArgument;
        }

        std::vector<uint8_t> preRollbackState;
        sim.CaptureState(preRollbackState);

        struct StagedReplay {
            FrameRecord                       *target = nullptr;
            std::vector<std::vector<uint8_t>>  inputs;
            std::vector<uint8_t>               stateBefore;
            uint64_t                           hashAfter = 0;
        };
        std::vector<StagedReplay> staged;
        staged.reserve(static_cast<size_t>(currentFrame - frame));

        const auto rollbackStart = std::chrono::steady_clock::now();
        ++rollbackCount;
        sim.RestoreState(record->stateBefore);
        for (LockstepFrame f = frame; f < currentFrame; ++f) {
            FrameRecord *r = FindFrame(f);
            std::vector<std::vector<uint8_t>> inputs = (f == frame) ? correctedInputs : (r ? r->inputs : correctedInputs);
            StagedReplay entry;
            entry.target = r;
            entry.inputs = inputs;
            if (f == frame && r != nullptr) {
                entry.stateBefore = r->stateBefore;
            } else {
                sim.CaptureState(entry.stateBefore);
            }
            sim.Advance(f, inputs);
            ++rollbackFramesSimulated;
            entry.hashAfter = sim.StateHash();
            staged.push_back(std::move(entry));

            if (config.rollbackBudgetMs > 0.0) {
                const double elapsedMs =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rollbackStart).count();
                if (elapsedMs > config.rollbackBudgetMs) {
                    // Restore pre-rollback state atomically so sim remains aligned with currentFrame until resync.
                    sim.RestoreState(preRollbackState);
                    lastRollbackMs = elapsedMs;
                    maxRollbackMs  = std::max(maxRollbackMs, elapsedMs);
                    ++budgetExceededResyncs;
                    RequestResync();
                    return LockstepResult::RollbackBudgetExceeded;
                }
            }
        }

        for (size_t i = 0; i < staged.size(); ++i) {
            auto &entry = staged[i];
            if (entry.target != nullptr) {
                entry.target->inputs      = std::move(entry.inputs);
                entry.target->stateBefore = std::move(entry.stateBefore);
                entry.target->hashAfter   = entry.hashAfter;
            }
            if (traceRecorder != nullptr) {
                traceRecorder->Record(frame + i, entry.hashAfter);
            }
        }
        lastRollbackMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rollbackStart).count();
        maxRollbackMs = std::max(maxRollbackMs, lastRollbackMs);
        lastStateHash = sim.StateHash();
        return LockstepResult::Ok;
    }

    void LockstepHost::HandleMessage(ConnectionId id, ChannelId channel, MessageSequence, std::span<const uint8_t> payload)
    {
        if (channel != LOCKSTEP_CHANNEL) {
            return;
        }
        ByteReader reader(payload);
        LockstepMessage msgType = LockstepMessage::Input;
        if (!ReadEnumChecked(reader, msgType, LockstepMessage::Input)) {
            return;
        }
        const std::span<const uint8_t> body = reader.Rest();
        switch (msgType) {
        case LockstepMessage::Input:
            if (authority) {
                HandleInputMessage(id, body);
            }
            break;
        case LockstepMessage::Frame:
            if (!authority) {
                HandleFrameMessage(body);
            }
            break;
        case LockstepMessage::Hash:
            if (!authority) {
                HandleHashMessage(body);
            }
            break;
        case LockstepMessage::ResyncRequest:
            if (authority) {
                SendResyncState(id);
            }
            break;
        case LockstepMessage::ResyncState:
            if (!authority) {
                HandleResyncState(body);
            }
            break;
        case LockstepMessage::ResyncChunk:
            if (!authority) {
                HandleResyncChunk(body);
            }
            break;
        case LockstepMessage::Count:
            break;
        }
    }

    void LockstepHost::HandleConnect(ConnectionId id)
    {
        if (authority) {
            LockstepPlayerId assigned = playerCount;
            for (LockstepPlayerId candidate = 0; candidate < playerCount; ++candidate) {
                if (candidate == localPlayer) {
                    continue;
                }
                if (playerConn.find(candidate) == playerConn.end()) {
                    assigned = candidate;
                    break;
                }
            }
            if (assigned >= playerCount) {
                host.Disconnect(id, DisconnectReason::Backpressure);
                return;
            }
            playerOf[id]         = assigned;
            playerConn[assigned] = id;
        } else {
            authorityConn = id;
        }
    }

    void LockstepHost::HandleDisconnect(ConnectionId id)
    {
        auto it = playerOf.find(id);
        if (it != playerOf.end()) {
            playerConn.erase(it->second);
            playerOf.erase(it);
        }
        if (id == authorityConn) {
            authorityConn = INVALID_CONNECTION_ID;
        }
    }

    void LockstepHost::HandleInputMessage(ConnectionId id, std::span<const uint8_t> payload)
    {
        constexpr LockstepFrame MAX_FUTURE_INPUT_FRAMES = 256u;
        ByteReader reader(payload);
        uint64_t frame = 0;
        uint16_t size = 0;
        if (!reader.U64(frame) || !reader.U16(size)) {
            return;
        }
        std::span<const uint8_t> bytes;
        if (!reader.Bytes(size, bytes) || !reader.Rest().empty()) {
            return;
        }
        if (frame < currentFrame || frame > currentFrame + MAX_FUTURE_INPUT_FRAMES) {
            return;
        }
        auto playerIt = playerOf.find(id);
        if (playerIt == playerOf.end()) {
            return;
        }
        const LockstepPlayerId player = playerIt->second;
        if (player >= playerCount) {
            return;
        }
        auto &slot = collected[frame];
        slot.resize(playerCount);
        auto &present = collectedPresent[frame];
        present.resize(playerCount, false);
        slot[player] = std::vector<uint8_t>(bytes.begin(), bytes.end());
        if (!present[player]) {
            present[player] = true;
            ++collectedCount[frame];
        }
    }

    void LockstepHost::HandleFrameMessage(std::span<const uint8_t> payload)
    {
        ByteReader reader(payload);
        uint64_t frame = 0;
        uint16_t count = 0;
        if (!reader.U64(frame) || !reader.U16(count)) {
            return;
        }
        std::vector<std::vector<uint8_t>> inputs(count);
        for (uint16_t i = 0; i < count; ++i) {
            uint16_t size = 0;
            if (!reader.U16(size)) {
                return;
            }
            std::span<const uint8_t> bytes;
            if (!reader.Bytes(size, bytes)) {
                return;
            }
            inputs[i].assign(bytes.begin(), bytes.end());
        }
        lastKnownInputs = inputs;

        if (frame >= currentFrame) {
            incoming[frame] = inputs;
        } else {
            FrameRecord *record = FindFrame(frame);
            if (record != nullptr && record->inputs != inputs) {
                RollbackTo(frame, inputs);
            }
        }
    }

    void LockstepHost::HandleHashMessage(std::span<const uint8_t> payload)
    {
        ByteReader reader(payload);
        uint64_t frame = 0;
        uint64_t hash = 0;
        if (!reader.U64(frame) || !reader.U64(hash)) {
            return;
        }
        // Buffer the authoritative hash; compared when this frame is applied.
        authoritativeHashes[frame] = hash;
    }

    void LockstepHost::HandleResyncState(std::span<const uint8_t> payload)
    {
        ByteReader reader(payload);
        uint64_t frame = 0;
        uint32_t size = 0;
        if (!reader.U64(frame) || !reader.U32(size) || size > LOCKSTEP_MAX_RESYNC_BYTES) {
            return;
        }
        std::span<const uint8_t> state;
        if (!reader.Bytes(size, state)) {
            return;
        }
        pendingResync = {};
        ApplyResyncState(frame, state);
    }

    void LockstepHost::HandleResyncChunk(std::span<const uint8_t> payload)
    {
        ByteReader reader(payload);
        uint64_t frame      = 0;
        uint32_t transferId = 0;
        uint32_t totalSize  = 0;
        uint16_t chunkIndex = 0;
        uint16_t chunkCount = 0;
        uint16_t chunkLen   = 0;
        if (!reader.U64(frame) || !reader.U32(transferId) || !reader.U32(totalSize) ||
            !reader.U16(chunkIndex) || !reader.U16(chunkCount) || !reader.U16(chunkLen)) {
            return;
        }
        if (chunkCount == 0 || chunkIndex >= chunkCount || totalSize == 0 || totalSize > LOCKSTEP_MAX_RESYNC_BYTES ||
            chunkLen == 0 || chunkLen > totalSize) {
            return;
        }
        std::span<const uint8_t> chunkData;
        if (!reader.Bytes(chunkLen, chunkData)) {
            return;
        }

        if (!pendingResync.active || pendingResync.transferId != transferId) {
            if (chunkIndex != 0) {
                return;
            }
            pendingResync = {};
            pendingResync.active     = true;
            pendingResync.frame      = frame;
            pendingResync.transferId = transferId;
            pendingResync.totalSize  = totalSize;
            pendingResync.chunkCount = chunkCount;
            pendingResync.buffer.reserve(totalSize);
        } else if (pendingResync.frame != frame || pendingResync.totalSize != totalSize ||
                   pendingResync.chunkCount != chunkCount || chunkIndex != pendingResync.receivedChunks) {
            pendingResync = {};
            return;
        }

        if (chunkData.size() > pendingResync.totalSize - pendingResync.buffer.size()) {
            pendingResync = {};
            return;
        }
        pendingResync.buffer.insert(pendingResync.buffer.end(), chunkData.begin(), chunkData.end());
        ++pendingResync.receivedChunks;

        if (pendingResync.receivedChunks == pendingResync.chunkCount) {
            if (pendingResync.buffer.size() == pendingResync.totalSize) {
                ApplyResyncState(pendingResync.frame, pendingResync.buffer);
            }
            pendingResync = {};
        }
    }

    void LockstepHost::ApplyResyncState(LockstepFrame frame, std::span<const uint8_t> state)
    {
        sim.RestoreState(state);
        currentFrame = frame;
        ring.clear();
        incoming.clear();
        lastStateHash = sim.StateHash();
        ++resyncCount;
    }

    void LockstepHost::BroadcastFrame(LockstepFrame frame, const std::vector<std::vector<uint8_t>> &inputs)
    {
        std::vector<uint8_t> message;
        ByteWriter writer(message);
        writer.U8(static_cast<uint8_t>(LockstepMessage::Frame));
        writer.U64(frame);
        writer.U16(static_cast<uint16_t>(inputs.size()));
        for (const auto &input : inputs) {
            writer.U16(static_cast<uint16_t>(input.size()));
            writer.Bytes(input);
        }
        for (auto &entry : playerConn) {
            host.Send(entry.second, LOCKSTEP_CHANNEL, message, DeliveryMode::ReliableOrdered);
        }
    }

    void LockstepHost::BroadcastHash(LockstepFrame frame, uint64_t hash)
    {
        std::vector<uint8_t> message;
        ByteWriter writer(message);
        writer.U8(static_cast<uint8_t>(LockstepMessage::Hash));
        writer.U64(frame);
        writer.U64(hash);
        for (auto &entry : playerConn) {
            host.Send(entry.second, LOCKSTEP_CHANNEL, message, DeliveryMode::ReliableOrdered);
        }
    }

    void LockstepHost::RequestResync()
    {
        if (!IsValid(authorityConn)) {
            return;
        }
        std::vector<uint8_t> message;
        ByteWriter writer(message);
        writer.U8(static_cast<uint8_t>(LockstepMessage::ResyncRequest));
        host.Send(authorityConn, LOCKSTEP_CHANNEL, message, DeliveryMode::ReliableOrdered);
    }

    void LockstepHost::SendResyncState(ConnectionId id)
    {
        std::vector<uint8_t> state;
        sim.CaptureState(state);
        if (state.size() > LOCKSTEP_MAX_RESYNC_BYTES) {
            return;
        }

        constexpr uint32_t SINGLE_HEADER_SIZE = 1u + 8u + 4u;
        constexpr uint32_t CHUNK_HEADER_SIZE  = 1u + 8u + 4u + 4u + 2u + 2u + 2u;
        const uint32_t maxPayload = host.GetMaxUserPayload(id);

        if (maxPayload == 0 || SINGLE_HEADER_SIZE + state.size() <= maxPayload) {
            std::vector<uint8_t> message;
            ByteWriter writer(message);
            writer.U8(static_cast<uint8_t>(LockstepMessage::ResyncState));
            writer.U64(currentFrame);
            writer.U32(static_cast<uint32_t>(state.size()));
            writer.Bytes(state);
            host.Send(id, LOCKSTEP_CHANNEL, message, DeliveryMode::ReliableOrdered);
            return;
        }

        if (maxPayload <= CHUNK_HEADER_SIZE || state.empty()) {
            return;
        }
        const uint32_t maxChunkBytes = maxPayload - CHUNK_HEADER_SIZE;
        const uint32_t totalSize     = static_cast<uint32_t>(state.size());
        const uint32_t chunkCount    = (totalSize + maxChunkBytes - 1u) / maxChunkBytes;
        if (chunkCount > 0xFFFFu) {
            return;
        }

        const uint32_t transferId = ++nextResyncTransferId;
        for (uint32_t index = 0; index < chunkCount; ++index) {
            const uint32_t offset   = index * maxChunkBytes;
            const uint32_t chunkLen = std::min(maxChunkBytes, totalSize - offset);
            std::vector<uint8_t> message;
            message.reserve(CHUNK_HEADER_SIZE + chunkLen);
            ByteWriter writer(message);
            writer.U8(static_cast<uint8_t>(LockstepMessage::ResyncChunk));
            writer.U64(currentFrame);
            writer.U32(transferId);
            writer.U32(totalSize);
            writer.U16(static_cast<uint16_t>(index));
            writer.U16(static_cast<uint16_t>(chunkCount));
            writer.U16(static_cast<uint16_t>(chunkLen));
            writer.Bytes(std::span<const uint8_t>(state.data() + offset, chunkLen));
            host.Send(id, LOCKSTEP_CHANNEL, message, DeliveryMode::ReliableOrdered);
        }
    }

    void LockstepHost::TrimRing()
    {
        while (ring.size() > static_cast<size_t>(config.rollbackMaxFrames) + 1) {
            ring.pop_front();
        }
    }

    void LockstepHost::PruneLocalInputs()
    {
        const LockstepFrame keepWindow = static_cast<LockstepFrame>(config.rollbackMaxFrames) + 2u;
        if (currentFrame <= keepWindow) {
            return;
        }
        const LockstepFrame cutoff = currentFrame - keepWindow;
        for (auto it = localInputs.begin(); it != localInputs.end();) {
            it = (it->first < cutoff) ? localInputs.erase(it) : std::next(it);
        }
    }

    LockstepHost::FrameRecord *LockstepHost::FindFrame(LockstepFrame frame)
    {
        for (auto &record : ring) {
            if (record.frame == frame) {
                return &record;
            }
        }
        return nullptr;
    }

    bool LockstepHost::ReadyToAdvance(LockstepFrame frame) const
    {
        auto it = collectedCount.find(frame);
        return it != collectedCount.end() && it->second >= playerCount;
    }

} // namespace sky::net
