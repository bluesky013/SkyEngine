//
// Created on 2026/12/15.
//

#pragma once

#include <core/environment/Singleton.h>
#include <core/util/Uuid.h>
#include <framework/serialization/Any.h>
#include <script/ScriptStatus.h>

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sky {
    class Actor;
    class ComponentBase;
    class World;
} // namespace sky

namespace sky::script {

    // Safe weak handle to a World Actor; validated against live World/Actor ownership on every access.
    struct ScriptEntityHandle {
        Uuid worldRuntimeId;
        Uuid actorUuid;

        bool IsEmpty() const
        {
            return !static_cast<bool>(worldRuntimeId) || !static_cast<bool>(actorUuid);
        }
    };

    // Safe weak handle to an Actor Component; never exposes raw dangling C++ pointers to scripts.
    struct ScriptComponentHandle {
        Uuid        worldRuntimeId;
        Uuid        actorUuid;
        std::string componentTypeName;

        bool IsEmpty() const
        {
            return !static_cast<bool>(worldRuntimeId) || !static_cast<bool>(actorUuid) || componentTypeName.empty();
        }
    };

    // Process-wide registry mapping active World runtime IDs to live World instances (cross-DLL via Environment).
    class ScriptWorldRegistry : public Singleton<ScriptWorldRegistry> {
        friend class Singleton<ScriptWorldRegistry>;

    public:
        void   RegisterWorld(World *world);
        void   UnregisterWorld(World *world);
        World *FindWorld(const Uuid &worldRuntimeId) const;

    private:
        ScriptWorldRegistry()           = default;
        ~ScriptWorldRegistry() override = default;

        mutable std::mutex             mutex;
        std::unordered_map<Uuid, World *> worlds;
    };

    // Backend-neutral, handle-validated World/Actor/Component operations shared by Channel A and Channel B.
    class ScriptWorldOps {
    public:
        static ScriptDiagnostic ResolveActor(const ScriptEntityHandle &handle, World *&outWorld, Actor *&outActor);
        static ScriptDiagnostic ResolveComponent(const ScriptComponentHandle &handle,
                                                 World                      *&outWorld,
                                                 Actor                      *&outActor,
                                                 ComponentBase              *&outComponent);

        static bool             IsValid(const ScriptEntityHandle &handle);
        static bool             IsValid(const ScriptComponentHandle &handle);
        static ScriptDiagnostic GetActorName(const ScriptEntityHandle &handle, std::string &outName);
        static ScriptDiagnostic HasComponent(const ScriptEntityHandle &handle,
                                             std::string_view          componentTypeName,
                                             bool                     &outHas);
        static ScriptDiagnostic FindActorByName(const Uuid         &worldRuntimeId,
                                                std::string_view    actorName,
                                                ScriptEntityHandle &outHandle);
        static ScriptDiagnostic FindActorByUuid(const Uuid         &worldRuntimeId,
                                                const Uuid         &actorUuid,
                                                ScriptEntityHandle &outHandle);

        // Supports nested dotted paths (e.g. "translation.x") across both component members and persistent data.
        static ScriptDiagnostic GetComponentProperty(const ScriptComponentHandle &handle,
                                                     std::string_view             fieldPath,
                                                     Any                         &outValue);
        static ScriptDiagnostic SetComponentProperty(const ScriptComponentHandle &handle,
                                                     std::string_view             fieldPath,
                                                     const Any                   &value);
    };

} // namespace sky::script
