#pragma once

#include <core/event/Event.h>

namespace sky {
    class World;

    class IGameWorld {
    public:
        virtual ~IGameWorld()           = default;
        virtual World *GetWorld() const = 0;
    };

    // Broadcast on the main/launcher thread only (MutexType = void).
    class IGameWorldEvent {
    public:
        using KeyType   = void;
        using MutexType = void;

        virtual ~IGameWorldEvent()                 = default;
        virtual void OnGameWorldChanged(World *world) = 0;
    };
    using GameWorldEvent = Event<IGameWorldEvent>;
} // namespace sky
