#include <core/archive/MemoryStreamArchive.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldStreaming.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace sky {
    namespace {
        bool CloneActorDefinition(const Actor &source, std::unique_ptr<Actor> &out, std::string &error)
        {
            auto actor = std::make_unique<Actor>(source.GetUuid());
            actor->SetName(source.GetName());
            for (const auto &[typeId, srcComp] : source.GetComponents()) {
                auto dstComp = ComponentFactory::Get()->Create(typeId);
                if (!dstComp) {
                    error = "Unknown component type: " + typeId.ToString();
                    return false;
                }
                const auto *srcType = srcComp->GetPersistentDataType();
                const auto *dstType = dstComp->GetPersistentDataType();
                if (srcType && srcType == dstType && srcComp->GetPersistentData() && dstComp->GetPersistentData()) {
                    if (!CopyPersistentDataValue(srcType, srcComp->GetPersistentData(), dstComp->GetPersistentData())) {
                        error = "Failed to copy component persistent data: " + typeId.ToString();
                        return false;
                    }
                } else {
                    OMemoryArchive memory;
                    {
                        JsonOutputArchive output(memory);
                        srcComp->SaveJson(output);
                    }
                    IMemoryArchive   stream(memory.Data(), memory.Size());
                    JsonInputArchive input(stream);
                    dstComp->LoadJson(input);
                    if (!input.GetError().empty()) {
                        error = input.GetError();
                        return false;
                    }
                }
                auto *attached = dstComp.get();
                if (!actor->AttachComponent(dstComp)) {
                    error = "Failed to attach cloned component: " + typeId.ToString();
                    return false;
                }
                attached->OnSerialized();
            }
            out = std::move(actor);
            return true;
        }
        bool ValidCellDesc(const WorldCellDesc &desc)
        {
            if (desc.initialTarget >= WorldCellTarget::END) {
                return false;
            }
            if (!std::isfinite(desc.loadRadius) || !std::isfinite(desc.unloadRadius) || desc.loadRadius < 0.f || desc.unloadRadius < 0.f) {
                return false;
            }
            if (desc.unloadRadius > 0.f && desc.loadRadius > 0.f && desc.unloadRadius < desc.loadRadius) {
                return false;
            }
            if (desc.hasBounds) {
                const auto &b = desc.bounds;
                if (!std::isfinite(b.min.x) || !std::isfinite(b.min.y) || !std::isfinite(b.min.z) || !std::isfinite(b.max.x) ||
                    !std::isfinite(b.max.y) || !std::isfinite(b.max.z) || b.min.x > b.max.x || b.min.y > b.max.y || b.min.z > b.max.z) {
                    return false;
                }
            }
            return true;
        }

        float DistanceToBounds(const Vector3 &point, const AABB &bounds, bool horizontalOnly)
        {
            const float dx = point.x < bounds.min.x ? (bounds.min.x - point.x) : (point.x > bounds.max.x ? (point.x - bounds.max.x) : 0.f);
            const float dy =
                horizontalOnly ? 0.f : (point.y < bounds.min.y ? (bounds.min.y - point.y) : (point.y > bounds.max.y ? (point.y - bounds.max.y) : 0.f));
            const float dz = point.z < bounds.min.z ? (bounds.min.z - point.z) : (point.z > bounds.max.z ? (point.z - bounds.max.z) : 0.f);
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    } // namespace
    WorldStreaming::~WorldStreaming()
    {
        for (auto &[id, cell] : cells)
            Cancel(cell);
    }

    void WorldStreaming::Cancel(Cell &cell)
    {
        for (const auto &actor : cell.preparing)
            for (const auto &[type, component] : actor->GetComponents())
                component->CancelPreparation();
        cell.preparing.clear();
    }

    bool WorldStreaming::AddCell(const Uuid &id, std::vector<std::unique_ptr<Actor>> &definitions, std::string &error, WorldCellTarget initialTarget)
    {
        WorldCellDesc desc;
        desc.initialTarget = initialTarget;
        return AddCell(id, definitions, error, desc);
    }

    bool WorldStreaming::AddCell(const Uuid &id, std::vector<std::unique_ptr<Actor>> &definitions, std::string &error, const WorldCellDesc &desc)
    {
        if (!ValidCellDesc(desc) || !id || cells.contains(id) || desc.hlodCell == id) {
            error = "Cell requires valid metadata, initial target and unique UUID";
            return false;
        }
        std::set<Uuid> ids;
        for (const auto &actor : definitions) {
            if (!actor || actor->GetWorld() || !actor->GetUuid() || world.GetActorByUuid(actor->GetUuid()) || actorIds.contains(actor->GetUuid()) ||
                !ids.insert(actor->GetUuid()).second) {
                error = "Cell actor identities must be unique across the entire world manifest";
                return false;
            }
        }
        // Cross-cell transform parents need an explicit residency group; do not resolve them opportunistically.
        for (const auto &actor : definitions) {
            if (auto *transform = actor->GetComponent<TransformComponent>();
                transform && transform->GetData().parent && !ids.contains(transform->GetData().parent)) {
                error = "A cell must include all transform ancestors";
                return false;
            }
        }
        for (const auto &actor : definitions) {
            auto          *current = actor.get();
            std::set<Uuid> ancestors;
            while (current) {
                if (!ancestors.insert(current->GetUuid()).second) {
                    error = "Cell transform hierarchy contains a cycle";
                    return false;
                }
                const auto *transform = current->GetComponent<TransformComponent>();
                const auto  parent    = transform ? transform->GetData().parent : Uuid{};
                const auto  found =
                    std::find_if(definitions.begin(), definitions.end(), [&](const auto &entry) { return entry->GetUuid() == parent; });
                current = found == definitions.end() ? nullptr : found->get();
            }
        }
        actorIds.insert(ids.begin(), ids.end());
        auto &cell       = cells[id];
        cell.definitions = std::move(definitions);
        cell.desc        = desc;
        cell.target      = desc.initialTarget;
        return true;
    }

    bool WorldStreaming::AddLazyCell(const Uuid                          &id,
                                     const WorldCellDesc                 &desc,
                                     std::vector<Uuid>                    declaredActorIds,
                                     CellDefinitionLoader                 loader,
                                     std::string                         &error,
                                     std::vector<ComponentAssetReference> declaredAssetRefs)
    {
        if (!ValidCellDesc(desc) || !id || cells.contains(id) || desc.hlodCell == id || !loader) {
            error = "Lazy cell requires valid metadata, unique UUID, and loader";
            return false;
        }
        std::set<Uuid> ids;
        for (const auto &actorId : declaredActorIds) {
            if (!actorId || world.GetActorByUuid(actorId) || actorIds.contains(actorId) || !ids.insert(actorId).second) {
                error = "Cell actor identities must be unique across the entire world manifest";
                return false;
            }
        }
        actorIds.insert(ids.begin(), ids.end());
        auto &cell             = cells[id];
        cell.desc              = desc;
        cell.target            = desc.initialTarget;
        cell.loader            = std::move(loader);
        cell.declaredActorIds  = std::move(declaredActorIds);
        cell.declaredAssetRefs = std::move(declaredAssetRefs);
        return true;
    }

    bool WorldStreaming::IsCellMaterialized(const Uuid &id) const
    {
        const auto found = cells.find(id);
        return found != cells.end() && !found->second.definitions.empty();
    }

    bool WorldStreaming::ValidateDefinitions(const std::vector<std::unique_ptr<Actor>> &definitions,
                                             const std::set<Uuid>                      *expectedIds,
                                             std::string                               &error) const
    {
        std::set<Uuid> ids;
        for (const auto &actor : definitions) {
            if (!actor || actor->GetWorld() || !actor->GetUuid() || !ids.insert(actor->GetUuid()).second) {
                error = "Lazy cell loaded duplicate or invalid actor identity";
                return false;
            }
            if (expectedIds && !expectedIds->contains(actor->GetUuid())) {
                error = "Lazy cell loaded undeclared actor identity";
                return false;
            }
        }
        for (const auto &actor : definitions) {
            if (auto *transform = actor->GetComponent<TransformComponent>();
                transform && transform->GetData().parent && !ids.contains(transform->GetData().parent)) {
                error = "A cell must include all transform ancestors";
                return false;
            }
        }
        for (const auto &actor : definitions) {
            auto          *current = actor.get();
            std::set<Uuid> ancestors;
            while (current) {
                if (!ancestors.insert(current->GetUuid()).second) {
                    error = "Cell transform hierarchy contains a cycle";
                    return false;
                }
                const auto *transform = current->GetComponent<TransformComponent>();
                const auto  parent    = transform ? transform->GetData().parent : Uuid{};
                const auto  found =
                    std::find_if(definitions.begin(), definitions.end(), [&](const auto &entry) { return entry->GetUuid() == parent; });
                current = found == definitions.end() ? nullptr : found->get();
            }
        }
        return true;
    }

    bool WorldStreaming::EnsureCellDefinitions(Cell &cell)
    {
        if (!cell.definitions.empty() || !cell.loader) {
            return true;
        }
        std::vector<std::unique_ptr<Actor>> loaded;
        if (!cell.loader(loaded, cell.error)) {
            return false;
        }
        if (!cell.promotedActorIds.empty()) {
            std::erase_if(loaded, [&](const std::unique_ptr<Actor> &entry) {
                return entry && cell.promotedActorIds.contains(entry->GetUuid());
            });
        }
        std::set<Uuid> expected;
        for (const auto &aid : cell.declaredActorIds) {
            if (!cell.promotedActorIds.contains(aid)) {
                expected.insert(aid);
            }
        }
        if (!ValidateDefinitions(loaded, &expected, cell.error)) {
            return false;
        }
        cell.definitions = std::move(loaded);
        return true;
    }

    void WorldStreaming::UpdateSpatial(const Vector3 &focusPosition, const WorldStreamingPolicy &policy)
    {
        if (!std::isfinite(focusPosition.x) || !std::isfinite(focusPosition.y) || !std::isfinite(focusPosition.z)) {
            return;
        }
        const float defaultLoad   = std::max(0.f, policy.loadRadius);
        const float defaultUnload = std::max(defaultLoad, policy.unloadRadius);
        const float defaultReady  = std::clamp(policy.readyRadius, defaultLoad, defaultUnload);

        // Build HLOD hierarchy and bottom-up levels (L0 detail -> L1 HLOD -> L2 Skyline -> ...).
        std::map<Uuid, std::vector<Uuid>> hlodChildren;
        for (const auto &[id, cell] : cells) {
            if (cell.desc.hlodCell && cells.contains(cell.desc.hlodCell)) {
                hlodChildren[cell.desc.hlodCell].push_back(id);
            }
        }

        std::map<Uuid, uint32_t> cellLevels;
        uint32_t                 maxLevel = 0;
        const auto               computeLevel = [&](auto &self, const Uuid &id, std::set<Uuid> &visiting) -> uint32_t {
            if (const auto found = cellLevels.find(id); found != cellLevels.end()) {
                return found->second;
            }
            const auto childrenIt = hlodChildren.find(id);
            if (childrenIt == hlodChildren.end() || childrenIt->second.empty() || !visiting.insert(id).second) {
                cellLevels[id] = 0;
                return 0;
            }
            uint32_t childMax = 0;
            for (const auto &childId : childrenIt->second) {
                childMax = std::max(childMax, self(self, childId, visiting));
            }
            visiting.erase(id);
            const uint32_t level = childMax + 1u;
            cellLevels[id]       = level;
            maxLevel             = std::max(maxLevel, level);
            return level;
        };
        for (const auto &[id, _] : cells) {
            std::set<Uuid> visiting;
            computeLevel(computeLevel, id, visiting);
        }

        std::vector<std::vector<Uuid>> byLevel(static_cast<size_t>(maxLevel) + 1u);
        for (const auto &[id, level] : cellLevels) {
            byLevel[level].push_back(id);
        }

        // Bottom-up evaluation: a cell is "covered" if it is Active or all of its children are covered.
        std::set<Uuid>       hlodNeeded;
        std::map<Uuid, bool> isCovered;

        // Level 0: leaf bounded detail cells with load/ready/unload hysteresis.
        for (const auto &id : byLevel[0]) {
            auto &cell = cells.at(id);
            if (!cell.desc.hasBounds) {
                isCovered[id] = (cell.state == WorldCellState::Active);
                continue;
            }
            const float loadR   = cell.desc.loadRadius > 0.f ? cell.desc.loadRadius : defaultLoad;
            const float unloadR = cell.desc.unloadRadius > 0.f ? std::max(loadR, cell.desc.unloadRadius) : std::max(loadR, defaultUnload);
            const float readyR  = std::clamp(defaultReady, loadR, unloadR);
            const float dist    = DistanceToBounds(focusPosition, cell.desc.bounds, policy.horizontalOnly);

            WorldCellTarget desired = cell.target;
            if (dist <= loadR) {
                desired = WorldCellTarget::Active;
            } else if (dist >= unloadR) {
                desired = WorldCellTarget::Unloaded;
            } else if (dist <= readyR) {
                if (cell.state == WorldCellState::Unloaded || cell.state == WorldCellState::Preparing) {
                    desired = WorldCellTarget::Ready;
                }
            }

            // If unloading an active detail cell that has an HLOD parent, ensure the HLOD proxy is active first.
            if (desired == WorldCellTarget::Unloaded && cell.desc.hlodCell && cells.contains(cell.desc.hlodCell)) {
                const auto &parentCell  = cells.at(cell.desc.hlodCell);
                bool        parentInRng = true;
                if (parentCell.desc.hasBounds && parentCell.desc.unloadRadius > 0.f) {
                    const float pDist = DistanceToBounds(focusPosition, parentCell.desc.bounds, policy.horizontalOnly);
                    parentInRng       = pDist < parentCell.desc.unloadRadius;
                }
                if (parentInRng) {
                    hlodNeeded.insert(cell.desc.hlodCell);
                    if (cell.state == WorldCellState::Active && parentCell.state != WorldCellState::Active) {
                        desired = WorldCellTarget::Active;
                    }
                }
            }
            if (cell.target != desired) {
                Request(id, desired);
            }
            isCovered[id] = (cell.state == WorldCellState::Active);
        }

        // Levels 1..maxLevel: hierarchical HLOD tiers (L1, L2, ...) with chained zero-hole handoff.
        for (uint32_t level = 1; level <= maxLevel; ++level) {
            for (const auto &hlodId : byLevel[level]) {
                const auto &hlodCell = cells.at(hlodId);
                const auto &children = hlodChildren.at(hlodId);
                bool        allChildrenCovered = !children.empty();
                for (const auto &childId : children) {
                    if (!isCovered[childId]) {
                        allChildrenCovered = false;
                        break;
                    }
                }

                WorldCellTarget desired = WorldCellTarget::Active;
                if (allChildrenCovered && !hlodNeeded.contains(hlodId)) {
                    desired = WorldCellTarget::Unloaded;
                } else if (hlodCell.desc.hasBounds && hlodCell.desc.unloadRadius > 0.f && !hlodNeeded.contains(hlodId)) {
                    const float dist = DistanceToBounds(focusPosition, hlodCell.desc.bounds, policy.horizontalOnly);
                    if (dist >= hlodCell.desc.unloadRadius) {
                        desired = WorldCellTarget::Unloaded;
                        // Chained handoff: activate grandparent HLOD (e.g. L2 Skyline) before retiring this L1 HLOD.
                        if (hlodCell.desc.hlodCell && cells.contains(hlodCell.desc.hlodCell)) {
                            const auto &grandCell  = cells.at(hlodCell.desc.hlodCell);
                            bool        grandInRng = true;
                            if (grandCell.desc.hasBounds && grandCell.desc.unloadRadius > 0.f) {
                                const float gDist = DistanceToBounds(focusPosition, grandCell.desc.bounds, policy.horizontalOnly);
                                grandInRng        = gDist < grandCell.desc.unloadRadius;
                            }
                            if (grandInRng) {
                                hlodNeeded.insert(hlodCell.desc.hlodCell);
                                if (hlodCell.state == WorldCellState::Active && grandCell.state != WorldCellState::Active) {
                                    desired = WorldCellTarget::Active;
                                }
                            }
                        }
                    }
                }
                if (hlodCell.target != desired) {
                    Request(hlodId, desired);
                }
                isCovered[hlodId] = (hlodCell.state == WorldCellState::Active) || allChildrenCovered;
            }
        }
    }

    bool WorldStreaming::Request(const Uuid &id, WorldCellTarget target)
    {
        auto found = cells.find(id);
        if (found == cells.end() || target >= WorldCellTarget::END)
            return false;
        auto &cell  = found->second;
        cell.target = target;
        if (cell.state == WorldCellState::Failed) {
            Cancel(cell);
            cell.state = WorldCellState::Unloaded;
            cell.error.clear();
        }
        return true;
    }

    WorldCellState WorldStreaming::GetState(const Uuid &id) const
    {
        const auto found = cells.find(id);
        return found == cells.end() ? WorldCellState::Unloaded : found->second.state;
    }
    std::string WorldStreaming::GetError(const Uuid &id) const
    {
        const auto found = cells.find(id);
        return found == cells.end() ? "Unknown cell" : found->second.error;
    }
    bool WorldStreaming::HasCell(const Uuid &id) const
    {
        return cells.contains(id);
    }
    WorldCellDesc WorldStreaming::GetCellDesc(const Uuid &id) const
    {
        const auto found = cells.find(id);
        return found == cells.end() ? WorldCellDesc{} : found->second.desc;
    }
    size_t WorldStreaming::GetCellCount() const
    {
        return cells.size();
    }
    WorldStreamingStats WorldStreaming::GetStats() const
    {
        WorldStreamingStats stats;
        stats.totalCells = cells.size();
        for (const auto &[id, cell] : cells) {
            (void)id;
            if (!cell.definitions.empty()) {
                ++stats.materializedCells;
            }
            switch (cell.state) {
            case WorldCellState::Unloaded: ++stats.unloadedCells; break;
            case WorldCellState::Preparing: ++stats.preparingCells; break;
            case WorldCellState::Ready: ++stats.readyCells; break;
            case WorldCellState::Active: ++stats.activeCells; break;
            case WorldCellState::Retiring: ++stats.retiringCells; break;
            case WorldCellState::Failed:
                ++stats.failedCells;
                if (stats.firstError.empty() && !cell.error.empty()) {
                    stats.firstError = cell.error;
                }
                break;
            }
        }
        return stats;
    }
    bool WorldStreaming::OwnsActor(const Uuid &id) const
    {
        return actorIds.contains(id);
    }

    bool WorldStreaming::Prepare(Cell &cell)
    {
        if (!EnsureCellDefinitions(cell)) {
            return false;
        }
        if (cell.state == WorldCellState::Unloaded || cell.preparing.size() < cell.definitions.size()) {
            cell.state     = WorldCellState::Preparing;
            const auto end = std::min(cell.definitions.size(), cell.preparing.size() + 8);
            for (size_t index = cell.preparing.size(); index < end; ++index) {
                std::unique_ptr<Actor> actor;
                if (!CloneActorDefinition(*cell.definitions[index], actor, cell.error))
                    return false;
                cell.preparing.push_back(std::move(actor));
            }
            if (cell.preparing.size() < cell.definitions.size())
                return true;
            for (const auto &actor : cell.preparing) {
                auto *transform = actor->GetComponent<TransformComponent>();
                if (!transform || !transform->GetData().parent)
                    continue;
                auto parent = std::find_if(cell.preparing.begin(), cell.preparing.end(),
                                           [&](const auto &entry) { return entry->GetUuid() == transform->GetData().parent; });
                if (parent == cell.preparing.end() || !(*parent)->GetComponent<TransformComponent>()) {
                    cell.error = "Cell transform parent is unavailable";
                    return false;
                }
                transform->SetParentPreserveLocal((*parent)->GetComponent<TransformComponent>());
            }
            cell.state = WorldCellState::Preparing;
        }
        for (const auto &actor : cell.preparing) {
            for (const auto &[type, component] : actor->GetComponents()) {
                const auto state = component->PrepareForWorld(world, cell.error);
                if (state == ComponentPreparation::Failed)
                    return false;
                if (state == ComponentPreparation::Preparing)
                    return true;
            }
        }
        cell.state = WorldCellState::Ready;
        return true;
    }

    bool WorldStreaming::Retire(Cell &cell)
    {
        std::vector<Actor *> retiring, promoted;
        for (const auto id : cell.active) {
            auto *actor = world.GetActorByUuid(id);
            if (!actor)
                continue;
            const bool persistent = std::any_of(actor->GetComponents().begin(), actor->GetComponents().end(),
                                                [](const auto &entry) { return entry.second->KeepWorldResidency(); });
            (persistent ? promoted : retiring).push_back(actor);
        }
        // Promote a whole transform tree so source-cell retirement cannot orphan persistent actors.
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto it = retiring.begin(); it != retiring.end();) {
                auto      *transform = (*it)->GetComponent<TransformComponent>();
                const bool related   = transform && std::any_of(promoted.begin(), promoted.end(), [&](auto *actor) {
                                         auto *other = actor->template GetComponent<TransformComponent>();
                                         return other && (other->GetParent() == transform || transform->GetParent() == other);
                                     });
                if (related) {
                    promoted.push_back(*it);
                    it      = retiring.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        }
        if (!world.CanDetachGroup(retiring)) {
            cell.error = "Cell retirement is pinned by a constraint or physics support dependency";
            return false;
        }
        for (auto *actor : promoted) {
            actorIds.erase(actor->GetUuid());
            cell.promotedActorIds.insert(actor->GetUuid());
            std::erase_if(cell.definitions, [actor](const auto &entry) { return entry->GetUuid() == actor->GetUuid(); });
        }
        if (!world.DetachGroup(retiring))
            return false;
        cell.active.clear();
        cell.error.clear();
        cell.state = WorldCellState::Unloaded;
        // Release materialized actor templates for lazy cells once unloaded to reclaim heap memory.
        if (cell.loader) {
            cell.definitions.clear();
        }
        return true;
    }

    void WorldStreaming::Tick()
    {
        // Poll async in-flight cells first so waiting component preparations never starve other cells.
        for (auto &[id, cell] : cells) {
            (void)id;
            if (cell.target == WorldCellTarget::Unloaded || cell.state != WorldCellState::Preparing ||
                cell.preparing.size() < cell.definitions.size()) {
                continue;
            }
            if (!Prepare(cell)) {
                Cancel(cell);
                if (cell.loader) {
                    cell.definitions.clear();
                }
                cell.state = WorldCellState::Failed;
            }
        }

        uint32_t preparing = 0, commits = 0;
        for (auto &[id, cell] : cells) {
            if (cell.target == WorldCellTarget::Unloaded) {
                if (cell.state == WorldCellState::Active || cell.state == WorldCellState::Retiring) {
                    cell.state = WorldCellState::Retiring;
                    if (commits < 2 && Retire(cell))
                        ++commits;
                } else {
                    Cancel(cell);
                    if (cell.loader) {
                        cell.definitions.clear();
                    }
                    cell.state = WorldCellState::Unloaded;
                }
                continue;
            }
            if (cell.target == WorldCellTarget::Ready && (cell.state == WorldCellState::Active || cell.state == WorldCellState::Retiring)) {
                cell.state = WorldCellState::Retiring;
                if (commits < 2 && Retire(cell))
                    ++commits;
                continue;
            }
            if (cell.state == WorldCellState::Retiring) {
                cell.state = WorldCellState::Active;
                cell.error.clear();
            }
            if (cell.state == WorldCellState::Active || cell.state == WorldCellState::Failed)
                continue;
            const bool asyncWaiting = cell.state == WorldCellState::Preparing && cell.preparing.size() == cell.definitions.size();
            if (cell.state != WorldCellState::Ready && !asyncWaiting && preparing++ < 4 && !Prepare(cell)) {
                Cancel(cell);
                if (cell.loader) {
                    cell.definitions.clear();
                }
                cell.state = WorldCellState::Failed;
            }
            if (cell.state == WorldCellState::Ready && cell.target == WorldCellTarget::Active && commits < 2) {
                std::vector<Uuid> ids;
                for (const auto &actor : cell.preparing)
                    ids.push_back(actor->GetUuid());
                if (world.TryAttachGroup(cell.preparing)) {
                    cell.active = std::move(ids);
                    cell.state  = WorldCellState::Active;
                } else {
                    cell.error = world.GetLastError();
                    Cancel(cell);
                    if (cell.loader) {
                        cell.definitions.clear();
                    }
                    cell.state = WorldCellState::Failed;
                }
                ++commits;
            }
        }
    }

    void WorldStreaming::CollectAssetReferences(std::vector<ComponentAssetReference> &out) const
    {
        for (const auto &[id, cell] : cells) {
            if (cell.definitions.empty() && !cell.declaredAssetRefs.empty()) {
                out.insert(out.end(), cell.declaredAssetRefs.begin(), cell.declaredAssetRefs.end());
                continue;
            }
            for (const auto &actor : cell.definitions) {
                for (const auto &[type, component] : actor->GetComponents()) {
                    component->CollectAssetReferences(out);
                }
            }
        }
    }

    void WorldStreaming::VisitCells(const CellVisitor &visitor) const
    {
        VisitCellsWithDesc([&](const Uuid &id, const WorldCellDesc &desc, std::span<Actor *const> actors) {
            visitor(id, desc.initialTarget, actors);
        });
    }

    void WorldStreaming::VisitCellsWithDesc(const CellDescVisitor &visitor) const
    {
        for (const auto &[id, cell] : cells) {
            std::vector<std::unique_ptr<Actor>> tempOwned;
            const auto                         *source = &cell.definitions;
            if (cell.definitions.empty() && cell.loader) {
                std::string ignoreError;
                if (cell.loader(tempOwned, ignoreError)) {
                    if (!cell.promotedActorIds.empty()) {
                        std::erase_if(tempOwned, [&](const std::unique_ptr<Actor> &entry) {
                            return entry && cell.promotedActorIds.contains(entry->GetUuid());
                        });
                    }
                    source = &tempOwned;
                }
            }
            std::vector<Actor *> definitions;
            definitions.reserve(source->size());
            for (const auto &actor : *source) {
                auto *active = world.GetActorByUuid(actor->GetUuid());
                definitions.push_back(active ? active : actor.get());
            }
            visitor(id, cell.desc, definitions);
        }
    }
} // namespace sky
