#pragma once

#include <core/math/Vector3.h>
#include <core/shapes/AABB.h>
#include <framework/world/Actor.h>
#include <functional>
#include <map>
#include <set>
#include <span>

namespace sky {
    enum class WorldCellState : uint8_t { Unloaded, Preparing, Ready, Active, Retiring, Failed };
    enum class WorldCellTarget : uint8_t { Unloaded, Ready, Active, END };

    struct WorldCellDesc {
        AABB            bounds{};
        bool            hasBounds     = false;
        float           loadRadius    = 0.f; // 0 uses policy default
        float           unloadRadius  = 0.f; // 0 uses policy default
        Uuid            hlodCell;            // optional parent HLOD proxy cell ID
        WorldCellTarget initialTarget = WorldCellTarget::Unloaded;
    };

    struct WorldStreamingPolicy {
        float loadRadius     = 512.f;
        float readyRadius    = 640.f;
        float unloadRadius   = 768.f;
        bool  horizontalOnly = true;
    };

    struct WorldStreamingStats {
        size_t      totalCells        = 0;
        size_t      unloadedCells     = 0;
        size_t      preparingCells    = 0;
        size_t      readyCells        = 0;
        size_t      activeCells       = 0;
        size_t      retiringCells     = 0;
        size_t      failedCells       = 0;
        size_t      materializedCells = 0;
        std::string firstError;
    };

    // Host-thread controller. Spatial policy chooses targets; Tick applies them before world simulation.
    class WorldStreaming {
    public:
        explicit WorldStreaming(World &world) : world(world)
        {
        }
        ~WorldStreaming();
        using CellDefinitionLoader = std::function<bool(std::vector<std::unique_ptr<Actor>> &outDefinitions, std::string &error)>;

        bool           AddCell(const Uuid                          &id,
                               std::vector<std::unique_ptr<Actor>> &definitions,
                               std::string                         &error,
                               WorldCellTarget                      initialTarget = WorldCellTarget::Unloaded);
        bool           AddCell(const Uuid                          &id,
                               std::vector<std::unique_ptr<Actor>> &definitions,
                               std::string                         &error,
                               const WorldCellDesc                 &desc);
        // Registers a lazy streaming cell whose actors are only instantiated when prepared and released on retirement.
        bool           AddLazyCell(const Uuid                          &id,
                                   const WorldCellDesc                 &desc,
                                   std::vector<Uuid>                    declaredActorIds,
                                   CellDefinitionLoader                 loader,
                                   std::string                         &error,
                                   std::vector<ComponentAssetReference> declaredAssetRefs = {});
        bool           IsCellMaterialized(const Uuid &id) const;
        bool           Request(const Uuid &id, WorldCellTarget target);
        void           UpdateSpatial(const Vector3 &focusPosition, const WorldStreamingPolicy &policy);
        WorldCellState GetState(const Uuid &id) const;
        std::string    GetError(const Uuid &id) const;
        bool           HasCell(const Uuid &id) const;
        WorldCellDesc  GetCellDesc(const Uuid &id) const;
        size_t              GetCellCount() const;
        WorldStreamingStats GetStats() const;
        bool                OwnsActor(const Uuid &id) const;
        void           Tick();
        using CellVisitor     = std::function<void(const Uuid &, WorldCellTarget, std::span<Actor *const>)>;
        using CellDescVisitor = std::function<void(const Uuid &, const WorldCellDesc &, std::span<Actor *const>)>;
        void VisitCells(const CellVisitor &visitor) const;
        void VisitCellsWithDesc(const CellDescVisitor &visitor) const;
        void CollectAssetReferences(std::vector<ComponentAssetReference> &out) const;

    private:
        struct Cell {
            WorldCellDesc                        desc;
            WorldCellState                       state  = WorldCellState::Unloaded;
            WorldCellTarget                      target = WorldCellTarget::Unloaded;
            std::vector<std::unique_ptr<Actor>>  definitions;
            std::vector<std::unique_ptr<Actor>>  preparing;
            std::vector<Uuid>                    active;
            CellDefinitionLoader                 loader;
            std::vector<Uuid>                    declaredActorIds;
            std::set<Uuid>                       promotedActorIds;
            std::vector<ComponentAssetReference> declaredAssetRefs;
            std::string                          error;
        };
        bool                 ValidateDefinitions(const std::vector<std::unique_ptr<Actor>> &definitions,
                                                 const std::set<Uuid>                      *expectedIds,
                                                 std::string                               &error) const;
        bool                 EnsureCellDefinitions(Cell &cell);
        bool                 Prepare(Cell &cell);
        bool                 Retire(Cell &cell);
        void                 Cancel(Cell &cell);
        World               &world;
        std::map<Uuid, Cell> cells;
        std::set<Uuid>       actorIds;
    };
} // namespace sky
