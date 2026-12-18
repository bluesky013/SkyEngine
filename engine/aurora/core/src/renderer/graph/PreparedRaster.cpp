//
// Created on 2026/10/16.
//

#include "graph/PreparedRaster.h"

#include "graph/FrameGraphBuilder.h"
#include "resource/ResourceCatalog.h"
#include <algorithm>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/rhi/Device.h>
#include <cctype>
#include <tuple>
#include <unordered_map>

namespace sky::aurora {
    namespace {
        FrameError Invalid(const char *message)
        {
            return {FrameErrorCode::INVALID_ARGUMENT, message};
        }
    } // namespace

    std::variant<FrameError, std::vector<RasterVertexAttribute>> ResolveVertexInputs(std::span<const RasterVertexAttribute> attributes,
                                                                                     const ShaderReflection                &reflection)
    {
        if (attributes.size() > 16 || reflection.vertexInputs.size() > 16)
            return Invalid("Vertex input budget exceeded");
        std::vector<RasterVertexAttribute> result;
        result.reserve(reflection.vertexInputs.size());
        uint32_t locationMask = 0;
        for (const auto &input : reflection.vertexInputs) {
            const RasterVertexAttribute *matched = nullptr;
            for (const auto &attribute : attributes) {
                const bool sameName = attribute.semantic.size() == input.semantic.size() &&
                                      std::equal(attribute.semantic.begin(), attribute.semantic.end(), input.semantic.begin(),
                                                 [](unsigned char a, unsigned char b) { return std::toupper(a) == std::toupper(b); });
                if (sameName && attribute.semanticIndex == input.semanticIndex) {
                    if (matched)
                        return Invalid("Mesh has duplicate shader input semantics");
                    matched = &attribute;
                }
            }
            bool duplicateLocation = false;
            if (input.location < 32u) {
                const uint32_t bit = 1u << input.location;
                duplicateLocation  = (locationMask & bit) != 0u;
                locationMask |= bit;
            } else {
                duplicateLocation = std::any_of(result.begin(), result.end(), [&](const auto &item) { return item.location == input.location; });
            }
            if (!matched || duplicateLocation)
                return Invalid("Mesh is missing a shader input or shader locations overlap");
            const auto format     = static_cast<uint32_t>(matched->format);
            const auto scalar     = matched->format >= Format::F_R32 && matched->format <= Format::F_RGBA8   ? ShaderScalarType::FLOAT
                                    : matched->format >= Format::U_R8 && matched->format <= Format::U_RGBA32 ? ShaderScalarType::UINT
                                                                                                             : ShaderScalarType::UNKNOWN;
            const auto components = format ? (format - 1) % 4 + 1 : 0;
            if (scalar != input.scalarType || components != input.components)
                return Invalid("Mesh vertex format does not match the shader input type");
            result.push_back(*matched);
            result.back().location = input.location;
        }
        return result;
    }

    namespace {
        bool SameVariant(const ShaderVariant &a, const ShaderVariant &b)
        {
            if (a.entries.size() != b.entries.size())
                return false;
            for (size_t i = 0; i < a.entries.size(); ++i) {
                const auto &entry = a.entries[i];
                for (size_t j = 0; j < i; ++j)
                    if (a.entries[j].key == entry.key)
                        return false;
                const auto found = std::ranges::find_if(b.entries, [&](const auto &other) { return other.key == entry.key; });
                if (found == b.entries.end() || found->value != entry.value)
                    return false;
            }
            return true;
        }
        bool MatchesVariant(const PreparedMaterialLayout &candidate, bool skinned, const ShaderVariant &pipelineValues, uint16_t vertexMask)
        {
            return candidate.skinned == skinned && (candidate.pipelineAgnostic || !vertexMask || candidate.vertexMask == vertexMask) &&
                   (candidate.pipelineAgnostic || SameVariant(candidate.pipeline, pipelineValues));
        }
    } // namespace

    const PreparedMaterialLayout *FindMaterialVariant(std::span<const PreparedMaterialLayout> materials,
                                                      const RenderResourceKey                &resource,
                                                      bool                                    skinned,
                                                      const ShaderVariant                    &pipelineValues,
                                                      uint16_t                                vertexMask)
    {
        for (const auto &candidate : materials)
            if (candidate.resource == resource && MatchesVariant(candidate, skinned, pipelineValues, vertexMask))
                return &candidate;
        return nullptr;
    }

