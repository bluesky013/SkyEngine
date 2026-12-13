#include <core/archive/MemoryStreamArchive.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldStreaming.h>

#include <algorithm>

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
        if (initialTarget >= WorldCellTarget::END || !id || cells.contains(id) || definitions.size() > 128 || cells.size() >= 4096) {
            error = "Cell requires a unique UUID, at most 128 actors and at most 4096 cells per manifest";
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
        cells[id].definitions = std::move(definitions);
        cells[id].target = cells[id].initialTarget = initialTarget;
        return true;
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
    bool WorldStreaming::OwnsActor(const Uuid &id) const
    {
        return actorIds.contains(id);
    }

    bool WorldStreaming::Prepare(Cell &cell)
    {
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
            std::erase_if(cell.definitions, [actor](const auto &entry) { return entry->GetUuid() == actor->GetUuid(); });
        }
        if (!world.DetachGroup(retiring))
            return false;
        cell.active.clear();
        cell.error.clear();
        cell.state = WorldCellState::Unloaded;
        return true;
    }

    void WorldStreaming::Tick()
    {
        uint32_t preparing = 0, commits = 0;
        for (auto &[id, cell] : cells) {
            if (cell.target == WorldCellTarget::Unloaded) {
                if (cell.state == WorldCellState::Active || cell.state == WorldCellState::Retiring) {
                    cell.state = WorldCellState::Retiring;
                    if (commits < 2 && Retire(cell))
                        ++commits;
                } else {
                    Cancel(cell);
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
            if (cell.state != WorldCellState::Ready && preparing++ < 4 && !Prepare(cell)) {
                Cancel(cell);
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
                    cell.state = WorldCellState::Failed;
                }
                ++commits;
            }
        }
    }

    void WorldStreaming::CollectAssetReferences(std::vector<ComponentAssetReference> &out) const
    {
        for (const auto &[id, cell] : cells)
            for (const auto &actor : cell.definitions)
                for (const auto &[type, component] : actor->GetComponents())
                    component->CollectAssetReferences(out);
    }

    void WorldStreaming::VisitCells(const CellVisitor &visitor) const
    {
        for (const auto &[id, cell] : cells) {
            std::vector<Actor *> definitions;
            definitions.reserve(cell.definitions.size());
            for (const auto &actor : cell.definitions) {
                auto *active = world.GetActorByUuid(actor->GetUuid());
                definitions.push_back(active ? active : actor.get());
            }
            visitor(id, cell.initialTarget, definitions);
        }
    }
} // namespace sky
