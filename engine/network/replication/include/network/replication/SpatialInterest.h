//
// Created on 2026/12/13.
//

#pragma once

#include <network/replication/ReplicationTypes.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sky::net {

    struct SpatialPosition {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    struct ViewerInterest {
        SpatialPosition position{};
        float           enterRadius = 100.0f;
        float           exitRadius  = 115.0f;
    };

    // Framework-free spatial interest index with enter/exit boundary hysteresis and always-relevant overrides.
    class ISpatialInterestIndex {
    public:
        virtual ~ISpatialInterestIndex() = default;

        virtual void Upsert(ReplicatedEntityId entity, const SpatialPosition &pos) = 0;
        virtual void Remove(ReplicatedEntityId entity) = 0;
        virtual void SetAlwaysRelevant(ReplicatedEntityId entity, bool alwaysRelevant) = 0;
        virtual bool IsAlwaysRelevant(ReplicatedEntityId entity) const = 0;

        // Populates outVisible with entities relevant to viewer, preserving entities in previouslyVisible
        // until they move past exitRadius.
        virtual void Query(const ViewerInterest &viewer,
                           const std::unordered_set<ReplicatedEntityId> &previouslyVisible,
                           std::unordered_set<ReplicatedEntityId> &outVisible) const = 0;
    };

    class UniformGridInterestIndex final : public ISpatialInterestIndex {
    public:
        explicit UniformGridInterestIndex(float cellSize = 32.0f) : cellSize(cellSize > 0.0f ? cellSize : 32.0f) {}

        void Upsert(ReplicatedEntityId entity, const SpatialPosition &pos) override
        {
            if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
                return;
            }
            const CellCoord nextCell = CellOf(pos);
            const auto it = entities.find(entity);
            if (it != entities.end()) {
                if (it->second.cell != nextCell) {
                    RemoveFromCell(it->second.cell, entity);
                    cells[nextCell].push_back(entity);
                    it->second.cell = nextCell;
                }
                it->second.pos = pos;
                return;
            }
            entities.emplace(entity, EntityEntry{pos, nextCell});
            cells[nextCell].push_back(entity);
        }

        void Remove(ReplicatedEntityId entity) override
        {
            const auto it = entities.find(entity);
            if (it != entities.end()) {
                RemoveFromCell(it->second.cell, entity);
                entities.erase(it);
            }
            alwaysRelevant.erase(entity);
        }

        void SetAlwaysRelevant(ReplicatedEntityId entity, bool value) override
        {
            if (value) {
                alwaysRelevant.insert(entity);
            } else {
                alwaysRelevant.erase(entity);
            }
        }

        bool IsAlwaysRelevant(ReplicatedEntityId entity) const override
        {
            return alwaysRelevant.find(entity) != alwaysRelevant.end();
        }

        void Query(const ViewerInterest &viewer,
                   const std::unordered_set<ReplicatedEntityId> &previouslyVisible,
                   std::unordered_set<ReplicatedEntityId> &outVisible) const override
        {
            outVisible.clear();
            for (const ReplicatedEntityId entity : alwaysRelevant) {
                outVisible.insert(entity);
            }

            if (!std::isfinite(viewer.position.x) || !std::isfinite(viewer.position.y) ||
                !std::isfinite(viewer.position.z)) {
                return;
            }
            const float enterR = (std::isfinite(viewer.enterRadius) && viewer.enterRadius > 0.0f) ? viewer.enterRadius : 0.0f;
            const float exitR  = (std::isfinite(viewer.exitRadius) && viewer.exitRadius >= enterR) ? viewer.exitRadius : enterR;
            const float enterSq = enterR * enterR;
            const float exitSq  = exitR * exitR;

            const auto testEntity = [&](ReplicatedEntityId entity, const SpatialPosition &pos) {
                const float dx = pos.x - viewer.position.x;
                const float dy = pos.y - viewer.position.y;
                const float dz = pos.z - viewer.position.z;
                const float distSq = dx * dx + dy * dy + dz * dz;
                const bool wasVisible = previouslyVisible.find(entity) != previouslyVisible.end();
                const float limitSq = wasVisible ? exitSq : enterSq;
                if (distSq <= limitSq) {
                    outVisible.insert(entity);
                }
            };

            // Avoid huge empty-cell sweeps when exitRadius spans many grid cells.
            constexpr float MAX_CELL_SPAN = 32.0f;
            if ((exitR / cellSize) > MAX_CELL_SPAN) {
                for (const auto &[entity, entry] : entities) {
                    testEntity(entity, entry.pos);
                }
                return;
            }

            const CellCoord minCell = CellOf({viewer.position.x - exitR, viewer.position.y - exitR,
                                              viewer.position.z - exitR});
            const CellCoord maxCell = CellOf({viewer.position.x + exitR, viewer.position.y + exitR,
                                              viewer.position.z + exitR});

            for (int32_t cx = minCell.x; cx <= maxCell.x; ++cx) {
                for (int32_t cy = minCell.y; cy <= maxCell.y; ++cy) {
                    for (int32_t cz = minCell.z; cz <= maxCell.z; ++cz) {
                        const auto cellIt = cells.find(CellCoord{cx, cy, cz});
                        if (cellIt == cells.end()) {
                            continue;
                        }
                        for (const ReplicatedEntityId entity : cellIt->second) {
                            const auto entIt = entities.find(entity);
                            if (entIt == entities.end()) {
                                continue;
                            }
                            testEntity(entity, entIt->second.pos);
                        }
                    }
                }
            }
        }

        size_t EntityCount() const { return entities.size(); }

    private:
        struct CellCoord {
            int32_t x = 0;
            int32_t y = 0;
            int32_t z = 0;

            bool operator==(const CellCoord &rhs) const
            {
                return x == rhs.x && y == rhs.y && z == rhs.z;
            }
        };

        struct CellCoordHash {
            size_t operator()(const CellCoord &c) const noexcept
            {
                const uint64_t h1 = static_cast<uint64_t>(static_cast<uint32_t>(c.x)) * 73856093ull;
                const uint64_t h2 = static_cast<uint64_t>(static_cast<uint32_t>(c.y)) * 19349663ull;
                const uint64_t h3 = static_cast<uint64_t>(static_cast<uint32_t>(c.z)) * 83492791ull;
                return static_cast<size_t>(h1 ^ h2 ^ h3);
            }
        };

        struct EntityEntry {
            SpatialPosition pos;
            CellCoord       cell;
        };

        CellCoord CellOf(const SpatialPosition &pos) const
        {
            constexpr double MAX_COORD = 1e9;
            const double cx = std::clamp(std::floor(static_cast<double>(pos.x) / static_cast<double>(cellSize)),
                                         -MAX_COORD, MAX_COORD);
            const double cy = std::clamp(std::floor(static_cast<double>(pos.y) / static_cast<double>(cellSize)),
                                         -MAX_COORD, MAX_COORD);
            const double cz = std::clamp(std::floor(static_cast<double>(pos.z) / static_cast<double>(cellSize)),
                                         -MAX_COORD, MAX_COORD);
            return CellCoord{static_cast<int32_t>(cx), static_cast<int32_t>(cy), static_cast<int32_t>(cz)};
        }

        void RemoveFromCell(const CellCoord &cell, ReplicatedEntityId entity)
        {
            const auto it = cells.find(cell);
            if (it == cells.end()) {
                return;
            }
            auto &bucket = it->second;
            for (size_t i = 0; i < bucket.size(); ++i) {
                if (bucket[i] == entity) {
                    bucket[i] = bucket.back();
                    bucket.pop_back();
                    break;
                }
            }
            if (bucket.empty()) {
                cells.erase(it);
            }
        }

        float cellSize = 32.0f;
        std::unordered_map<ReplicatedEntityId, EntityEntry>                   entities;
        std::unordered_map<CellCoord, std::vector<ReplicatedEntityId>, CellCoordHash> cells;
        std::unordered_set<ReplicatedEntityId>                                alwaysRelevant;
    };

} // namespace sky::net