    bool PreparedRasterIndex::GeometryReady(const PreparedDrawPacket &draw) const
    {
        const auto ready = [&](const RenderResourceKey &key) {
            const auto found = pins.find(Key(key));
            return found != pins.end() && found->second->backing;
        };
        return ready(draw.mesh.resource) && ready(draw.material.resource) && meshes.contains(Key(draw.mesh.resource)) &&
               materials.contains(Key(draw.material.resource));
    }

    std::variant<FrameError, PreparedRasterIndex> BuildPreparedRasterIndex(const FrozenResourceCatalog                &catalog,
                                                                           std::span<const PreparedMeshLayout>         meshes,
                                                                           std::span<const PreparedMaterialTechniques> materials,
                                                                           std::span<const PreparedGraphBuffer>        inGraph)
    {
        PreparedRasterIndex index;
        for (const auto &pin : catalog.pins)
            if (!pin || !pin->cpu || !index.pins.emplace(PreparedRasterIndex::Key(pin->cpu->resource), pin).second)
                return Invalid("Invalid or duplicate pinned resource version");
        for (const auto &mesh : meshes)
            if (!index.meshes.emplace(PreparedRasterIndex::Key(mesh.resource), &mesh).second)
                return Invalid("Duplicate mesh layout version");
        for (const auto &material : materials) {
            const auto [entry, inserted] = index.materials.try_emplace(PreparedRasterIndex::Key(material.resource));
            if (!inserted)
                return Invalid("Duplicate material layout version");
            for (const auto &[tag, layout] : material.techniques) {
                if (tag.Empty() || layout.resource != material.resource)
                    return Invalid("Material technique requires its owning resource version and Tag");
                entry->second[tag].push_back(&layout);
            }
        }
        for (const auto &buffer : inGraph)
            if (!index.localBuffers.emplace(PreparedRasterIndex::Key(buffer.resource), buffer.handle).second)
                return Invalid("Duplicate graph-local buffer version");
        return index;
    }

    std::variant<FrameError, PreparedRasterIndex>
    BuildPreparedRasterIndex(const FrozenResourceCatalog                                         &catalog,
                             std::span<const std::shared_ptr<const PreparedMeshLayout>>           meshes,
                             std::span<const std::shared_ptr<const PreparedMaterialTechniques>>   materials,
                             std::span<const PreparedGraphBuffer>                                 inGraph)
    {
        PreparedRasterIndex index;
        for (const auto &pin : catalog.pins)
            if (!pin || !pin->cpu || !index.pins.emplace(PreparedRasterIndex::Key(pin->cpu->resource), pin).second)
                return Invalid("Invalid or duplicate pinned resource version");
        for (const auto &mesh : meshes) {
            if (!mesh)
                return Invalid("Invalid null mesh layout version");
            if (!index.meshes.emplace(PreparedRasterIndex::Key(mesh->resource), mesh.get()).second)
                return Invalid("Duplicate mesh layout version");
        }
        for (const auto &material : materials) {
            if (!material)
                return Invalid("Invalid null material layout version");
            const auto [entry, inserted] = index.materials.try_emplace(PreparedRasterIndex::Key(material->resource));
            if (!inserted)
                return Invalid("Duplicate material layout version");
            for (const auto &[tag, layout] : material->techniques) {
                if (tag.Empty() || layout.resource != material->resource)
                    return Invalid("Material technique requires its owning resource version and Tag");
                entry->second[tag].push_back(&layout);
            }
        }
        for (const auto &buffer : inGraph)
            if (!index.localBuffers.emplace(PreparedRasterIndex::Key(buffer.resource), buffer.handle).second)
                return Invalid("Duplicate graph-local buffer version");
        return index;
    }

