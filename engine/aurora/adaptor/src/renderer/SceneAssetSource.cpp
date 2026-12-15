#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <aurora/renderer/streaming/TextureStreamingCvars.h>

#include <algorithm>
#include <atomic>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <aurora/adaptor/assets/SkeletonAsset.h>
#include <aurora/adaptor/assets/SkinResource.h>
#include <aurora/pipeline/GlobalVariantLayout.h>
#include <aurora/pipeline/SceneMaterialContract.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/pipeline/ShaderVariantAssembler.h>
#include <aurora/rhi/ShaderParameters.h>
#include <aurora/rhi/VertexSemantic.h>
#include <aurora/shader/ShaderCompanion.h>
#include <aurora/shader/ShaderHash.h>
#include <aurora/shader/ShaderResolver.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <core/async/ThreadPool.h>
#include <cstring>
#include <framework/asset/AssetEvent.h>
#include <framework/asset/AssetManager.h>
#include <limits>
#include <map>
#include <set>
#include <tuple>

namespace sky::aurora {
    namespace {
        RendererError Invalid(std::string message)
        {
            return {.code = RendererErrorCode::INVALID_ARGUMENT, .message = std::move(message)};
        }
        constexpr size_t   MAX_SCENE_ASSETS         = 1024;
        constexpr size_t   MAX_RESOURCE_ENTRIES     = 128;
        constexpr size_t   MAX_PROGRAM_ENTRIES      = 4096;
        constexpr uint64_t MAX_CACHED_PAYLOAD_BYTES = 256ull * 1024 * 1024;
        constexpr uint64_t MAX_MESH_BYTES           = 64ull * 1024 * 1024;
        constexpr uint64_t MIN_STREAMING_BYTES      = 256ull * 1024;

        std::optional<std::pair<uint32_t, uint64_t>> ChooseFallbackMip(const ImageAssetData &data, uint64_t fullBytes)
        {
            constexpr uint32_t MIN_EXTENT = 64;
            if (data.mipLevels <= 1 || fullBytes < 16) {
                return {};
            }
            for (uint32_t k = 1; k < data.mipLevels; ++k) {
                const uint32_t width  = std::max(1u, data.width >> k);
                const uint32_t height = std::max(1u, data.height >> k);
                if (width < MIN_EXTENT || height < MIN_EXTENT) {
                    break;
                }
                const RenderImageLayout layout{
                    .width = width, .height = height, .mipLevels = data.mipLevels - k, .arrayLayers = data.arrayLayers, .format = data.format};
                const auto bytes = RenderImageByteSize(layout);
                if (bytes && *bytes <= fullBytes / 16) {
                    return std::pair{k, *bytes};
                }
            }
            return {};
        }
        bool StreamableMaterialImage(const ImageAssetData &data, uint64_t &fullBytes)
        {
            if (!TextureStreamingEnabled() || data.alwaysResident) {
                return false;
            }
            const auto &format = GetImageFormatInfo(data.format);
            if (data.type != ImageAssetType::TEXTURE_2D || data.depth != 1 || data.arrayLayers != 1 || !format.blockSize || format.hasDepth ||
                format.hasStencil) {
                return false;
            }
            const RenderImageLayout layout{
                .width = data.width, .height = data.height, .mipLevels = data.mipLevels, .arrayLayers = data.arrayLayers, .format = data.format};
            const auto bytes = RenderImageByteSize(layout);
            if (!bytes || *bytes < MIN_STREAMING_BYTES) {
                return false;
            }
            fullBytes = *bytes;
            return true;
        }
    } // namespace
    std::variant<RendererError, RenderResourcePayload> ConvertSceneMesh(const Asset<Mesh> &asset, RendererInfo info)
    {
        const auto &data = asset.Data();
        if (data.HasSkinInputs()) {
            const auto status = data.Validate();
            if (!status) {
                return Invalid(status.message);
            }
        }
        const auto     indexType = static_cast<IndexType>(data.indexType);
        const uint32_t indexSize = indexType == IndexType::U16 ? 2 : 4;
        if (!asset.GetUuid() || (info.deviceEpoch == 0u) || data.version != MeshAssetData::CURRENT_VERSION || (data.vertexCount == 0u) ||
            (data.vertexStride == 0u) || (data.indexCount == 0u) || data.vertexSize > MAX_MESH_BYTES || data.indexSize > MAX_MESH_BYTES ||
            data.vertexSize + data.indexSize > MAX_MESH_BYTES || data.vertexSize != uint64_t(data.vertexCount) * data.vertexStride ||
            (indexType != IndexType::U16 && indexType != IndexType::U32) || data.indexSize != uint64_t(data.indexCount) * indexSize ||
            data.attributes.empty() || data.attributes.size() > 16 || data.subMeshes.size() > 8192) {
            return Invalid("Static scene mesh has invalid ranges");
        }
        auto vertices = data.vertexData.empty() ? asset.ReadBulk(data.vertexOffset, data.vertexSize) : data.vertexData;
        auto indices  = data.indexData.empty() ? asset.ReadBulk(data.indexOffset, data.indexSize) : data.indexData;
        if (vertices.size() != data.vertexSize || indices.size() != data.indexSize) {
            return Invalid("Scene mesh bulk read is incomplete");
        }
        RenderResourcePayload result;
        result.resource        = {.product = asset.GetUuid(), .revision = 1, .usageVariant = 1, .deviceEpoch = info.deviceEpoch};
        result.format          = Name("runtime-mesh");
        result.metadata.bounds = data.bounds.ToAABB();
        if (!IsValidRenderResourceMetadata(result.metadata)) {
            return Invalid("Scene mesh bounds are invalid");
        }
        auto &mesh = result.mesh.emplace();
        mesh.streams.push_back({.offset = 0, .size = data.vertexSize, .stride = data.vertexStride});
        std::set<std::pair<uint8_t, uint8_t>> semantics;
        bool                                  position = false;
        for (const auto &attribute : data.attributes) {
            const auto format = static_cast<Format>(attribute.format);
            uint32_t   size   = 0;
            switch (format) {
            case Format::F_R32: size = 4; break;
            case Format::F_RG32: size = 8; break;
            case Format::F_RGB32: size = 12; break;
            case Format::F_RGBA32: size = 16; break;
            case Format::U_RGBA8: size = 4; break;
            default: return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Scene mesh vertex format is unsupported"};
            }
            if (attribute.semantic >= kVertexSemanticCount || attribute.offset > data.vertexStride || size > data.vertexStride - attribute.offset ||
                !semantics.emplace(attribute.semantic, attribute.semanticIndex).second) {
                return Invalid("Scene mesh vertex attributes are invalid");
            }
            const auto  semantic            = static_cast<VertexSemantic>(attribute.semantic);
            const char *shaderSemantic      = VertexSemanticName(semantic);
            uint32_t    shaderSemanticIndex = attribute.semanticIndex;
            bool        isUvChannel         = true;
            switch (semantic) {
            case VertexSemantic::UV1: shaderSemanticIndex = 0; break;
            case VertexSemantic::UV2: shaderSemanticIndex = 1; break;
            case VertexSemantic::UV3: shaderSemanticIndex = 2; break;
            case VertexSemantic::UV4: shaderSemanticIndex = 3; break;
            default: isUvChannel = false; break;
            }
            if (isUvChannel) {
                // The asset enum owns the UV channel; a second index would be ambiguous.
                if (attribute.semanticIndex != 0)
                    return Invalid("UV channel semantics require semantic index zero");
                shaderSemantic = "TEXCOORD";
            }
            position |= semantic == VertexSemantic::POSITION && attribute.semanticIndex == 0 && format == Format::F_RGB32;
            mesh.attributes.push_back({.location      = static_cast<uint32_t>(mesh.attributes.size()),
                                       .binding       = 0,
                                       .offset        = attribute.offset,
                                       .format        = format,
                                       .semantic      = shaderSemantic,
                                       .semanticIndex = shaderSemanticIndex});
        }
        if (!position) {
            return Invalid("Scene mesh requires float3 POSITION");
        }
        if (data.HasSkinInputs()) {
            const auto joints    = std::ranges::find(data.attributes, uint8_t(VertexSemantic::JOINTS), &MeshVertexAttributeData::semantic);
            const auto weights   = std::ranges::find(data.attributes, uint8_t(VertexSemantic::WEIGHTS), &MeshVertexAttributeData::semantic);
            const auto positions = std::ranges::find(data.attributes, uint8_t(VertexSemantic::POSITION), &MeshVertexAttributeData::semantic);
            if (joints->semanticIndex || weights->semanticIndex || positions->semanticIndex) {
                return Invalid("Skin vertex inputs require semantic index zero");
            }
            for (uint32_t v = 0; v < data.vertexCount; ++v) {
                const auto *vertex = vertices.data() + size_t(v) * data.vertexStride;
                for (const auto &attribute : data.attributes) {
                    if (attribute.format == uint32_t(Format::U_RGBA8))
                        continue;
                    const auto components = attribute.format;
                    for (uint32_t component = 0; component < components; ++component) {
                        float value;
                        std::memcpy(&value, vertex + attribute.offset + component * sizeof(float), sizeof(value));
                        if (!std::isfinite(value))
                            return Invalid("Skin vertex attribute is not finite");
                    }
                }
                float   sum = 0;
                Vector3 point;
                std::memcpy(&point, vertex + positions->offset, sizeof(point));
                for (uint32_t axis = 0; axis < 3; ++axis) {
                    if (!std::isfinite(point[axis])) {
                        return Invalid("Skin position is not finite");
                    }
                }
                for (uint32_t influence = 0; influence < 4; ++influence) {
                    float weight;
                    std::memcpy(&weight, vertex + weights->offset + influence * sizeof(float), sizeof(float));
                    const uint8_t slot = vertex[joints->offset + influence];
                    if (!std::isfinite(weight) || weight < 0 || slot >= data.skinInput.slots.size()) {
                        return Invalid("Skin influence has invalid weight or slot");
                    }
                    if (weight > 0) {
                        const auto &bounds = data.slotBounds[slot];
                        if (!bounds.occupied) {
                            return Invalid("Skin positive influence has no slot bounds");
                        }
                        for (uint32_t axis = 0; axis < 3; ++axis) {
                            const float tolerance = 1e-5f * std::max(1.f, std::abs(point[axis]));
                            if (point[axis] < bounds.bounds.min[axis] - tolerance || point[axis] > bounds.bounds.max[axis] + tolerance) {
                                return Invalid("Skin slot bounds do not contain the influenced vertex");
                            }
                        }
                    }
                    sum += weight;
                }
                if (!std::isfinite(sum) || std::abs(sum - 1.f) > 1e-4f) {
                    return Invalid("Skin weights must be normalized");
                }
            }
        }
        for (uint32_t i = 0; i < data.indexCount; ++i) {
            uint32_t index = 0;
            std::memcpy(&index, indices.data() + (uint64_t(i) * indexSize), indexSize);
            if (index >= data.vertexCount) {
                return Invalid("Scene mesh index exceeds its vertex range");
            }
        }
        const auto indexOffset = (vertices.size() + 3ull) & ~3ull;
        result.bytes           = std::move(vertices);
        result.bytes.resize(indexOffset);
        result.bytes.insert(result.bytes.end(), indices.begin(), indices.end());
        // Buffer uploads require four-byte size alignment, including odd U16 index counts.
        result.bytes.resize((result.bytes.size() + 3ull) & ~3ull);
        RenderMeshLod lod{.offset = indexOffset, .size = data.indexSize, .type = indexType, .command = {.indexCount = data.indexCount}};
        result.metadata.subMeshDensities.reserve(data.subMeshes.size());
        for (const auto &section : data.subMeshes) {
            if ((section.indexCount == 0u) || section.indexOffset > data.indexCount || section.indexCount > data.indexCount - section.indexOffset) {
                return Invalid("Scene mesh section exceeds its index range");
            }
            lod.sections.push_back({.indexCount = section.indexCount, .instanceCount = 1, .firstIndex = section.indexOffset});
            const bool validDensity = section.densityValid && std::isfinite(section.uvArea) && section.uvArea > 0.0F &&
                                      std::isfinite(section.localSurfaceArea) && section.localSurfaceArea > 0.0F;
            result.metadata.subMeshDensities.push_back(
                {.uvArea = validDensity ? section.uvArea : 0.0F, .localSurfaceArea = validDensity ? section.localSurfaceArea : 0.0F, .valid = validDensity});
        }
        mesh.lods.push_back(std::move(lod));
        return result;
    }

