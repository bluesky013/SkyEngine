//
// Created on 2026/12/15.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/NetworkHost.h>

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::net {

    class NetworkWorldSession;

    enum class ScriptNetworkEventKind : uint8_t {
        Connected    = 1,
        Disconnected = 2,
        Message      = 3,
        Rpc          = 4,
        OnRep        = 5,
        Count
    };

    // Pure value-semantic event record for script runtimes (Python/Lua/C#) drained on the main thread.
    struct ScriptNetworkEvent {
        uint8_t              kind             = 0;
        uint64_t             connectionHandle = 0;
        uint64_t             sessionId        = 0;
        uint64_t             entityId         = 0;
        uint8_t              channel          = 0;
        uint32_t             rpcId            = 0;
        uint32_t             reason           = 0;
        std::string          fieldName;
        std::vector<uint8_t> payload;
    };

    // Script-agnostic value-handle facade over NetworkWorldSession: zero std::span/std::function/script-engine deps.
    class NetworkScriptFacade {
    public:
        explicit NetworkScriptFacade(uint32_t maxBufferedEvents = 1024);
        ~NetworkScriptFacade();

        NetworkScriptFacade(const NetworkScriptFacade &)            = delete;
        NetworkScriptFacade &operator=(const NetworkScriptFacade &) = delete;

        bool Attach(NetworkWorldSession &session);
        void Detach();
        bool IsAttached() const { return session != nullptr; }

        bool     SendBytes(uint64_t connectionHandle, uint8_t channel, const std::vector<uint8_t> &payload,
                           bool reliable = true);
        bool     RegisterScriptRpc(const std::string &rpcName, uint8_t allowedKind, bool requireOwner = true);
        bool     CallServerRpc(uint64_t entityId, const std::string &rpcName, const std::vector<uint8_t> &payload);
        bool     CallOwnerClientRpc(uint64_t entityId, const std::string &rpcName, const std::vector<uint8_t> &payload);
        uint32_t CallMulticastRpc(uint64_t entityId, const std::string &rpcName, const std::vector<uint8_t> &payload);

        std::vector<ScriptNetworkEvent> PollEvents();
        uint32_t                        PendingEventCount() const { return static_cast<uint32_t>(events.size()); }

        bool     IsServer() const;
        bool     IsApplyingReplication() const;
        uint64_t GetLocalSessionId() const;
        bool     HasAuthority(uint64_t entityId) const;
        bool     IsLocallyOwned(uint64_t entityId) const;

        uint64_t FindHandle(ConnectionId id) const;

    private:
        uint64_t AllocateHandle(ConnectionId id);
        void     PushEvent(ScriptNetworkEvent &&ev);

        NetworkWorldSession       *session            = nullptr;
        uint32_t                   maxBufferedEvents  = 1024;
        uint64_t                   nextHandle         = 1;
        NetworkHost::ObserverToken connectObserver    = 0;
        NetworkHost::ObserverToken disconnectObserver = 0;

        std::unordered_map<uint64_t, ConnectionId>                         handleToConn;
        std::unordered_map<ConnectionId, uint64_t, ConnectionIdHash>       connToHandle;
        std::vector<uint32_t>                                              registeredRpcIds;
        std::deque<ScriptNetworkEvent>                                     events;
    };

} // namespace sky::net
