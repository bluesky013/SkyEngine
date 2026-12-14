//
// Created on 2026/12/15.
//

#include <network/world/NetworkScriptFacade.h>

#include <framework/world/Actor.h>
#include <network/NetworkChannels.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkRpcHost.h>
#include <network/world/NetworkWorldHost.h>
#include <network/world/NetworkWorldSession.h>

#include <span>

namespace sky::net {

    NetworkScriptFacade::NetworkScriptFacade(uint32_t maxBufferedEvents)
        : maxBufferedEvents(maxBufferedEvents > 0u ? maxBufferedEvents : 1u)
    {
    }

    NetworkScriptFacade::~NetworkScriptFacade()
    {
        Detach();
    }

    bool NetworkScriptFacade::Attach(NetworkWorldSession &target)
    {
        Detach();
        if (target.GetHost() == nullptr || target.GetSource() == nullptr || target.GetRpcHost() == nullptr) {
            return false;
        }
        session = &target;
        NetworkHost &host = *session->GetHost();

        for (const ConnectionId id : host.GetActiveConnections()) {
            AllocateHandle(id);
        }

        connectObserver = host.AddConnectObserver([this](ConnectionId id) {
            const uint64_t handle = AllocateHandle(id);
            ScriptNetworkEvent ev;
            ev.kind             = static_cast<uint8_t>(ScriptNetworkEventKind::Connected);
            ev.connectionHandle = handle;
            ev.sessionId        = session->GetHost()->GetSession(id).value;
            PushEvent(std::move(ev));
        });

        disconnectObserver = host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason reason) {
            const uint64_t handle = FindHandle(id);
            if (handle != 0u) {
                handleToConn.erase(handle);
                connToHandle.erase(id);
            }
            ScriptNetworkEvent ev;
            ev.kind             = static_cast<uint8_t>(ScriptNetworkEventKind::Disconnected);
            ev.connectionHandle = handle;
            ev.reason           = static_cast<uint32_t>(reason);
            PushEvent(std::move(ev));
        });

        host.SetMessageHandler([this](ConnectionId id, ChannelId channel, MessageSequence,
                                      std::span<const uint8_t> payload) {
            if (channel < CHANNEL_USER_BASE) {
                return;
            }
            ScriptNetworkEvent ev;
            ev.kind             = static_cast<uint8_t>(ScriptNetworkEventKind::Message);
            ev.connectionHandle = FindHandle(id);
            ev.sessionId        = session->GetHost()->GetSession(id).value;
            ev.channel          = channel;
            ev.payload.assign(payload.begin(), payload.end());
            PushEvent(std::move(ev));
        });

        session->GetSource()->SetOnRepCallback(
            [this](ReplicatedEntityId entity, const Uuid &, std::string_view fieldName) {
                ScriptNetworkEvent ev;
                ev.kind      = static_cast<uint8_t>(ScriptNetworkEventKind::OnRep);
                ev.entityId  = entity;
                ev.fieldName = std::string(fieldName);
                PushEvent(std::move(ev));
            });

        return true;
    }

    void NetworkScriptFacade::Detach()
    {
        if (session == nullptr) {
            return;
        }
        if (auto *rpc = session->GetRpcHost()) {
            for (const uint32_t id : registeredRpcIds) {
                rpc->UnregisterHandler(id);
            }
        }
        registeredRpcIds.clear();

        if (auto *src = session->GetSource()) {
            src->SetOnRepCallback(nullptr);
        }
        if (auto *host = session->GetHost()) {
            host->SetMessageHandler(nullptr);
            host->RemoveConnectObserver(connectObserver);
            host->RemoveDisconnectObserver(disconnectObserver);
        }
        connectObserver    = 0;
        disconnectObserver = 0;
        handleToConn.clear();
        connToHandle.clear();
        events.clear();
        session = nullptr;
    }

    bool NetworkScriptFacade::SendBytes(uint64_t connectionHandle, uint8_t channel, const std::vector<uint8_t> &payload,
                                        bool reliable)
    {
        if (session == nullptr || session->GetHost() == nullptr || channel < CHANNEL_USER_BASE) {
            return false;
        }
        const auto it = handleToConn.find(connectionHandle);
        if (it == handleToConn.end()) {
            return false;
        }
        const DeliveryMode mode = reliable ? DeliveryMode::ReliableOrdered : DeliveryMode::UnreliableSequenced;
        return session->GetHost()->Send(it->second, channel, payload, mode) == NetResult::Ok;
    }

    bool NetworkScriptFacade::RegisterScriptRpc(const std::string &rpcName, uint8_t allowedKind, bool requireOwner)
    {
        if (session == nullptr || session->GetRpcHost() == nullptr || rpcName.empty()) {
            return false;
        }
        if (allowedKind < static_cast<uint8_t>(RpcKind::Server) ||
            allowedKind >= static_cast<uint8_t>(RpcKind::Count)) {
            return false;
        }
        const uint32_t rpcId = NetworkRpcHost::RpcIdFor(rpcName);
        session->GetRpcHost()->RegisterHandler(
            rpcId, static_cast<RpcKind>(allowedKind), requireOwner,
            [this](const RpcContext &ctx, std::span<const uint8_t> body) {
                ScriptNetworkEvent ev;
                ev.kind             = static_cast<uint8_t>(ScriptNetworkEventKind::Rpc);
                ev.connectionHandle = FindHandle(ctx.senderConnection);
                ev.sessionId        = ctx.senderSession.value;
                ev.entityId         = ctx.entity;
                ev.rpcId            = ctx.rpcId;
                ev.payload.assign(body.begin(), body.end());
                PushEvent(std::move(ev));
            });
        registeredRpcIds.push_back(rpcId);
        return true;
    }

    bool NetworkScriptFacade::CallServerRpc(uint64_t entityId, const std::string &rpcName,
                                            const std::vector<uint8_t> &payload)
    {
        if (session == nullptr || session->GetRpcHost() == nullptr) {
            return false;
        }
        return session->GetRpcHost()->CallServerRpc(entityId, rpcName, payload) == NetResult::Ok;
    }

    bool NetworkScriptFacade::CallOwnerClientRpc(uint64_t entityId, const std::string &rpcName,
                                                 const std::vector<uint8_t> &payload)
    {
        if (session == nullptr || session->GetRpcHost() == nullptr) {
            return false;
        }
        return session->GetRpcHost()->CallOwnerClientRpc(entityId, NetworkRpcHost::RpcIdFor(rpcName), payload) ==
               NetResult::Ok;
    }

    uint32_t NetworkScriptFacade::CallMulticastRpc(uint64_t entityId, const std::string &rpcName,
                                                   const std::vector<uint8_t> &payload)
    {
        if (session == nullptr || session->GetRpcHost() == nullptr) {
            return 0u;
        }
        return session->GetRpcHost()->CallMulticastRpc(entityId, NetworkRpcHost::RpcIdFor(rpcName), payload);
    }

    std::vector<ScriptNetworkEvent> NetworkScriptFacade::PollEvents()
    {
        std::vector<ScriptNetworkEvent> out;
        out.reserve(events.size());
        while (!events.empty()) {
            out.push_back(std::move(events.front()));
            events.pop_front();
        }
        return out;
    }

    bool NetworkScriptFacade::IsServer() const
    {
        return session != nullptr && session->GetHost() != nullptr && session->GetHost()->IsServer();
    }

    bool NetworkScriptFacade::IsApplyingReplication() const
    {
        return sky::net::IsApplyingReplication();
    }

    uint64_t NetworkScriptFacade::GetLocalSessionId() const
    {
        return (session != nullptr && session->GetWorldHost() != nullptr)
                   ? session->GetWorldHost()->GetLocalSession().value
                   : 0u;
    }

    bool NetworkScriptFacade::HasAuthority(uint64_t entityId) const
    {
        if (session == nullptr || session->GetRpcHost() == nullptr) {
            return false;
        }
        Actor *actor = session->GetRpcHost()->FindActor(entityId);
        if (actor == nullptr) {
            return false;
        }
        const auto *identity = actor->GetComponent<NetIdentityComponent>();
        return identity != nullptr ? identity->HasAuthority() : IsServer();
    }

    bool NetworkScriptFacade::IsLocallyOwned(uint64_t entityId) const
    {
        if (session == nullptr || session->GetRpcHost() == nullptr) {
            return false;
        }
        Actor *actor = session->GetRpcHost()->FindActor(entityId);
        if (actor == nullptr) {
            return false;
        }
        const auto *identity = actor->GetComponent<NetIdentityComponent>();
        return identity != nullptr && identity->IsLocallyOwned(SessionId{GetLocalSessionId()});
    }

    uint64_t NetworkScriptFacade::FindHandle(ConnectionId id) const
    {
        const auto it = connToHandle.find(id);
        return it == connToHandle.end() ? 0u : it->second;
    }

    uint64_t NetworkScriptFacade::AllocateHandle(ConnectionId id)
    {
        const auto existing = connToHandle.find(id);
        if (existing != connToHandle.end()) {
            return existing->second;
        }
        const uint64_t handle = nextHandle++;
        connToHandle[id]      = handle;
        handleToConn[handle]  = id;
        return handle;
    }

    void NetworkScriptFacade::PushEvent(ScriptNetworkEvent &&ev)
    {
        if (events.size() >= maxBufferedEvents) {
            events.pop_front();
        }
        events.push_back(std::move(ev));
    }

} // namespace sky::net
