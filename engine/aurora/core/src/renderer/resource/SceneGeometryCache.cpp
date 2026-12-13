//
// Created on 2026/11/28.
//

#include "SceneGeometryCache.h"

#include "ResourceCatalog.h"
#include <aurora/renderer/RenderMeshGeometry.h>
#include <core/shapes/TriangleMesh.h>

namespace sky::aurora {
    SceneGeometryCache::Key SceneGeometryCache::ResourceKey(const RenderResourceKey &key)
    {
        return {key.product, key.usageVariant, key.deviceEpoch, key.revision};
    }

    SceneGeometryCache::Entry::~Entry()
    {
        if (budget) {
            std::lock_guard lock(budget->mutex);
            budget->bytes -= reserved;
        }
    }

    void SceneGeometryCache::Store(std::shared_ptr<const RenderResourcePayload> payload, uint64_t maxBytes)
    {
        if (!payload || (!payload->mesh && !payload->material))
            return;
        const auto key = ResourceKey(payload->resource);
        if (const auto found = entries.find(key); found != entries.end() && found->second->source)
            return;
        auto       entry = std::make_shared<Entry>();
        uint64_t   bytes = RenderResourceCpuBytes(*payload);
        const auto add   = [&](uint64_t value) { bytes = value > UINT64_MAX - bytes ? UINT64_MAX : bytes + value; };
        if (payload->mesh && !payload->mesh->lods.empty()) {
            const auto &lod = payload->mesh->lods.front();
            const auto  sections =
                lod.sections.empty() ? std::span<const CmdDrawIndexed>{&lod.command, 1} : std::span<const CmdDrawIndexed>{lod.sections};
            for (const auto &section : sections) {
                add(uint64_t(section.indexCount) * (sizeof(Vector3) + sizeof(uint32_t)));
                add(sizeof(TriangleMeshView));
            }
        }
        {
            std::lock_guard lock(budget->mutex);
            if (budget->bytes > maxBytes || bytes > maxBytes - budget->bytes) {
                entry->geometry = RendererError{RendererErrorCode::OUT_OF_MEMORY, "Retained scene geometry exceeds its CPU budget"};
            } else {
                budget->bytes += bytes;
                entry->reserved = bytes;
                entry->budget   = budget;
                entry->source   = std::move(payload);
            }
        }
        // Replace failed retention entries; frozen resolvers keep their original result and budget owners.
        entries.insert_or_assign(key, std::move(entry));
    }

    bool SceneGeometryCache::NeedsRetry(const RenderResourceKey &key) const
    {
        const auto found = entries.find(ResourceKey(key));
        return found != entries.end() && !found->second->source;
    }

    uint32_t SceneGeometryCache::DecodedMeshCount() const
    {
        uint32_t count = 0;
        for (const auto &[key, entry] : entries)
            count += entry->decodes.load();
        return count;
    }

    void SceneGeometryCache::Erase(const RenderResourceKey &key)
    {
        entries.erase(ResourceKey(key));
    }
    void SceneGeometryCache::Clear()
    {
        entries.clear();
    }

    std::shared_ptr<const ISceneGeometryResolver> SceneGeometryCache::Freeze(const FrozenResourceCatalog &catalog) const
    {
        auto snapshot = std::make_shared<SceneGeometryCache>();
        for (const auto &pin : catalog.pins) {
            const auto found = entries.find(ResourceKey(pin->cpu->resource));
            if (found != entries.end())
                snapshot->entries.emplace(*found);
        }
        return snapshot;
    }

    SceneGeometryResult SceneGeometryCache::Resolve(std::span<const PreparedDrawPacket> instances) const
    {
        std::vector<ResolvedSceneGeometry> result;
        result.reserve(instances.size());
        for (const auto &instance : instances) {
            const auto mesh     = entries.find(ResourceKey(instance.mesh.resource));
            const auto material = entries.find(ResourceKey(instance.material.resource));
            if (mesh == entries.end() || material == entries.end())
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene geometry requires exact frozen mesh and material versions"};
            std::shared_ptr<const TriangleMesh> geometry;
            {
                auto           &entry = *mesh->second;
                std::lock_guard lock(entry.mutex);
                if (!entry.geometry) {
                    entry.geometry = DecodeRenderMeshGeometry(*entry.source);
                    ++entry.decodes;
                }
                if (const auto *error = std::get_if<RendererError>(&*entry.geometry))
                    return *error;
                geometry = std::get<std::shared_ptr<const TriangleMesh>>(*entry.geometry);
            }
            const auto &source = material->second->source;
            if (!source) {
                if (material->second->geometry)
                    if (const auto *error = std::get_if<RendererError>(&*material->second->geometry))
                        return *error;
                return RendererError{RendererErrorCode::INTERNAL_ERROR, "Scene material source and retention error are missing"};
            }
            if (!source->material)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene geometry requires a material payload"};
            if (instance.lod != 0 || instance.subMesh >= geometry->views.size())
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene geometry requires a valid LOD zero section"};
            result.push_back({instance, geometry, std::shared_ptr<const RenderMaterialData>(source, &*source->material)});
        }
        return result;
    }
} // namespace sky::aurora