    std::variant<FrameError, PreparedRasterView> ResolvePreparedRaster(Device                                                    &device,
                                                                       DeviceFrameContext                                        &context,
                                                                       const DeviceFrameLease                                    &lease,
                                                                       FrameGraphBuilder                                         &builder,
                                                                       SceneId                                                    scene,
                                                                       std::span<const PreparedDrawPacket>                        packets,
                                                                       std::span<const std::shared_ptr<const RenderSkinningData>> skinning,
                                                                       const PreparedRasterIndex                                 &index,
                                                                       Name                                                       tag,
                                                                       Rect2D                                                     scissor,
                                                                       const ShaderVariant                                       &pipelineValues)
    {
        if (lease.context != context.GetIdentity() || lease.context.backend != device.GetAPI())
            return Invalid("Prepared raster requires the active device context lease");
        if (tag.Empty())
            return Invalid("Prepared raster requires a queue Tag");
        struct ResourceKeyHash {
            size_t operator()(const RenderResourceKey &k) const noexcept
            {
                uint64_t h = 0x517cc1b727220a95ull;
                const auto mix = [&](uint64_t v) noexcept { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); };
                mix(k.product.word[0]);
                mix(k.product.word[1]);
                mix(k.revision);
                mix(k.usageVariant);
                mix(k.deviceEpoch);
                return static_cast<size_t>(h);
            }
        };
        struct ComboKey {
            RenderResourceKey materialKey;
            RenderResourceKey meshKey;
            bool              skinned = false;
            bool              operator==(const ComboKey &) const noexcept = default;
        };
        struct ComboKeyHash {
            size_t operator()(const ComboKey &k) const noexcept
            {
                ResourceKeyHash kh;
                size_t          h = kh(k.materialKey);
                h ^= kh(k.meshKey) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                h ^= static_cast<size_t>(k.skinned) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct ResolvedCombo {
            RenderResourceKey                  materialKey;
            RenderResourceKey                  meshKey;
            bool                               skinned     = false;
            bool                               hasTag      = false;
            bool                               imagesReady = false;
            const PreparedMeshLayout          *mesh        = nullptr;
            const PreparedMaterialLayout      *material    = nullptr;
            const ResourceBufferBacking       *backing     = nullptr;
            std::vector<RasterVertexAttribute> attributes;
        };
        struct Selection {
            const PreparedDrawPacket *packet = nullptr;
            size_t                    combo  = 0;
        };
        std::vector<ResolvedCombo>                     combos;
        combos.reserve(16);
        std::unordered_map<ComboKey, size_t, ComboKeyHash> comboIndex;
        std::vector<Selection>                         selected;
        selected.reserve(packets.size());
        size_t lastCombo = SIZE_MAX;
        for (const auto &draw : packets) {
            const bool skinned  = draw.skinning != UINT32_MAX;
            size_t     comboIdx = SIZE_MAX;
            if (lastCombo != SIZE_MAX) {
                const auto &c = combos[lastCombo];
                if (c.skinned == skinned && c.materialKey == draw.material.resource && c.meshKey == draw.mesh.resource)
                    comboIdx = lastCombo;
            }
            if (comboIdx == SIZE_MAX) {
                if (!comboIndex.empty()) {
                    if (const auto found = comboIndex.find({draw.material.resource, draw.mesh.resource, skinned}); found != comboIndex.end())
                        comboIdx = found->second;
                } else {
                    for (size_t i = 0; i < combos.size(); ++i) {
                        const auto &c = combos[i];
                        if (c.skinned == skinned && c.materialKey == draw.material.resource && c.meshKey == draw.mesh.resource) {
                            comboIdx = i;
                            break;
                        }
                    }
                }
            }
            const auto registerCombo = [&](ResolvedCombo value) -> size_t {
                const size_t idx = combos.size();
                if (!comboIndex.empty()) {
                    comboIndex.emplace(ComboKey{value.materialKey, value.meshKey, value.skinned}, idx);
                } else if (idx == 8) {
                    comboIndex.reserve(32);
                    for (size_t i = 0; i < combos.size(); ++i)
                        comboIndex.emplace(ComboKey{combos[i].materialKey, combos[i].meshKey, combos[i].skinned}, i);
                    comboIndex.emplace(ComboKey{value.materialKey, value.meshKey, value.skinned}, idx);
                }
                combos.push_back(std::move(value));
                return idx;
            };
            if (comboIdx == SIZE_MAX) {
                const auto materialEntry = index.materials.find(PreparedRasterIndex::Key(draw.material.resource));
                if (materialEntry == index.materials.end())
                    return Invalid("Draw requires its exact prepared material version");
                const auto queue = materialEntry->second.find(tag);
                if (queue == materialEntry->second.end()) {
                    lastCombo = registerCombo({draw.material.resource, draw.mesh.resource, skinned, false, false});
                    continue;
                }
                if (skinned && (draw.skinning >= skinning.size() || !skinning[draw.skinning]))
                    return Invalid("Prepared draw has an invalid skinning snapshot index");
                const auto meshEntry   = index.meshes.find(PreparedRasterIndex::Key(draw.mesh.resource));
                const auto meshPin     = index.pins.find(PreparedRasterIndex::Key(draw.mesh.resource));
                const auto materialPin = index.pins.find(PreparedRasterIndex::Key(draw.material.resource));
                if (draw.mesh.resource.deviceEpoch != lease.context.deviceEpoch ||
                    draw.material.resource.deviceEpoch != lease.context.deviceEpoch || draw.entity.scene != scene ||
                    meshEntry == index.meshes.end() || meshPin == index.pins.end() || materialPin == index.pins.end())
                    return Invalid("Draw requires its exact prepared mesh, material and LOD");
                const auto                   &mesh       = *meshEntry->second;
                const auto                    vertexMask = RenderVertexMask(mesh.streams, mesh.attributes).mask;
                const PreparedMaterialLayout *material   = nullptr;
                for (const auto *candidate : queue->second)
                    if (MatchesVariant(*candidate, skinned, pipelineValues, vertexMask)) {
                        if (material)
                            return Invalid("Draw has ambiguous material variants for this Pass/View");
                        material = candidate;
                    }
                if (!material)
                    return Invalid("Draw requires its exact material variant for this Pass/View");
                const auto &backing = meshPin->second->backing;
                const auto *buffer  = backing ? std::get_if<ResourceBufferBacking>(backing.get()) : nullptr;
                if (!buffer || !buffer->buffer || buffer->buffer->GetDevice() != &device || !material->shader ||
                    material->shader->GetDevice() != &device)
                    return Invalid("Prepared raster backing or shader is unavailable on this device");
                auto attributes = ResolveVertexInputs(mesh.attributes, material->shader->GetReflection());
                if (const auto *error = std::get_if<FrameError>(&attributes))
                    return *error;
                bool imagesReady = true;
                for (const auto &image : material->parameters.images) {
                    ShaderParameterHandle handle;
                    const auto            lookup = material->shader->GetParameterTable().Resolve(image.name, material->parameters.set, handle);
                    if (lookup == ShaderParameterLookup::INACTIVE)
                        continue;
                    if (lookup != ShaderParameterLookup::READY || image.resource.deviceEpoch != lease.context.deviceEpoch)
                        return Invalid("Material requires a valid image parameter and device epoch");
                    const auto imagePin = index.pins.find(PreparedRasterIndex::Key(image.resource));
                    if (imagePin == index.pins.end() || !imagePin->second->backing) {
                        imagesReady = false;
                        continue;
                    }
                    const auto *imageBacking = std::get_if<ResourceImageBacking>(imagePin->second->backing.get());
                    if (!imageBacking || !imageBacking->image || imageBacking->image->GetDevice() != &device ||
                        imageBacking->descriptor.imageType != ImageType::IMAGE_2D || imageBacking->descriptor.arrayLayers != 1 ||
                        imageBacking->descriptor.samples != SampleCount::X1 || !imageBacking->descriptor.usage.TestBit(ImageUsageFlagBit::SAMPLED))
                        return Invalid("Material requires its exact ordinary 2D sampled image backing on this device");
                }
                if (mesh.lods.size() != meshPin->second->cpu->metadata.lodDistances.size() + 1)
                    return Invalid("Mesh layout and frozen LOD metadata disagree");
                const auto size       = buffer->buffer->GetSize();
                const auto validRange = [size](uint64_t offset, uint64_t range) { return range && offset <= size && range <= size - offset; };
                for (const auto &stream : mesh.streams)
                    if (!stream.stride || !validRange(stream.offset, stream.size) || stream.size < stream.stride)
                        return Invalid("Prepared vertex stream exceeds its backing");
                comboIdx = registerCombo({draw.material.resource, draw.mesh.resource, skinned, true, imagesReady, &mesh, material, buffer,
                                          std::move(std::get<std::vector<RasterVertexAttribute>>(attributes))});
            }
            lastCombo = comboIdx;
            const auto &combo = combos[comboIdx];
            if (!combo.hasTag)
                continue;
            if (skinned && (draw.skinning >= skinning.size() || !skinning[draw.skinning]))
                return Invalid("Prepared draw has an invalid skinning snapshot index");
            if (draw.entity.scene != scene || draw.lod >= combo.mesh->lods.size())
                return Invalid("Draw requires its exact prepared mesh, material and LOD");
            const auto &lod = combo.mesh->lods[draw.lod];
            if ((lod.sections.empty() && draw.subMesh != 0) || (!lod.sections.empty() && draw.subMesh >= lod.sections.size()))
                return Invalid("Draw requires a valid mesh section");
            const auto size = combo.backing->buffer->GetSize();
            if (!lod.size || lod.offset > size || lod.size > size - lod.offset)
                return Invalid("Prepared index range exceeds its backing");
            const auto    &command   = lod.sections.empty() ? lod.command : lod.sections[draw.subMesh];
            const uint64_t indexSize = lod.type == IndexType::U16 ? 2 : 4;
            if ((lod.type != IndexType::U16 && lod.type != IndexType::U32) || lod.offset % indexSize || !command.indexCount ||
                !command.instanceCount || uint64_t(command.firstIndex) + command.indexCount > lod.size / indexSize)
                return Invalid("Prepared mesh section exceeds its index range");
            if (combo.imagesReady)
                selected.push_back({&draw, comboIdx});
        }
        PreparedRasterView result;
        result.draws.reserve(selected.size());
        std::unordered_map<RenderResourceKey, GraphBufferHandle, ResourceKeyHash> importedBuffers;
        importedBuffers.reserve(combos.size());
        RenderResourceKey lastMeshKey{};
        GraphBufferHandle lastHandle{};
        for (const auto &item : selected) {
            const auto        &combo    = combos[item.combo];
            const auto        *packet   = item.packet;
            const auto        *mesh     = combo.mesh;
            const auto        *material = combo.material;
            const auto        *backing  = combo.backing;
            GraphBufferHandle  handle{};
            if (lastHandle.graph && packet->mesh.resource == lastMeshKey) {
                handle = lastHandle;
            } else {
                const auto cached = importedBuffers.find(packet->mesh.resource);
                if (cached != importedBuffers.end()) {
                    handle = cached->second;
                } else {
                    const auto                                  local = index.localBuffers.find(PreparedRasterIndex::Key(packet->mesh.resource));
                    std::variant<FrameError, GraphBufferHandle> buffer;
                    if (local != index.localBuffers.end()) {
                        buffer = local->second;
                    } else {
                        auto initial = backing->state;
                        if (backing->tracking) {
                            const auto tracked = context.GetResourceState(FrameResource{backing->buffer});
                            if (const auto *error = std::get_if<FrameError>(&tracked))
                                return *error;
                            const auto *snapshot = std::get_if<FrameResourceStateSnapshot>(&tracked);
                            const auto *state    = snapshot ? std::get_if<CopyBufferState>(&snapshot->accepted.state) : nullptr;
                            if (!state)
                                return Invalid("Tracked mesh buffer state is incompatible");
                            initial = *state;
                        }
                        buffer = builder.Import(backing->buffer, initial, backing->state, true);
                    }
                    if (auto *error = std::get_if<FrameError>(&buffer))
                        return *error;
                    handle = std::get<GraphBufferHandle>(buffer);
                    importedBuffers.emplace(packet->mesh.resource, handle);
                }
                lastMeshKey = packet->mesh.resource;
                lastHandle  = handle;
            }
            auto &entry         = result.draws.emplace_back();
            entry.draw.shader   = material->shader;
            entry.draw.blend    = material->blend;
            entry.draw.depth    = material->depth;
            entry.draw.scissor  = scissor;
            entry.draw.attributes = combo.attributes;
            entry.draw.vertices.reserve(mesh->streams.size());
            for (const auto &stream : mesh->streams)
                entry.draw.vertices.push_back({{handle, stream.offset, stream.size}, stream.stride, stream.rate});
            const auto &lod = mesh->lods[packet->lod];
            entry.draw.indexed =
                RasterIndexedDraw{{handle, lod.offset, lod.size}, lod.type, lod.sections.empty() ? lod.command : lod.sections[packet->subMesh]};
            entry.world         = packet->world;
            entry.material      = material->parameters;
            entry.receiveShadow = packet->receiveShadow;
            entry.entity        = packet->entity;
            entry.subMesh       = packet->subMesh;
            if (packet->skinning != UINT32_MAX)
                entry.skinning = skinning[packet->skinning];
        }
        return result;
    }
} // namespace sky::aurora