    namespace {
        class SceneAssetSource final : public ISceneResourceSource {
            template <typename T>
            struct CacheEntry {
                std::shared_ptr<const T> value;
                uint64_t                 used = 0;
            };
            struct ResolveScope {
                explicit ResolveScope(SceneAssetSource &source, const Uuid &geometry = {}) : source(source), geometry(geometry)
                {
                    ++source.resolveDepth;
                    if (geometry)
                        source.resolvingGeometry.push_back(geometry);
                }
                ~ResolveScope()
                {
                    if (geometry)
                        source.resolvingGeometry.pop_back();
                    if (--source.resolveDepth == 0 && source.pruneAssets)
                        source.PruneAssets();
                }
                SceneAssetSource &source;
                Uuid              geometry;
            };
            struct AssetWatch final : IAssetEvent {
                AssetWatch(Uuid id, SceneAssetSource &source) : id(id), source(source)
                {
                    AsseEvent::Connect(id, this);
                }
                ~AssetWatch()
                {
                    AsseEvent::DisConnect(id, this);
                }
                void OnAssetReload() override
                {
                    source.MarkWatchedReload(id);
                }
                void OnAssetReset() override
                {
                    ++source.revision;
                }
                Uuid              id;
                SceneAssetSource &source;
            };

        public:
            uint64_t CachedCpuPayloadBytes() const override
            {
                return cachedBytes;
            }
            uint64_t Revision() const override
            {
                return revision.load() + watchedSerial.load() + AssetManager::Get()->GetProductChangeSerial();
            }
            void MarkWatchedReload(const Uuid &id)
            {
                {
                    std::lock_guard<std::mutex> lock(watchMutex);
                    watchedDirty.insert(id);
                }
                ++watchedSerial;
            }
            bool Invalidate(const Uuid &) override
            {
                ++revision;
                return true;
            }
            std::optional<AABB> MeshBounds(const Uuid &id) const override
            {
                const auto found = bounds.find(id);
                return found == bounds.end() ? std::optional<AABB>{} : found->second;
            }
            void Refresh()
            {
                const auto manual        = revision.load();
                const auto watched       = watchedSerial.load();
                const auto productSerial = AssetManager::Get()->GetProductChangeSerial();
                const auto current       = manual + watched + productSerial;
                if (current == loadedRevision) {
                    return;
                }
                std::unordered_set<Uuid> watchedChanged;
                {
                    std::lock_guard<std::mutex> lock(watchMutex);
                    watchedChanged.swap(watchedDirty);
                }
                std::vector<Uuid> changed;
                if (manual == lastManualRevision && AssetManager::Get()->ConsumeProductChanges(lastProductSerial, changed)) {
                    std::unordered_set<Uuid> dirty(changed.begin(), changed.end());
                    dirty.insert(watchedChanged.begin(), watchedChanged.end());
                    if (!dirty.empty()) {
                        bool anyImageOrMaterial = false;
                        const Name texType(AssetTraits<Texture>::ASSET_TYPE.data());
                        const Name matType(AssetTraits<Material>::ASSET_TYPE.data());
                        const Name matInstType(AssetTraits<MaterialInstance>::ASSET_TYPE.data());
                        for (const auto &id : dirty) {
                            if (const auto assetIt = assets.find(id); assetIt != assets.end() && assetIt->second) {
                                const Name type = assetIt->second->GetType();
                                if (type == texType || type == matType || type == matInstType) {
                                    anyImageOrMaterial = true;
                                    break;
                                }
                            }
                        }
                        for (auto it = imageCache.begin(); it != imageCache.end();) {
                            if (dirty.contains(std::get<0>(it->first))) {
                                anyImageOrMaterial = true;
                                it                 = imageCache.erase(it);
                            } else {
                                ++it;
                            }
                        }
                        for (auto it = materialCache.begin(); it != materialCache.end();) {
                            if (anyImageOrMaterial || dirty.contains(std::get<0>(it->first))) {
                                anyImageOrMaterial = true;
                                it                 = materialCache.erase(it);
                            } else {
                                ++it;
                            }
                        }
                        for (auto it = skeletalCache.begin(); it != skeletalCache.end();) {
                            const auto &meshId = std::get<0>(it->first);
                            const auto &skinId = std::get<1>(it->first);
                            const auto &rigId  = std::get<2>(it->first);
                            const auto &matId  = std::get<3>(it->first);
                            if (anyImageOrMaterial || dirty.contains(meshId) || dirty.contains(skinId) || dirty.contains(rigId) ||
                                dirty.contains(matId)) {
                                dirty.insert(meshId);
                                dirty.insert(skinId);
                                dirty.insert(rigId);
                                if (matId) {
                                    dirty.insert(matId);
                                }
                                it = skeletalCache.erase(it);
                            } else {
                                ++it;
                            }
                        }
                        for (auto it = cache.begin(); it != cache.end();) {
                            const auto &meshId = std::get<0>(it->first);
                            const auto &matId  = std::get<1>(it->first);
                            if (anyImageOrMaterial || dirty.contains(meshId) || dirty.contains(matId)) {
                                dirty.insert(meshId);
                                it = cache.erase(it);
                            } else {
                                ++it;
                            }
                        }
                        for (auto it = meshPayloads.begin(); it != meshPayloads.end();) {
                            it = dirty.contains(std::get<0>(it->first)) ? meshPayloads.erase(it) : std::next(it);
                        }
                        for (const auto &id : dirty) {
                            assets.erase(id);
                            watches.erase(id);
                            bounds.erase(id);
                        }
                        skinBindings.PruneExpired();
                        RecountPayloads();
                    }
                    loadedRevision = manual + watched + lastProductSerial;
                    return;
                }
                cache.clear();
                meshPayloads.clear();
                chargedArtifacts.clear();
                materialCache.clear();
                programs.clear();
                skeletalCache.clear();
                skinBindings.PruneExpired();
                imageCache.clear();
                assets.clear();
                watches.clear();
                bounds.clear();
                cachedBytes        = 0;
                pruneAssets        = false;
                lastManualRevision = manual;
                lastProductSerial  = AssetManager::Get()->GetProductChangeSerial();
                loadedRevision     = manual + watched + lastProductSerial;
            }
            SceneAssetSource(ShaderResources                                      inShaders,
                             std::function<AssetPtr(const Uuid &)>                load,
                             std::shared_ptr<const SceneMaterialCapabilitySource> capabilities,
                             SceneMaterialCompilation                             compilation)
                : shaders(std::move(inShaders)), loader(std::move(load)), capabilities(std::move(capabilities))
            {
                if (!shaders.sources) {
                    shaders.sources = std::make_shared<ShaderFileSystem>();
                }
                if (compilation == SceneMaterialCompilation::Asynchronous)
                    compilerPool = std::make_unique<ThreadPool>(1);
            }
            ~SceneAssetSource() override
            {
                programs.clear();
                if (compilerPool)
                    compilerPool->WaitIdle();
            }
            SceneResourceResult ResolveMesh(const Uuid &id, const Uuid &overrideMaterial, RendererInfo info) override
            {
                return ResolveGeometry(id, overrideMaterial, info, false);
            }
            SceneMaterialResult ResolveMaterial(const Uuid &id, RendererInfo info, VertexSemanticMask vertexMask, bool skeletal) override
            {
                ResolveScope resolving(*this);
                Refresh();
                return ResolveMaterialData(id, info, vertexMask, skeletal);
            }
            SceneMaterialResult ResolveMaterialData(const Uuid &id, RendererInfo info, VertexSemanticMask vertexMask, bool skeletal)
            {
                if (!id || !info.deviceEpoch)
                    return Invalid("Scene material requires an explicit asset and live device epoch");
                const auto key = std::tuple{id, info.backend, info.deviceEpoch, vertexMask.mask, skeletal};
                if (const auto found = materialCache.find(key); found != materialCache.end()) {
                    found->second.used = Touch();
                    return found->second.value;
                }
                if (materialCache.size() >= MAX_RESOURCE_ENTRIES)
                    EvictLeastUsed(materialCache);
                const MaterialAssetData *material = nullptr;
                AssetPtr                 loaded;
                MaterialAssetData        instanceMaterial;
                std::set<std::string>    instanceOverrides;
                loaded = Load(id);
                if (!loaded || loaded->GetStatus() == AssetBase::Status::FAILED)
                    return LoadFailure(id, "Scene material asset is missing or failed");
                if (!loaded->IsLoaded())
                    return {};
                if (loaded->GetUuid() != id)
                    return Invalid("Scene material loader returned a different asset identity");
                if (loaded->GetType() == AssetTraits<Material>::ASSET_TYPE) {
                    material = &std::static_pointer_cast<Asset<Material>>(loaded)->Data();
                } else if (loaded->GetType() == AssetTraits<MaterialInstance>::ASSET_TYPE) {
                    const auto &instance = std::static_pointer_cast<Asset<MaterialInstance>>(loaded)->Data();
                    if (instance.version != MaterialInstanceAssetData::CURRENT_VERSION || !instance.material)
                        return Invalid("Scene material instance has an incompatible version or missing parent");
                    const auto parent = Load(instance.material);
                    if (!parent || !(parent->GetType() == AssetTraits<Material>::ASSET_TYPE) || parent->GetStatus() == AssetBase::Status::FAILED)
                        return LoadFailure(instance.material, "Scene material instance parent is missing or invalid");
                    if (!parent->IsLoaded())
                        return {};
                    if (parent->GetUuid() != instance.material)
                        return Invalid("Scene material parent loader returned a different asset identity");
                    instanceMaterial = std::static_pointer_cast<Asset<Material>>(parent)->Data();
                    std::set<std::string> overrides;
                    for (const auto &value : instance.valueOverrides) {
                        const auto property = std::ranges::find(instanceMaterial.properties, value.name, &MaterialPropertyData::name);
                        if (property == instanceMaterial.properties.end() || !overrides.insert(value.name).second || property->type != value.type ||
                            !MaterialPropertyValueMatches(value.type, value.value) || IsTextureProperty(value.type))
                            return Invalid("Material instance value override has an unknown name or incompatible semantic type");
                        property->value = value.value;
                    }
                    for (const auto &texture : instance.textureOverrides) {
                        const auto property = std::ranges::find(instanceMaterial.properties, texture.name, &MaterialPropertyData::name);
                        if (property == instanceMaterial.properties.end() || !overrides.insert(texture.name).second ||
                            !IsTextureProperty(property->type))
                            return Invalid("Material instance texture override has an unknown name or incompatible semantic type");
                        property->value = texture.texture;
                    }
                    instanceOverrides = std::move(overrides);
                    material          = &instanceMaterial;
                } else {
                    return Invalid("Scene material asset type mismatch");
                }
                auto result  = std::make_shared<SceneMaterialResources>();
                bool pending = false;
                auto ready   = MaterialPayload(id, material, info, skeletal, vertexMask, result->dependencies, pending);
                if (pending)
                    return {};
                if (const auto *error = std::get_if<RendererError>(&ready)) {
                    return *error;
                }
                auto payload = std::move(std::get<RenderResourcePayload>(ready));
                for (const auto &key : payload.material->schema.keys)
                    if (key.kind == MaterialKeyKind::OPTION && instanceOverrides.contains(key.name))
                        return Invalid("MaterialInstance cannot override a static Shader option: " + key.name);
                result->material = std::move(payload);
                result->surface  = capabilities && capabilities->resolve ? capabilities->resolve(id, *material, loadedRevision) : SceneSurfaceFacts{};
                const auto opaque = std::find_if(material->techniques.begin(), material->techniques.end(),
                                                 [](const auto &technique) { return technique.tag == "opaque"; });
                if (opaque == material->techniques.end() || !opaque->renderState.depthStencil.depthTest ||
                    !opaque->renderState.depthStencil.depthWrite ||
                    (opaque->renderState.depthStencil.compareOp != CompareOp::LESS &&
                     opaque->renderState.depthStencil.compareOp != CompareOp::LESS_OR_EQUAL) ||
                    std::any_of(opaque->renderState.blendStates.begin(), opaque->renderState.blendStates.end(),
                                [](const auto &blend) { return bool(blend.blendEn); }) ||
                    result->surface.cull != SceneSurfaceCull::NONE)
                    result->surface = {};
                uint64_t                                        bytes = 0;
                std::unordered_set<const ShaderStageArtifact *> artifacts;
                if (!ReservePayload(result->material, bytes, artifacts))
                    return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene asset CPU byte budget exceeded"};
                if (Revision() != loadedRevision)
                    return {};
                cachedBytes += bytes;
                chargedArtifacts = std::move(artifacts);
                materialCache.emplace(key, CacheEntry<SceneMaterialResources>{result, Touch()});
                return std::shared_ptr<const SceneMaterialResources>(std::move(result));
            }
            SceneSkeletalResult
            ResolveSkeletal(const Uuid &id, const Uuid &material, const Uuid &skinId, const Uuid &rigId, RendererInfo info) override
            {
                ResolveScope resolving(*this);
                Refresh();
                const auto key = std::tuple{id, material, skinId, rigId, info.backend, info.deviceEpoch};
                if (const auto found = skeletalCache.find(key); found != skeletalCache.end()) {
                    return found->second;
                }
                if (skeletalCache.size() >= MAX_RESOURCE_ENTRIES) {
                    return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene skeletal binding budget exceeded"};
                }
                const auto geometry = ResolveGeometry(id, material, info, true);
                if (const auto *error = std::get_if<RendererError>(&geometry)) {
                    return *error;
                }
                const auto *ready = std::get_if<std::shared_ptr<const SceneMeshResources>>(&geometry);
                if (!ready || !*ready) {
                    return {};
                }
                const auto skinAsset = Load(skinId);
                const auto rigAsset  = Load(rigId);
                if (!skinAsset || !rigAsset || skinAsset->GetType() != Name("AuroraSkin") || rigAsset->GetType() != Name("AuroraSkeleton")) {
                    return LoadFailure(!skinAsset ? skinId : rigId, "Skeletal mesh requires explicit Skin and Skeleton assets of the correct type");
                }
                if (skinAsset->GetStatus() == AssetBase::Status::FAILED || rigAsset->GetStatus() == AssetBase::Status::FAILED) {
                    return Invalid("Skeletal mesh Skin or Skeleton failed to load");
                }
                if (!skinAsset->IsLoaded() || !rigAsset->IsLoaded()) {
                    return {};
                }
                const auto mesh = std::static_pointer_cast<Asset<Mesh>>(assets.at(id));
                SkinStatus skinStatus;
                const auto skin = FetchOrCreateSkinByAsset(std::static_pointer_cast<Asset<Skin>>(skinAsset), &skinStatus);
                if (!skin) {
                    return Invalid(skinStatus.message);
                }
                AnimationStatus rigStatus;
                const auto      rig = FetchOrCreateSkeletonByAsset(std::static_pointer_cast<Asset<Skeleton>>(rigAsset), &rigStatus);
                if (!rig) {
                    return Invalid(rigStatus.message);
                }
                SkinTargetLayout target;
                skinStatus = MakeSkinTargetLayout(*rig, target);
                if (!skinStatus) {
                    return Invalid(skinStatus.message);
                }
                const auto    &data   = mesh->Data();
                auto           result = std::make_shared<SceneSkeletalResources>();
                SkinBindingKey bindingKey{id,
                                          skinId,
                                          rigId,
                                          mesh->GetRevision(),
                                          skinAsset->GetRevision(),
                                          rigAsset->GetRevision(),
                                          target.signature,
                                          mesh->GetInstanceId(),
                                          skinAsset->GetInstanceId(),
                                          rigAsset->GetInstanceId()};
                skinStatus = skinBindings.Resolve(data.skinInput, *skin, target, bindingKey, result->binding);
                if (!skinStatus) {
                    return Invalid(skinStatus.message);
                }
                result->geometry        = *ready;
                result->skeleton        = {rigId, bindingKey.skeletonGeneration, bindingKey.skeletonRevision, target.signature};
                result->referenceModels = std::move(target.referenceModels);
                result->slotBounds      = data.slotBounds;
                if (Revision() != loadedRevision)
                    return {};
                skeletalCache.emplace(key, result);
                return std::shared_ptr<const SceneSkeletalResources>(std::move(result));
            }
            SceneResourceResult ResolveGeometry(const Uuid &id, const Uuid &overrideMaterial, RendererInfo info, bool skeletal)
            {
                ResolveScope resolving(*this, id);
                Refresh();
                const auto key = std::tuple{id, overrideMaterial, info.backend, info.deviceEpoch, skeletal};
                if (const auto found = cache.find(key); found != cache.end()) {
                    found->second.used = Touch();
                    const auto &mesh   = *found->second.value->payloads.front()->mesh;
                    const auto  mask   = RenderVertexMask(mesh.streams, mesh.attributes);
                    for (const auto &part : found->second.value->parts) {
                        const auto material =
                            materialCache.find(std::tuple{part.material.resource.product, info.backend, info.deviceEpoch, mask.mask, skeletal});
                        if (material != materialCache.end())
                            material->second.used = Touch();
                    }
                    return found->second.value;
                }
                if (cache.size() >= MAX_RESOURCE_ENTRIES)
                    EvictLeastUsed(cache);
                auto asset = Load(id);
                if (!asset) {
                    return LoadFailure(id, "Scene mesh asset could not be loaded");
                }
                if (!(asset->GetType() == AssetTraits<Mesh>::ASSET_TYPE)) {
                    return Invalid("Scene mesh asset type mismatch");
                }
                if (asset->GetStatus() == AssetBase::Status::FAILED) {
                    return Invalid("Scene mesh asset load failed");
                }
                if (!asset->IsLoaded()) {
                    return {};
                }
                const auto meshAsset = std::static_pointer_cast<Asset<Mesh>>(asset);
                if (meshAsset->Data().HasSkinInputs() != skeletal) {
                    return RendererError{RendererErrorCode::UNSUPPORTED, "Mesh influence layout does not match the component pose mode"};
                }
                bounds[id]                                              = meshAsset->Data().bounds.ToAABB();
                const auto                                   payloadKey = std::tuple{id, info.backend, info.deviceEpoch, skeletal};
                std::shared_ptr<const RenderResourcePayload> meshPayload;
                if (const auto found = meshPayloads.find(payloadKey); found != meshPayloads.end()) {
                    meshPayload = found->second;
                } else {
                    if (meshPayloads.size() >= MAX_RESOURCE_ENTRIES) {
                        PruneUnusedMeshPayloads();
                        RecountPayloads();
                        if (meshPayloads.size() >= MAX_RESOURCE_ENTRIES)
                            return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene geometry cache capacity exceeded"};
                    }
                    auto converted = ConvertSceneMesh(*meshAsset, info);
                    if (const auto *error = std::get_if<RendererError>(&converted))
                        return *error;
                    auto payload                                          = std::move(std::get<RenderResourcePayload>(converted));
                    payload.resource.revision                             = meshAsset->GetRevision();
                    uint64_t                                        bytes = 0;
                    std::unordered_set<const ShaderStageArtifact *> artifacts;
                    if (!ReservePayload(payload, bytes, artifacts))
                        return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene asset CPU payload byte budget exceeded"};
                    if (Revision() != loadedRevision)
                        return {};
                    meshPayload = std::make_shared<const RenderResourcePayload>(std::move(payload));
                    cachedBytes += bytes;
                    chargedArtifacts = std::move(artifacts);
                    meshPayloads.emplace(payloadKey, meshPayload);
                }
                auto result = std::make_shared<SceneMeshResources>();
                result->payloads.push_back(meshPayload);
                const auto                        meshKey = meshPayload->resource;
                const auto                       &data    = meshAsset->Data();
                const size_t                      count   = std::max(size_t{1}, data.subMeshes.size());
                std::map<Uuid, RenderResourceKey> materials;
                std::map<Uuid, SceneSurfaceFacts> surfaces;
                for (uint32_t part = 0; part < count; ++part) {
                    const auto slot = data.subMeshes.empty() ? 0 : data.subMeshes[part].materialIndex;
                    if (!data.materials.empty() && slot >= data.materials.size()) {
                        return Invalid("Scene mesh material slot exceeds its table");
                    }
                    Uuid materialId;
                    if (slot == 0 && overrideMaterial) {
                        materialId = overrideMaterial;
                    } else if (!data.materials.empty() && data.materials[slot]) {
                        materialId = data.materials[slot];
                    }
                    if (!materialId)
                        return Invalid("Scene mesh requires cooked material slots or an explicit override; recook this asset");
                    if (!materials.contains(materialId)) {
                        const auto resolved = ResolveMaterialData(
                            materialId, info, RenderVertexMask(result->payloads.front()->mesh->streams, result->payloads.front()->mesh->attributes),
                            skeletal);
                        if (const auto *error = std::get_if<RendererError>(&resolved))
                            return *error;
                        const auto *ready = std::get_if<std::shared_ptr<const SceneMaterialResources>>(&resolved);
                        if (!ready || !*ready)
                            return {};
                        materials.emplace(materialId, (*ready)->material.resource);
                        surfaces[materialId] = (*ready)->surface;
                        for (const auto &dependency : (*ready)->dependencies)
                            if (std::none_of(result->payloads.begin(), result->payloads.end(),
                                             [&](const auto &existing) { return existing->resource == dependency->resource; }))
                                result->payloads.push_back(dependency);
                        result->payloads.emplace_back(*ready, &(*ready)->material);
                    }
                    float uvArea = 0.0F, localSurfaceArea = 0.0F;
                    bool  densityValid = false;
                    if (part < data.subMeshes.size()) {
                        uvArea           = data.subMeshes[part].uvArea;
                        localSurfaceArea = data.subMeshes[part].localSurfaceArea;
                        densityValid     = data.subMeshes[part].densityValid;
                    }
                    result->parts.push_back({.part             = part,
                                             .mesh             = {.resource = meshKey, .bindingRevision = 1},
                                             .material         = {.resource = materials.at(materialId), .bindingRevision = 1},
                                             .surface          = surfaces.at(materialId),
                                             .uvArea           = uvArea,
                                             .localSurfaceArea = localSurfaceArea,
                                             .densityValid     = densityValid});
                }
                uint64_t                                        retainedBytes = 0;
                std::unordered_set<const ShaderStageArtifact *> retainedArtifacts;
                if (!ReserveMesh(*result, retainedBytes, retainedArtifacts))
                    return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene asset CPU payload byte budget exceeded"};
                if (Revision() != loadedRevision)
                    return {};
                cache.emplace(key, CacheEntry<SceneMeshResources>{result, Touch()});
                cachedBytes      = retainedBytes;
                chargedArtifacts = std::move(retainedArtifacts);
                return std::shared_ptr<const SceneMeshResources>(std::move(result));
            }
            SceneImageResult ResolveImage(const Uuid &id, RendererInfo info, SceneImageUsage usage) override
            {
                ResolveScope resolving(*this);
                Refresh();
                const auto key = std::tuple{id, info.backend, info.deviceEpoch, usage};
                if (const auto found = imageCache.find(key); found != imageCache.end()) {
                    return found->second;
                }
                if (imageCache.size() >= MAX_RESOURCE_ENTRIES) {
                    return RendererError{.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Environment asset cache budget exceeded"};
                }
                const auto asset = Load(id);
                if (!asset || !(asset->GetType() == AssetTraits<Texture>::ASSET_TYPE)) {
                    return LoadFailure(id, "Environment image asset type mismatch or missing asset");
                }
                if (asset->GetStatus() == AssetBase::Status::FAILED) {
                    return Invalid("Environment image asset load failed");
                }
                if (!asset->IsLoaded()) {
                    return {};
                }
                auto converted = ConvertSceneImage(*std::static_pointer_cast<Asset<Texture>>(asset), info, usage);
                if (const auto *error = std::get_if<RendererError>(&converted)) {
                    return *error;
                }
                std::get<RenderResourcePayload>(converted).resource.revision = loadedRevision;
                auto     result = std::make_shared<const RenderResourcePayload>(std::move(std::get<RenderResourcePayload>(converted)));
                uint64_t bytes  = 0;
                std::unordered_set<const ShaderStageArtifact *> artifacts;
                if (!ReservePayload(*result, bytes, artifacts)) {
                    return RendererError{.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene asset CPU byte budget exceeded"};
                }
                if (Revision() != loadedRevision)
                    return {};
                cachedBytes += bytes;
                chargedArtifacts = std::move(artifacts);
                imageCache.emplace(key, result);
                return result;
            }
            std::optional<StreamingTextureSource> DescribeTexture(const Uuid &id, RendererInfo info) override
            {
                if (!TextureStreamingEnabled()) {
                    return {};
                }
                Refresh();
                const auto asset = Load(id);
                if (!asset || !(asset->GetType() == AssetTraits<Texture>::ASSET_TYPE) || asset->GetStatus() == AssetBase::Status::FAILED ||
                    !asset->IsLoaded()) {
                    return {};
                }
                const auto texture   = std::static_pointer_cast<Asset<Texture>>(asset);
                uint64_t   fullBytes = 0;
                if (!StreamableMaterialImage(texture->Data(), fullBytes)) {
                    return {};
                }
                uint32_t fallbackMip   = texture->Data().fallbackMip;
                uint64_t fallbackBytes = texture->Data().fallbackBytes;
                if (fallbackMip >= texture->Data().mipLevels) {
                    fallbackMip   = 0;
                    fallbackBytes = 0;
                }
                if (!fallbackMip || !fallbackBytes) {
                    const auto derived = ChooseFallbackMip(texture->Data(), fullBytes);
                    fallbackMip        = derived ? derived->first : 0;
                    fallbackBytes      = derived ? derived->second : 0;
                }
                StreamingTextureSource result;
                result.texture        = id;
                result.key            = {
                               .product = id, .revision = loadedRevision, .usageVariant = 3, .deviceEpoch = info.deviceEpoch, .residency = ResidencyLevel::FULL};
                result.width          = texture->Data().width;
                result.height         = texture->Data().height;
                result.mipLevels      = texture->Data().mipLevels;
                result.fallbackMip    = fallbackMip;
                result.fullBytes      = fullBytes;
                result.fallbackBytes  = fallbackBytes;
                result.priorityWeight = std::max(0.01F, static_cast<float>(texture->Data().streamingPriority) / 128.0F);
                result.mipBias        = std::isfinite(texture->Data().mipBias) ? texture->Data().mipBias : 0.0F;
                result.alwaysResident = texture->Data().alwaysResident;
                std::weak_ptr<Asset<Texture>> weakTexture = texture;
                result.read = [weakTexture = std::move(weakTexture), info, revision = loadedRevision, fallbackMip = result.fallbackMip](
                                  ResidencyLevel level,
                                  uint64_t expectedRevision) -> std::variant<RendererError, RenderResourcePayload> {
                    if (expectedRevision != revision) {
                        return RendererError{.code = RendererErrorCode::STALE_HANDLE, .message = "Texture streaming source revision changed"};
                    }
                    const auto pinned = weakTexture.lock();
                    if (!pinned) {
                        return RendererError{.code = RendererErrorCode::STALE_HANDLE, .message = "Texture streaming source asset was unloaded"};
                    }
                    if (level == ResidencyLevel::FALLBACK && !fallbackMip) {
                        return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Texture has no fallback residency"};
                    }
                    if (level != ResidencyLevel::FULL && level != ResidencyLevel::FALLBACK) {
                        return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Unsupported texture residency request"};
                    }
                    auto converted = ConvertSceneImage(*pinned, info, SceneImageUsage::MATERIAL, SceneImageResidency{level, fallbackMip});
                    if (const auto *error = std::get_if<RendererError>(&converted)) {
                        return *error;
                    }
                    auto payload               = std::move(std::get<RenderResourcePayload>(converted));
                    payload.resource.revision  = revision;
                    payload.resource.residency = level;
                    return payload;
                };
                return result;
            }
            uint64_t LoadedRevision() const override
            {
                return loadedRevision;
            }

        private:
            uint64_t Touch()
            {
                if (useClock == std::numeric_limits<uint64_t>::max()) {
                    std::vector<uint64_t *> uses;
                    for (auto &[key, entry] : cache)
                        uses.push_back(&entry.used);
                    for (auto &[key, entry] : materialCache)
                        uses.push_back(&entry.used);
                    std::sort(uses.begin(), uses.end(), [](const auto *a, const auto *b) { return *a < *b; });
                    useClock = 0;
                    for (auto *use : uses)
                        *use = ++useClock;
                }
                return ++useClock;
            }
            template <typename Map>
            void EvictLeastUsed(Map &entries)
            {
                const auto oldest =
                    std::min_element(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.second.used < b.second.used; });
                entries.erase(oldest);
                pruneAssets = true;
                PruneUnusedMeshPayloads();
                RecountPayloads();
            }
            bool EvictOldest()
            {
                const auto older    = [](const auto &a, const auto &b) { return a.second.used < b.second.used; };
                const auto mesh     = std::min_element(cache.begin(), cache.end(), older);
                const auto material = std::min_element(materialCache.begin(), materialCache.end(), older);
                if (mesh == cache.end() && material == materialCache.end())
                    return false;
                if (material == materialCache.end() || (mesh != cache.end() && mesh->second.used <= material->second.used))
                    cache.erase(mesh);
                else
                    materialCache.erase(material);
                pruneAssets = true;
                PruneUnusedMeshPayloads();
                RecountPayloads();
                return true;
            }
            void PruneUnusedMeshPayloads()
            {
                std::unordered_set<const RenderResourcePayload *> retained;
                for (const auto &[key, entry] : cache)
                    for (const auto &payload : entry.value->payloads)
                        retained.insert(payload.get());
                for (const auto &[key, entry] : skeletalCache)
                    for (const auto &payload : entry->geometry->payloads)
                        retained.insert(payload.get());
                // Nested material resolution may evict tuples before the current mesh is installed.
                const auto removed = std::erase_if(meshPayloads, [&](const auto &entry) {
                    return !retained.contains(entry.second.get()) &&
                           std::find(resolvingGeometry.begin(), resolvingGeometry.end(), std::get<0>(entry.first)) == resolvingGeometry.end();
                });
                pruneAssets |= removed != 0;
            }
            template <typename F>
            void VisitPayloads(F &&visit) const
            {
                for (const auto &[key, payload] : meshPayloads)
                    visit(*payload);
                for (const auto &[key, payload] : imageCache)
                    visit(*payload);
                for (const auto &[key, entry] : materialCache) {
                    visit(entry.value->material);
                    for (const auto &payload : entry.value->dependencies)
                        visit(*payload);
                }
                for (const auto &[key, entry] : cache)
                    for (const auto &payload : entry.value->payloads)
                        visit(*payload);
                for (const auto &[key, entry] : skeletalCache)
                    for (const auto &payload : entry->geometry->payloads)
                        visit(*payload);
            }
            void
            MeasurePayloads(const SceneMeshResources *candidate, uint64_t &bytes, std::unordered_set<const ShaderStageArtifact *> &artifacts) const
            {
                bytes = 0;
                artifacts.clear();
                std::unordered_set<const RenderResourcePayload *> counted;
                const auto                                        add = [&](const auto &payload) {
                    if (!counted.insert(&payload).second)
                        return;
                    const auto size = RenderResourceCpuBytes(payload, &artifacts);
                    bytes           = size > UINT64_MAX - bytes ? UINT64_MAX : bytes + size;
                };
                VisitPayloads(add);
                if (candidate)
                    for (const auto &payload : candidate->payloads)
                        add(*payload);
            }
            void RecountPayloads()
            {
                MeasurePayloads(nullptr, cachedBytes, chargedArtifacts);
            }
            bool ReserveMesh(const SceneMeshResources &candidate, uint64_t &bytes, std::unordered_set<const ShaderStageArtifact *> &artifacts)
            {
                do {
                    MeasurePayloads(&candidate, bytes, artifacts);
                    if (bytes <= MAX_CACHED_PAYLOAD_BYTES)
                        return true;
                } while (EvictOldest());
                return false;
            }
            bool ReservePayload(const RenderResourcePayload &payload, uint64_t &bytes, std::unordered_set<const ShaderStageArtifact *> &artifacts)
            {
                do {
                    artifacts = chargedArtifacts;
                    bytes     = RenderResourceCpuBytes(payload, &artifacts);
                    if (cachedBytes <= MAX_CACHED_PAYLOAD_BYTES && bytes <= MAX_CACHED_PAYLOAD_BYTES - cachedBytes)
                        return true;
                } while (EvictOldest());
                return false;
            }
            void PruneAssets()
            {
                // Cache eviction releases only its own references; snapshots, uploads and frames retain their payloads.
                std::set<Uuid>    retained;
                std::vector<Uuid> pending;
                const auto        keep = [&](const Uuid &id) {
                    if (assets.contains(id) && retained.insert(id).second)
                        pending.push_back(id);
                };
                VisitPayloads([&](const auto &payload) {
                    keep(payload.resource.product);
                    if (payload.material) {
                        for (const auto &technique : payload.material->techniques) {
                            for (const auto &image : technique.parameters.images) {
                                keep(image.resource.product);
                            }
                        }
                    }
                });
                for (const auto &[key, entry] : skeletalCache) {
                    keep(std::get<2>(key));
                    keep(std::get<3>(key));
                }
                while (!pending.empty()) {
                    const auto id = pending.back();
                    pending.pop_back();
                    const auto &asset = assets.at(id);
                    for (const auto &dependency : asset->GetDependencies())
                        keep(dependency);
                    if (!asset->IsLoaded())
                        continue;
                    if (asset->GetType() == AssetTraits<MaterialInstance>::ASSET_TYPE)
                        keep(std::static_pointer_cast<Asset<MaterialInstance>>(asset)->Data().material);
                    else if (asset->GetType() == AssetTraits<Mesh>::ASSET_TYPE)
                        for (const auto &material : std::static_pointer_cast<Asset<Mesh>>(asset)->Data().materials)
                            keep(material);
                }
                std::erase_if(assets, [&](const auto &entry) {
                    if (retained.contains(entry.first))
                        return false;
                    watches.erase(entry.first);
                    bounds.erase(entry.first);
                    return true;
                });
                pruneAssets = false;
            }
            RendererError LoadFailure(const Uuid &id, const char *message) const
            {
                if (!assets.contains(id) && assets.size() >= MAX_SCENE_ASSETS)
                    return {RendererErrorCode::OUT_OF_MEMORY, "Scene asset cache budget exceeded"};
                return Invalid(message);
            }
            AssetPtr Load(const Uuid &id)
            {
                if (const auto found = assets.find(id); found != assets.end()) {
                    return found->second;
                }
                if (assets.size() >= MAX_SCENE_ASSETS)
                    return {};
                auto result = loader(id);
                if (result) {
                    assets.emplace(id, result);
                    if (!watches.contains(id))
                        watches.emplace(id, std::make_unique<AssetWatch>(id, *this));
                }
                return result;
            }
            static std::variant<RendererError, ShaderDataValue> TypedProperty(const MaterialPropertyData &property)
            {
                return std::visit(
                    [&](const auto &value) -> std::variant<RendererError, ShaderDataValue> {
                        using T = std::decay_t<decltype(value)>;
                        if constexpr (ShaderDataTypeOf<T>() == ShaderDataType::UNKNOWN) {
                            return RendererError{.code    = RendererErrorCode::UNSUPPORTED,
                                                 .message = "Material property type is not supported for shader data"};
                        } else {
                            auto        data = MakeShaderData(value);
                            std::string error;
                            if (!ValidateShaderData(data, error))
                                return Invalid(std::move(error));
                            if constexpr (!std::is_integral_v<T>) {
                                for (size_t i = 0; i < data.bytes.size(); i += sizeof(float)) {
                                    float component;
                                    std::memcpy(&component, data.bytes.data() + i, sizeof(component));
                                    if (!std::isfinite(component))
                                        return Invalid("Material shader data must be finite");
                                }
                            }
                            return data;
                        }
                    },
                    property.value);
            }
            static std::optional<ShaderTarget> Target(API backend)
            {
                switch (backend) {
                case API::VULKAN: return ShaderTarget::SPIRV;
                case API::DX12: return ShaderTarget::DXIL;
                case API::METAL: return ShaderTarget::MSL;
                default: return {};
                }
            }
            const GlobalVariantLayout &PipelineLayout()
            {
                if (!pipelineLayoutReady) {
                    pipelineLayoutReady = (shaders.mode == ShaderResourceMode::PRODUCTS && shaders.products)
                                              ? pipelineLayout.LoadPublished(*shaders.products, &pipelineError)
                                              : pipelineLayout.Load(*shaders.sources, "aurora/config/pipeline_variants.slang", &pipelineError);
                }
                return pipelineLayout;
            }
            std::variant<RendererError, ShaderTechniqueVariant> ResolveTechniqueVariant(const ShaderTechnique                &technique,
                                                                                        API                                   backend,
                                                                                        VertexSemanticMask                    mask,
                                                                                        const ShaderVariant                  &pipelineValues,
                                                                                        std::span<const MaterialPropertyData> properties)
            {
                const auto target = Target(backend);
                if (!target) {
                    return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Technique backend is unsupported"};
                }
                const auto          resolveMode = shaders.mode == ShaderResourceMode::PRODUCTS ? ShaderResolveMode::PRODUCTS : ShaderResolveMode::DEVELOPMENT;
                ShaderResolver      resolver(shaders.products.Get(), nullptr, *shaders.sources, 0, 0, resolveMode, {},
                                        resolveMode == ShaderResolveMode::DEVELOPMENT ? shaders.localCache : nullptr);
                ShaderVariantSchema schema;
                uint64_t            schemaFp = 0;
                std::string         error;
                if (!resolver.ResolveSchema(technique.vertex.relativePath, static_cast<uint32_t>(*target), schema, schemaFp, &error)) {
                    return Invalid(error);
                }
                schema = SelectVariantDomain(schema, false);
                ShaderVariantSchema fragment;
                if (!resolver.ResolveSchema(technique.fragment.relativePath, static_cast<uint32_t>(*target), fragment, schemaFp, &error))
                    return Invalid(error);
                if (!MergeStageVariantSchemas(schema, SelectVariantDomain(fragment, false), schema, error))
                    return Invalid(error);
                ShaderVariant localValues = technique.variant;
                if (!AppendMaterialShaderOptions(schema, properties, localValues, error))
                    return Invalid(error);
                ShaderVariantInputs inputs;
                inputs.global         = &PipelineLayout();
                inputs.schema         = &schema;
                inputs.vertexMask     = mask;
                inputs.pipelineValues = &pipelineValues;
                inputs.shaderValues   = &localValues;
                ShaderVariantInfo info;
                if (!BuildShaderVariant(inputs, info, &error)) {
                    return Invalid(error);
                }
                ShaderTechniqueVariant result;
                result.macros         = std::move(info.values);
                result.vertexFeatures = inputs.vertexMask;
                result.variantHash    = info.variantHash;
                result.key            = info.key;
                result.dump           = result.macros.ToString();
                result.schema         = MergeVariantSchemas(schema, &PipelineLayout().schema);
                return result;
            }
            static uint64_t LayoutFingerprint(const ShaderReflection &reflection, uint64_t seed)
            {
                auto mix = [](uint64_t hash, uint64_t value) {
                    hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
                    return hash;
                };
                for (const auto &input : reflection.vertexInputs) {
                    uint64_t value = static_cast<uint64_t>(input.location) << 32 | static_cast<uint64_t>(input.components) << 8 |
                                     static_cast<uint64_t>(input.scalarType);
                    for (const unsigned char c : input.semantic) {
                        value = mix(value, c);
                    }
                    seed = mix(seed, value);
                }
                for (const auto &resource : reflection.resources) {
                    seed = mix(seed, static_cast<uint64_t>(resource.type) << 48 | static_cast<uint64_t>(resource.set) << 32 |
                                         static_cast<uint64_t>(resource.binding));
                }
                return seed;
            }
            std::optional<RendererError> BindMaterialParameters(std::span<const MaterialPropertyData>                      properties,
                                                                RenderMaterialTechnique                                   &technique,
                                                                RendererInfo                                               info,
                                                                std::vector<std::shared_ptr<const RenderResourcePayload>> &images,
                                                                bool                                                      &pending)
            {
                auto &program = technique.program;
                program.parameterAliases.clear();
                technique.parameters.set = GetSceneMaterialResourceSet();
                ShaderParameterTable table;
                std::string          error;
                if (!BuildShaderParameterTable(program.reflection, 1, program.parameterAliases, table, error))
                    return Invalid(std::move(error));
                for (const auto &propertyValue : properties) {
                    const auto           *property = &propertyValue;
                    const Name            name(property->name.c_str());
                    ShaderParameterHandle handle;
                    const auto            status = table.Resolve(name, GetSceneMaterialResourceSet(), handle);
                    if (status == ShaderParameterLookup::UNKNOWN)
                        continue;
                    if (status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE)
                        return Invalid("Material key is ambiguous or stale: " + property->name);
                    const ShaderParameterEntry *entry = nullptr;
                    table.Resolve(handle, entry);
                    if (!entry)
                        return Invalid("Material parameter table entry is unavailable");
                    const auto declaration = std::ranges::find_if(program.reflection.declarations, [&](const auto &resource) {
                        return resource.set == entry->set && resource.binding == entry->binding;
                    });
                    if (declaration == program.reflection.declarations.end())
                        return Invalid("Material parameter has no logical declaration");
                    if (property->type == MaterialPropertyType::SAMPLER) {
                        const auto *sampler = std::get_if<Sampler::Descriptor>(&property->value);
                        if (!sampler || entry->kind != ShaderParameterKind::RESOURCE || entry->resourceType != ShaderResourceType::SAMPLER ||
                            declaration->count != 1 || declaration->descriptorArray || declaration->sampler != ShaderSamplerType::REGULAR)
                            return Invalid("Material sampler alias has an incompatible target");
                        technique.parameters.samplers.push_back({name, *sampler});
                    } else if (IsTextureProperty(property->type)) {
                        if (property->type != MaterialPropertyType::TEXTURE2D || entry->kind != ShaderParameterKind::RESOURCE ||
                            entry->resourceType != ShaderResourceType::SAMPLED_IMAGE || declaration->count != 1 || declaration->descriptorArray ||
                            declaration->texture.dimension != ShaderTextureDimension::D2 || declaration->texture.arrayed ||
                            declaration->texture.multisampled || declaration->texture.scalarType != ShaderScalarType::FLOAT ||
                            declaration->texture.components != 4)
                            return RendererError{.code    = RendererErrorCode::UNSUPPORTED,
                                                 .message = "Material images currently require ordinary 2D sampled textures"};
                        const bool  required = std::ranges::any_of(technique.variants, [&](const auto &variant) {
                            return std::ranges::any_of(variant.program.reflection.resources, [&](const auto &resource) {
                                return resource.set == entry->set && resource.binding == entry->binding;
                            });
                        });
                        const auto *id       = std::get_if<Uuid>(&property->value);
                        if (!id)
                            return Invalid("Material texture value has the wrong type");
                        if (!required)
                            continue;
                        if (!*id)
                            return Invalid("Active material texture asset is missing");
                        const auto imageAsset = Load(*id);
                        if (!imageAsset)
                            return LoadFailure(*id, "Active material texture asset is unavailable");
                        if (imageAsset->GetType() != AssetTraits<Texture>::ASSET_TYPE)
                            return Invalid("Active material texture asset has the wrong type");
                        if (imageAsset->GetStatus() == AssetBase::Status::FAILED)
                            return Invalid("Active material texture asset failed to load");
                        if (!imageAsset->IsLoaded()) {
                            pending = true;
                            return {};
                        }
                        if (imageAsset->GetUuid() != *id)
                            return Invalid("Material image loader returned a different asset identity");
                        const auto texture   = std::static_pointer_cast<Asset<Texture>>(imageAsset);
                        uint64_t   fullBytes = 0;
                        if (StreamableMaterialImage(texture->Data(), fullBytes)) {
                            technique.parameters.images.push_back({name, RenderResourceKey{.product      = *id,
                                                                                           .revision     = loadedRevision,
                                                                                           .usageVariant = 3,
                                                                                           .deviceEpoch  = info.deviceEpoch,
                                                                                           .residency    = ResidencyLevel::FULL}});
                            continue;
                        }
                        const auto resolved = ResolveImage(*id, info, SceneImageUsage::MATERIAL);
                        if (const auto *error = std::get_if<RendererError>(&resolved))
                            return *error;
                        const auto *ready = std::get_if<std::shared_ptr<const RenderResourcePayload>>(&resolved);
                        if (!ready || !*ready) {
                            pending = true;
                            return {};
                        }
                        technique.parameters.images.push_back({name, (*ready)->resource});
                        if (std::none_of(images.begin(), images.end(), [&](const auto &existing) { return existing == *ready; }))
                            images.push_back(*ready);
                    } else {
                        auto value = TypedProperty(*property);
                        if (const auto *failure = std::get_if<RendererError>(&value))
                            return *failure;
                        auto &data = std::get<ShaderDataValue>(value);
                        if (entry->kind != ShaderParameterKind::FIELD || entry->dataType != data.type || entry->arrayCount != data.count)
                            return Invalid("Material data alias has an incompatible semantic type or array count");
                        technique.parameters.values.push_back({name, std::move(data)});
                    }
                }
                if (!ValidateRenderMaterialParameters(program, technique.parameters, info.deviceEpoch, error))
                    return Invalid(std::move(error));
                return {};
            }
            using CompiledProgram = std::variant<RendererError, RenderTechniqueData>;
            using ProgramKey      = std::tuple<API, std::string, std::string, std::string, std::string, uint64_t, std::string>;
            struct ProgramJob {
                CompiledProgram  result;
                std::atomic_bool ready{false};
            };
            struct ProgramInput {
                ShaderResources                            shaders;
                std::shared_ptr<const ShaderCompilerLease> compiler;
                API                                        backend;
                ShaderTechnique                            technique;
                ShaderTechniqueVariant                     variant;
                std::weak_ptr<ProgramJob>                  destination;
            };
            std::optional<CompiledProgram> PollProgram(API backend, const ShaderTechnique &technique, const ShaderTechniqueVariant &variant)
            {
                if (!compilerPool)
                    return CompileShaderTechnique(shaders, backend, technique, &variant);

                const ProgramKey key{backend,
                                     technique.vertex.relativePath,
                                     technique.vertex.entry,
                                     technique.fragment.relativePath,
                                     technique.fragment.entry,
                                     variant.vertexFeatures.mask,
                                     variant.dump};
                if (const auto it = programs.find(key); it != programs.end()) {
                    if (it->second->ready.load(std::memory_order_acquire))
                        return it->second->result;
                    return {};
                }
                if (programs.size() >= MAX_PROGRAM_ENTRIES)
                    return RendererError{RendererErrorCode::OUT_OF_MEMORY, "Scene material program cache capacity exceeded"};
                const bool productsOnly = shaders.mode == ShaderResourceMode::PRODUCTS;
                const auto compiler     = productsOnly ? nullptr : ShaderCompilerFactory::Get().Acquire();
                if (!productsOnly && !compiler)
                    return Invalid("Asynchronous scene materials require an owned shader compiler");
                const std::array roots{technique.vertex.relativePath, technique.fragment.relativePath};
                ShaderResources  workerShaders = shaders;
                workerShaders.sources          = shaders.sources->SnapshotProgram(roots);
                auto job                       = std::make_shared<ProgramJob>();
                auto input = std::make_shared<ProgramInput>(ProgramInput{std::move(workerShaders), compiler, backend, technique, variant, job});
                programs.emplace(key, job);
                compilerPool->Schedule([input = std::move(input)](ThreadContext &) {
                    // Invalidation drops queued results; a running worker owns all its compile inputs.
                    if (const auto destination = input->destination.lock()) {
                        destination->result =
                            CompileShaderTechnique(input->shaders, input->backend, input->technique, &input->variant, input->compiler);
                        destination->ready.store(true, std::memory_order_release);
                    }
                });
                return {};
            }
            std::variant<RendererError, RenderResourcePayload> MaterialPayload(const Uuid                                                &id,
                                                                               const MaterialAssetData                                   *data,
                                                                               RendererInfo                                               info,
                                                                               bool                                                       skeletal,
                                                                               VertexSemanticMask                                         vertexMask,
                                                                               std::vector<std::shared_ptr<const RenderResourcePayload>> &images,
                                                                               bool                                                      &pending)
            {
                if (!data)
                    return Invalid("Material asset data is unavailable");
                std::string validation;
                if (!ValidateMaterialAssetData(*data, validation))
                    return Invalid(std::move(validation));
                std::set<std::string> properties;
                std::set<std::string> tags;
                for (const auto &property : data->properties) {
                    if (property.name.empty() || !properties.insert(property.name).second) {
                        return Invalid("Material properties require unique names");
                    }
                }
                RenderResourcePayload result;
                result.format     = Name("runtime-material");
                auto    &material = result.material.emplace();
                uint64_t layoutFp = HashMixU64(0xcbf29ce484222325ull, vertexMask.mask);
                PipelineLayout();
                if (!pipelineLayoutReady)
                    return Invalid(pipelineError);
                const auto pipelineVariants = ScenePipelineRequests(PipelineLayout().schema);
                if (pipelineVariants.empty()) {
                    return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Pipeline variant space exceeds the supported budget"};
                }
                for (const auto &authored : data->techniques) {
                    if (authored.tag.empty() || !tags.insert(authored.tag).second || !authored.program.compute.relativePath.empty()) {
                        return Invalid("Scene material requires unique Tags and graphics techniques");
                    }
                    RenderMaterialTechnique technique;
                    technique.tag = Name(authored.tag.c_str());
                    for (const auto &pipelineValues : pipelineVariants) {
                        const auto variant = ResolveTechniqueVariant(authored.program, info.backend, vertexMask, pipelineValues, data->properties);
                        if (const auto *error = std::get_if<RendererError>(&variant)) {
                            return *error;
                        }
                        const auto &resolved = std::get<ShaderTechniqueVariant>(variant);
                        auto        compiled = PollProgram(info.backend, authored.program, resolved);
                        if (!compiled) {
                            pending = true;
                            return RenderResourcePayload{};
                        }
                        if (const auto *error = std::get_if<RendererError>(&*compiled)) {
                            return *error;
                        }
                        auto program = std::get<RenderTechniqueData>(std::move(*compiled));
                        if (!MatchesSceneSkinningPalette(program.reflection, skeletal)) {
                            return RendererError{RendererErrorCode::UNSUPPORTED,
                                                 "Material technique does not match the component SkinningBatch palette contract: " + authored.tag};
                        }
                        const auto &state  = authored.renderState;
                        const auto &raster = state.rasterState;
                        if (state.alphaToCoverage || state.depthStencil.stencilTest || state.depthStencil.minDepth != 0 ||
                            state.depthStencil.maxDepth != 1 || raster.depthClampEnable || raster.rasterizerDiscardEnable || raster.depthBiasEnable ||
                            raster.depthClipEnable || raster.lineWidth != 1 || raster.cullMode != CullModeFlagBits::NONE ||
                            raster.polygonMode != PolygonMode::FILL) {
                            return RendererError{.code    = RendererErrorCode::UNSUPPORTED,
                                                 .message = "Scene material raster/stencil state is unsupported"};
                        }
                        program.depth = {.test    = bool(state.depthStencil.depthTest),
                                         .write   = bool(state.depthStencil.depthWrite),
                                         .compare = state.depthStencil.compareOp};
                        if (state.blendStates.size() > 1) {
                            return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Scene material has multiple blend targets"};
                        }
                        if (!state.blendStates.empty()) {
                            program.blend = state.blendStates.front();
                        }
                        ShaderVariant pipeline;
                        for (const auto &entry : resolved.macros.entries)
                            if (const auto *definition = PipelineLayout().schema.FindEntry(entry.key);
                                definition && entry.value != definition->defaultValue)
                                pipeline.entries.push_back(entry);
                        technique.variants.push_back(
                            {.program = std::move(program), .pipeline = std::move(pipeline), .skinned = skeletal, .vertexMask = vertexMask.mask});
                    }
                    technique.program = technique.variants.front().program;
                    MaterialSchema generated;
                    if (!BuildMaterialSchema(technique.program.reflection, technique.program.variantSchema, generated, validation) ||
                        !MergeMaterialSchemas(generated, material.schema, validation))
                        return Invalid(validation);
                    for (auto &variant : technique.variants) {
                        if (RenderMaterialInterfaceFingerprint(variant.program, GetSceneMaterialResourceSet()) !=
                            RenderMaterialInterfaceFingerprint(technique.program, GetSceneMaterialResourceSet()))
                            return Invalid("Material declaration changes across Pipeline or Vertex variants");
                    }
                    layoutFp = LayoutFingerprint(technique.program.reflection, layoutFp);
                    material.techniques.push_back(std::move(technique));
                }
                std::map<std::string, std::string> migratedNames;
                for (size_t i = 0; i < data->techniques.size(); ++i) {
                    const auto          &authored = data->techniques[i];
                    ShaderParameterTable table;
                    if (!BuildShaderParameterTable(material.techniques[i].program.reflection, 1, {}, table, validation))
                        return Invalid(validation);
                    for (const auto &alias : authored.aliases) {
                        ShaderParameterHandle handle;
                        const auto            status = table.Resolve(Name(alias.target.c_str()), 2, handle);
                        if (!properties.contains(alias.alias) ||
                            (status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE))
                            return Invalid("Legacy material alias requires an existing value and exact Group 2 key: " + alias.alias);
                        const auto [found, inserted] = migratedNames.emplace(alias.alias, alias.target);
                        if (!inserted && found->second != alias.target)
                            return Invalid("Material legacy aliases disagree: " + alias.alias);
                    }
                }
                std::vector<MaterialPropertyData> canonical;
                std::set<std::string>             canonicalNames;
                for (const auto &property : data->properties) {
                    auto value = property;
                    if (const auto found = migratedNames.find(value.name); found != migratedNames.end())
                        value.name = found->second;
                    const auto key = std::ranges::find(material.schema.keys, value.name, &MaterialKey::name);
                    if (key == material.schema.keys.end() || !canonicalNames.insert(value.name).second)
                        return Invalid("Material value has an unknown or conflicting canonical key: " + value.name);
                    if (key->kind != MaterialKeyKind::OPTION)
                        canonical.push_back(std::move(value));
                }
                for (size_t i = 0; i < material.techniques.size(); ++i) {
                    auto &technique = material.techniques[i];
                    if (const auto error = BindMaterialParameters(canonical, technique, info, images, pending))
                        return *error;
                    if (pending)
                        return RenderResourcePayload{};
                    for (const auto &variant : technique.variants)
                        if (!ValidateRenderMaterialParameters(variant.program, technique.parameters, info.deviceEpoch, validation))
                            return Invalid(validation);
                }
                // usageVariant is the layout-compatible family, not a program alias.
                result.resource = {
                    .product = id, .revision = loadedRevision, .usageVariant = layoutFp == 0 ? 1ull : layoutFp, .deviceEpoch = info.deviceEpoch};
                return result;
            }
            ShaderResources                                                                                            shaders;
            std::function<AssetPtr(const Uuid &)>                                                                      loader;
            std::map<Uuid, AssetPtr>                                                                                   assets;
            std::map<std::tuple<Uuid, Uuid, API, uint64_t, bool>, CacheEntry<SceneMeshResources>>                      cache;
            std::map<std::tuple<Uuid, Uuid, Uuid, Uuid, API, uint64_t>, std::shared_ptr<const SceneSkeletalResources>> skeletalCache;
            std::map<std::tuple<Uuid, API, uint64_t, uint16_t, bool>, CacheEntry<SceneMaterialResources>>              materialCache;
            std::vector<Uuid>                                                                                          resolvingGeometry;
            std::map<std::tuple<Uuid, API, uint64_t, bool>, std::shared_ptr<const RenderResourcePayload>>              meshPayloads;
            std::unordered_set<const ShaderStageArtifact *>                                                            chargedArtifacts;
            SkinBindingCache                                                                                           skinBindings;
            std::map<std::tuple<Uuid, API, uint64_t, SceneImageUsage>, std::shared_ptr<const RenderResourcePayload>>   imageCache;
            std::atomic<uint64_t>                                                                                      revision{1};
            std::atomic<uint64_t>                                                                                      watchedSerial{0};
            std::mutex                                                                                                 watchMutex;
            std::unordered_set<Uuid>                                                                                   watchedDirty;
            uint64_t                                                                                                   lastManualRevision = 1;
            uint64_t                                                                                                   lastProductSerial  = AssetManager::Get()->GetProductChangeSerial();
            uint64_t                                                                                                   loadedRevision     = 1 + lastProductSerial;
            std::map<Uuid, std::optional<AABB>>                                                                        bounds;
            std::map<Uuid, std::unique_ptr<AssetWatch>>                                                                watches;
            uint64_t                                                                                                   cachedBytes  = 0;
            uint64_t                                                                                                   useClock     = 0;
            uint32_t                                                                                                   resolveDepth = 0;
            bool                                                                                                       pruneAssets  = false;
            std::shared_ptr<const SceneMaterialCapabilitySource>                                                       capabilities;
            GlobalVariantLayout                                                                                        pipelineLayout;
            bool                                                                                                       pipelineLayoutReady = false;
            std::string                                                                                                pipelineError;
            std::map<ProgramKey, std::shared_ptr<ProgramJob>>                                                          programs;
            std::unique_ptr<ThreadPool>                                                                                compilerPool;
        };
    } // namespace
    std::shared_ptr<ISceneResourceSource> CreateSceneAssetSource(ShaderResources                                      shaders,
                                                                 std::function<AssetPtr(const Uuid &)>                loader,
                                                                 std::shared_ptr<const SceneMaterialCapabilitySource> capabilities,
                                                                 SceneMaterialCompilation                             compilation)
    {
        if (!shaders.sources) {
            shaders.sources = std::make_shared<ShaderFileSystem>();
        }
        if (!loader) {
            loader = [](const Uuid &id) { return AssetManager::Get()->LoadAsset(id); };
        }
        return std::make_shared<SceneAssetSource>(std::move(shaders), std::move(loader), std::move(capabilities), compilation);
    }
    std::shared_ptr<ISceneResourceSource> CreateSceneAssetSource(std::shared_ptr<ShaderFileSystem>                    files,
                                                                 std::function<AssetPtr(const Uuid &)>                loader,
                                                                 FileSystemPtr                                        products,
                                                                 std::shared_ptr<const SceneMaterialCapabilitySource> capabilities,
                                                                 SceneMaterialCompilation                             compilation)
    {
        ShaderResources shaders;
        shaders.mode     = products ? ShaderResourceMode::PRODUCTS : ShaderResourceMode::DEVELOPMENT;
        shaders.sources  = std::move(files);
        shaders.products = std::move(products);
        return CreateSceneAssetSource(std::move(shaders), std::move(loader), std::move(capabilities), compilation);
    }
} // namespace sky::aurora
