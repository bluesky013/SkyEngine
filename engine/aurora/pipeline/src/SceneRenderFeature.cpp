//
// Created on 2026/10/20.
//

#include <aurora/pipeline/SceneRenderFeature.h>

#include "GlobalBlock.h"
#include "MaterialBlock.h"
#include "OpaquePass.h"
#include "SceneBatch.h"
#include "SceneBloomRenderer.h"
#include "SceneEnvironmentPass.h"
#include "SceneEnvironmentRenderer.h"
#include "SceneGiRenderer.h"
#include "SceneHighlightRenderer.h"
#include "SceneLightingPass.h"
#include "SceneMaterialBindings.h"
#include "SceneSurfaceBatch.h"
#include "SceneTransparentRenderer.h"
#include "SceneTsaaRenderer.h"
#include "ShadowPass.h"
#include "SkinningBatch.h"
#include "ToneMapPass.h"
#include "TransparentPass.h"
#include <algorithm>
#include <aurora/pipeline/GlobalVariantLayout.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/renderer/RenderCommands.h>
#include <aurora/rhi/Device.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderTechnique.h>
#include <bit>
#include <cmath>
#include <core/platform/Platform.h>
#include <core/profile/Profiler.h>
#include <cstring>
#include <limits>
#include <list>
#include <set>
#include <tuple>
#include <unordered_map>

namespace sky::aurora {
    namespace {
        ShaderReflection BuildMaterialReflection(const Shader &shader)
        {
            ShaderReflection material        = shader.GetReflection();
            const auto       outsideMaterial = [](const auto &value) { return value.set != shared::MaterialBlockBindings::gMaterial.set; };
            std::erase_if(material.resources, outsideMaterial);
            std::erase_if(material.declarations, outsideMaterial);
            std::erase_if(material.blocks, outsideMaterial);
            std::erase_if(material.declaredBlocks, outsideMaterial);
            std::erase_if(material.nativeBindings, outsideMaterial);
            for (const auto &declaration : material.declarations) {
                const auto present = std::ranges::any_of(
                    material.resources, [&](const auto &resource) { return resource.set == declaration.set && resource.binding == declaration.binding; });
                if (!present)
                    material.resources.push_back(declaration);
            }
            return material;
        }
        std::optional<FrameError> ValidateMaterialParameters(const Shader &shader, const RenderMaterialParameters &parameters)
        {
            if (parameters.set != shared::MaterialBlockBindings::gMaterial.set &&
                (!parameters.values.empty() || !parameters.images.empty() || !parameters.samplers.empty()))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material parameters must belong to the Material set"};
            const auto add = [&](Name name) -> std::optional<FrameError> {
                ShaderParameterHandle handle;
                const auto            status = shader.GetParameterTable().Resolve(name, shared::MaterialBlockBindings::gMaterial.set, handle);
                if (status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material parameter is unknown or ambiguous: " + std::string(name.GetStr())};
                const ShaderParameterEntry *entry = nullptr;
                shader.GetParameterTable().Resolve(handle, entry);
                if (!entry)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material parameter handle is stale"};
                return {};
            };
            for (const auto &value : parameters.values)
                if (const auto error = add(value.name))
                    return *error;
            for (const auto &image : parameters.images)
                if (const auto error = add(image.name))
                    return *error;
            for (const auto &sampler : parameters.samplers)
                if (const auto error = add(sampler.name))
                    return *error;
            return {};
        }
    } // namespace

    const ShaderReflection *SceneMaterialReflectionCache::FindOrBuild(const ShaderPtr &shader, uint64_t deviceEpoch)
    {
        const auto *device = shader->GetDevice();
        if (owner != device || epoch != deviceEpoch) {
            Clear();
            owner = device;
            epoch = deviceEpoch;
        }
        const Key key{shader.Get(), shader->GetParameterTable().generation};
        if (const auto found = entries.find(key); found != entries.end())
            return &found->second.reflection;
        if (entries.size() >= kMaxEntries)
            entries.clear();
        const auto [inserted, _] = entries.emplace(key, Entry{shader, BuildMaterialReflection(*shader)});
        return &inserted->second.reflection;
    }

    std::variant<FrameError, ShaderReflection> SceneMaterialSchema(const Shader &shader, const RenderMaterialParameters &parameters)
    {
        if (const auto error = ValidateMaterialParameters(shader, parameters))
            return *error;
        return BuildMaterialReflection(shader);
    }

    std::variant<FrameError, const ShaderReflection *>
    SceneMaterialSchemaRef(const ShaderPtr &shader, const RenderMaterialParameters &parameters, SceneMaterialReflectionCache &cache, uint64_t deviceEpoch)
    {
        if (const auto error = ValidateMaterialParameters(*shader, parameters))
            return *error;
        return cache.FindOrBuild(shader, deviceEpoch);
    }
    FrameOperationResult
    BindSceneMaterial(FrameGraphBuildContext &context, const RenderMaterialParameters &parameters, PassResourceBindings &bindings)
    {
        for (const auto &value : parameters.values)
            if (const auto result = bindings.Data(value.name, value.value); std::holds_alternative<FrameError>(result))
                return result;
        for (const auto &value : parameters.images) {
            const auto image = context.ResolveImage(value.resource);
            if (!image)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material image version is not available in this graph"};
            if (const auto result = bindings.Image(value.name, *image); std::holds_alternative<FrameError>(result))
                return result;
        }
        for (const auto &value : parameters.samplers) {
            auto sampler = context.CreateSampler(value.descriptor);
            if (const auto *error = std::get_if<FrameError>(&sampler))
                return *error;
            if (const auto result = bindings.Sampler(value.name, std::get<SamplerPtr>(std::move(sampler)));
                std::holds_alternative<FrameError>(result))
                return result;
        }
        return FrameOperationComplete{};
    }

    namespace {
        bool SameSamplerDescriptor(const Sampler::Descriptor &a, const Sampler::Descriptor &b) noexcept
        {
            const auto bits = [](float v) { return std::bit_cast<uint32_t>(v == 0.f ? 0.f : v); };
            return a.magFilter == b.magFilter && a.minFilter == b.minFilter && a.mipmapMode == b.mipmapMode &&
                   a.addressModeU == b.addressModeU && a.addressModeV == b.addressModeV && a.addressModeW == b.addressModeW &&
                   a.anisotropyEnable == b.anisotropyEnable && bits(a.minLod) == bits(b.minLod) && bits(a.maxLod) == bits(b.maxLod) &&
                   (!a.anisotropyEnable || bits(a.maxAnisotropy) == bits(b.maxAnisotropy));
        }

        std::span<const std::byte> EncodeUniformWithPlan(const UniformUploadPlan   &plan,
                                                         std::span<const std::byte> source,
                                                         std::vector<std::byte>    &scratch)
        {
            SKY_ASSERT(source.size() == plan.sourceSize && (!plan.wholeCopy || plan.targetSize == plan.sourceSize));
            if (plan.wholeCopy)
                return source;
            scratch.assign(plan.targetSize, std::byte{0});
            for (const auto &segment : plan.segments)
                std::memcpy(scratch.data() + segment.target, source.data() + segment.source, segment.size);
            return scratch;
        }

        bool SameMaterialParams(const RenderMaterialParameters &a, const RenderMaterialParameters &b) noexcept
        {
            if (a.set != b.set || a.values.size() != b.values.size() || a.images.size() != b.images.size() ||
                a.samplers.size() != b.samplers.size())
                return false;
            for (size_t i = 0; i < a.values.size(); ++i)
                if (a.values[i].name != b.values[i].name || a.values[i].value != b.values[i].value)
                    return false;
            for (size_t i = 0; i < a.images.size(); ++i)
                if (a.images[i].name != b.images[i].name || a.images[i].resource != b.images[i].resource)
                    return false;
            for (size_t i = 0; i < a.samplers.size(); ++i)
                if (a.samplers[i].name != b.samplers[i].name || !SameSamplerDescriptor(a.samplers[i].descriptor, b.samplers[i].descriptor))
                    return false;
            return true;
        }

        void MixMaterialHash(uint64_t &hash, uint64_t value) noexcept
        {
            hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
        }

        uint64_t HashMaterialBindingKey(const Shader &shader, const RenderMaterialParameters &params) noexcept
        {
            uint64_t hash = 0x517cc1b727220a95ull;
            MixMaterialHash(hash, std::hash<const Shader *>{}(&shader));
            MixMaterialHash(hash, shader.GetParameterTable().generation);
            MixMaterialHash(hash, params.set);
            MixMaterialHash(hash, params.values.size());
            for (const auto &v : params.values) {
                MixMaterialHash(hash, std::hash<std::string_view>{}(v.name.GetStr()));
                MixMaterialHash(hash, static_cast<uint64_t>(v.value.type));
                MixMaterialHash(hash, v.value.count);
                MixMaterialHash(hash, static_cast<uint64_t>(v.value.matrixLayout));
                MixMaterialHash(hash, v.value.bytes.size());
                uint64_t word = 0;
                size_t   off  = 0;
                while (off + sizeof(uint64_t) <= v.value.bytes.size()) {
                    std::memcpy(&word, v.value.bytes.data() + off, sizeof(uint64_t));
                    MixMaterialHash(hash, word);
                    off += sizeof(uint64_t);
                }
                if (off < v.value.bytes.size()) {
                    word = 0;
                    std::memcpy(&word, v.value.bytes.data() + off, v.value.bytes.size() - off);
                    MixMaterialHash(hash, word);
                }
            }
            MixMaterialHash(hash, params.images.size());
            for (const auto &img : params.images) {
                MixMaterialHash(hash, std::hash<std::string_view>{}(img.name.GetStr()));
                MixMaterialHash(hash, img.resource.product.word[0]);
                MixMaterialHash(hash, img.resource.product.word[1]);
                MixMaterialHash(hash, img.resource.revision);
                MixMaterialHash(hash, img.resource.usageVariant);
                MixMaterialHash(hash, img.resource.deviceEpoch);
            }
            MixMaterialHash(hash, params.samplers.size());
            const auto floatBits = [](float f) { return std::bit_cast<uint32_t>(f == 0.f ? 0.f : f); };
            for (const auto &s : params.samplers) {
                MixMaterialHash(hash, std::hash<std::string_view>{}(s.name.GetStr()));
                MixMaterialHash(hash, (static_cast<uint64_t>(s.descriptor.magFilter) << 24) | (static_cast<uint64_t>(s.descriptor.minFilter) << 16) |
                                          (static_cast<uint64_t>(s.descriptor.mipmapMode) << 8) | static_cast<uint64_t>(s.descriptor.addressModeU));
                MixMaterialHash(hash, (static_cast<uint64_t>(s.descriptor.addressModeV) << 16) |
                                          (static_cast<uint64_t>(s.descriptor.addressModeW) << 8) |
                                          static_cast<uint64_t>(s.descriptor.anisotropyEnable));
                MixMaterialHash(hash, (static_cast<uint64_t>(floatBits(s.descriptor.minLod)) << 32) | floatBits(s.descriptor.maxLod));
                if (s.descriptor.anisotropyEnable)
                    MixMaterialHash(hash, floatBits(s.descriptor.maxAnisotropy));
            }
            return hash;
        }

        // Cross-frame cache of validated, pre-packed material Set 2 uniforms and resource slot mappings.
        class SceneMaterialBindingCache {
        public:
            struct CachedUniform {
                uint32_t               binding = 0;
                ShaderResourceType     type    = ShaderResourceType::UNIFORM_BUFFER;
                std::vector<std::byte> bytes;
            };
            struct CachedImage {
                uint32_t          binding = 0;
                RenderResourceKey resource;
                bool              active = false;
            };
            struct CachedSampler {
                uint32_t            binding = 0;
                Sampler::Descriptor descriptor;
                bool                active = false;
            };
            struct CompiledMaterial {
                std::vector<CachedUniform> uniforms;
                std::vector<CachedImage>   images;
                std::vector<CachedSampler> samplers;
                bool                       hasActiveResources = false;
            };

            const CompiledMaterial *Find(const Shader &shader, uint64_t deviceEpoch, const RenderMaterialParameters &params)
            {
                const auto generation = shader.GetParameterTable().generation;
                if (owner != nullptr && (owner != shader.GetDevice() || epoch != deviceEpoch)) {
                    Clear();
                    return nullptr;
                }
                if (!generation || owner != shader.GetDevice() || epoch != deviceEpoch)
                    return nullptr;
                const uint64_t hash        = HashMaterialBindingKey(shader, params);
                const auto [first, last]   = index.equal_range(hash);
                for (auto it = first; it != last; ++it) {
                    const auto &entry = *it->second;
                    if (entry.shader.Get() == &shader && entry.generation == generation && SameMaterialParams(entry.params, params)) {
                        lru.splice(lru.begin(), lru, it->second);
                        return &entry.compiled;
                    }
                }
                return nullptr;
            }

            void Insert(ShaderPtr shader, uint64_t deviceEpoch, const RenderMaterialParameters &params, CompiledMaterial compiled)
            {
                if (!shader || !shader->GetParameterTable().generation)
                    return;
                const auto *device = shader->GetDevice();
                if (owner != device || epoch != deviceEpoch) {
                    Clear();
                    owner = device;
                    epoch = deviceEpoch;
                }
                const uint64_t hash       = HashMaterialBindingKey(*shader, params);
                const uint64_t generation = shader->GetParameterTable().generation;
                constexpr size_t kMaxEntries = 512;
                if (lru.size() >= kMaxEntries) {
                    const auto tailIt        = std::prev(lru.end());
                    const auto [rFirst, rLast] = index.equal_range(tailIt->hash);
                    for (auto it = rFirst; it != rLast; ++it) {
                        if (it->second == tailIt) {
                            index.erase(it);
                            break;
                        }
                    }
                    lru.pop_back();
                }
                lru.push_front(Entry{hash, std::move(shader), generation, params, std::move(compiled)});
                index.emplace(hash, lru.begin());
            }

            void Clear() noexcept
            {
                index.clear();
                lru.clear();
                owner = nullptr;
                epoch = 0;
            }

        private:
            struct Entry {
                uint64_t                 hash       = 0;
                ShaderPtr                shader;
                uint64_t                 generation = 0;
                RenderMaterialParameters params;
                CompiledMaterial         compiled;
            };
            using LruList = std::list<Entry>;
            const Device                                        *owner = nullptr;
            uint64_t                                             epoch = 0;
            LruList                                              lru;
            std::unordered_multimap<uint64_t, LruList::iterator> index;
        };

        std::optional<SceneMaterialBindingCache::CompiledMaterial>
        CompileMaterialForCache(const Shader &shader, const RenderMaterialParameters &params)
        {
            constexpr uint32_t kMaterialSet = shared::MaterialBlockBindings::gMaterial.set;
            if (params.set != kMaterialSet || !shader.GetParameterTable().generation)
                return std::nullopt;
            for (const auto &res : shader.GetReflection().resources) {
                if (res.set != kMaterialSet)
                    continue;
                if (res.type != ShaderResourceType::UNIFORM_BUFFER && res.type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC &&
                    res.type != ShaderResourceType::SAMPLED_IMAGE && res.type != ShaderResourceType::SAMPLER)
                    return std::nullopt;
            }
            ShaderParameterTransaction                  tx(shader, kMaterialSet);
            SceneMaterialBindingCache::CompiledMaterial compiled;
            for (const auto &v : params.values) {
                if (!tx.WriteData(v.name, v.value))
                    return std::nullopt;
            }
            uint32_t token = 0;
            for (const auto &img : params.images) {
                ShaderParameterHandle       handle;
                const auto                  status = shader.GetParameterTable().Resolve(img.name, kMaterialSet, handle);
                const ShaderParameterEntry *entry  = nullptr;
                if ((status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE) ||
                    shader.GetParameterTable().Resolve(handle, entry) != status || !entry || entry->kind != ShaderParameterKind::RESOURCE ||
                    entry->resourceType != ShaderResourceType::SAMPLED_IMAGE)
                    return std::nullopt;
                if (!tx.WriteResource(img.name, ShaderResourceType::SAMPLED_IMAGE, token++))
                    return std::nullopt;
                compiled.images.push_back({entry->binding, img.resource, entry->active});
                compiled.hasActiveResources = compiled.hasActiveResources || entry->active;
            }
            for (const auto &samp : params.samplers) {
                ShaderParameterHandle       handle;
                const auto                  status = shader.GetParameterTable().Resolve(samp.name, kMaterialSet, handle);
                const ShaderParameterEntry *entry  = nullptr;
                if ((status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE) ||
                    shader.GetParameterTable().Resolve(handle, entry) != status || !entry || entry->kind != ShaderParameterKind::RESOURCE ||
                    entry->resourceType != ShaderResourceType::SAMPLER)
                    return std::nullopt;
                if (!tx.WriteResource(samp.name, ShaderResourceType::SAMPLER, token++))
                    return std::nullopt;
                compiled.samplers.push_back({entry->binding, samp.descriptor, entry->active});
                compiled.hasActiveResources = compiled.hasActiveResources || entry->active;
            }
            std::shared_ptr<const ShaderParameterPacket> packet;
            if (!tx.Finalize(packet))
                return std::nullopt;
            compiled.uniforms.reserve(packet->uniforms.size());
            for (const auto &u : packet->uniforms) {
                compiled.uniforms.push_back({u.binding, u.type, u.bytes});
                compiled.hasActiveResources = true;
            }
            return compiled;
        }

        std::variant<FrameError, FrameBindingGroupUse> ResolveMaterialSet(FrameGraphBuildContext         &context,
                                                                          const ShaderPtr                &shader,
                                                                          const RenderMaterialParameters &params,
                                                                          SceneMaterialReflectionCache   &materialSchemaCache,
                                                                          SceneMaterialBindingCache      &materialBindingCache,
                                                                          bool                            wrapApplyError)
        {
            constexpr uint32_t kMaterialSet     = shared::MaterialBlockBindings::gMaterial.set;
            constexpr uint32_t kMaterialSetMask = (1u << kMaterialSet);
            const uint64_t     deviceEpoch      = context.GetInputs().lease.context.deviceEpoch;
            if (const auto *cached = materialBindingCache.Find(*shader, deviceEpoch, params)) {
                auto validateSampler = [&](const Sampler::Descriptor &desc) -> std::variant<FrameError, SamplerPtr> {
                    auto created = context.CreateSampler(desc);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    auto sampler = std::move(std::get<SamplerPtr>(created));
                    if (!sampler || (shader->GetDevice() && sampler->GetDevice() != shader->GetDevice()))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material sampler does not match shader device"};
                    return sampler;
                };
                if (!cached->hasActiveResources) {
                    for (const auto &img : cached->images)
                        if (!context.ResolveImage(img.resource))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material image version is not available in this graph"};
                    for (const auto &samp : cached->samplers) {
                        if (const auto checked = validateSampler(samp.descriptor); const auto *error = std::get_if<FrameError>(&checked))
                            return *error;
                    }
                    return FrameBindingGroupUse{};
                }
                RasterBindingDraft draft;
                draft.images.reserve(cached->images.size());
                draft.samplers.reserve(cached->samplers.size());
                draft.uniforms.reserve(cached->uniforms.size());
                // Validate images and samplers before allocating uniform buffer space.
                for (const auto &img : cached->images) {
                    const auto resolved = context.ResolveImage(img.resource);
                    if (!resolved)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Material image version is not available in this graph"};
                    if (img.active)
                        draft.images.push_back({kMaterialSet, img.binding, *resolved});
                }
                for (const auto &samp : cached->samplers) {
                    auto checked = validateSampler(samp.descriptor);
                    if (const auto *error = std::get_if<FrameError>(&checked))
                        return *error;
                    if (samp.active)
                        draft.samplers.push_back({kMaterialSet, samp.binding, std::move(std::get<SamplerPtr>(checked))});
                }
                for (const auto &u : cached->uniforms) {
                    auto uploaded = context.WriteUniform(kMaterialSet, u.binding, u.bytes, u.type);
                    if (const auto *error = std::get_if<FrameError>(&uploaded))
                        return *error;
                    draft.uniforms.push_back(std::get<RasterUniformBinding>(uploaded));
                }
                return context.InternBindingGroup(shader, kMaterialSet, std::move(draft));
            }
            const auto materialSchema = SceneMaterialSchemaRef(shader, params, materialSchemaCache, deviceEpoch);
            if (const auto *error = std::get_if<FrameError>(&materialSchema))
                return *error;
            PassResourceBindings material(*std::get<const ShaderReflection *>(materialSchema));
            if (const auto result = BindSceneMaterial(context, params, material); const auto *error = std::get_if<FrameError>(&result))
                return *error;
            const PassResourceBindings *materialGroups[]{&material};
            FrameBindingGroups          resolvedMat{};
            if (const auto result = PassResourceBindings::ApplySets(context, shader, kMaterialSetMask, materialGroups, resolvedMat);
                const auto *error = std::get_if<FrameError>(&result)) {
                if (wrapApplyError)
                    return FrameError{.code = error->code, .message = "Shader does not match the scene pass declarations: " + error->message};
                return *error;
            }
            if (auto compiled = CompileMaterialForCache(*shader, params))
                materialBindingCache.Insert(shader, deviceEpoch, params, std::move(*compiled));
            return std::move(resolvedMat[kMaterialSet]);
        }

        bool MatchesViewExtension(const FrameExtensionPayload &payload, Name feature, ViewportId output)
        {
            return payload.feature == feature && std::ranges::find(payload.outputs, output) != payload.outputs.end();
        }

        struct SceneInput {
            uint32_t                hdr;
            float                   exposure, environmentIntensity;
            RenderExposureMode      exposureMode;
            uint32_t                referenceMedium;
            float                   lensTransmittance;
            RenderToneMapMode       toneMap;
            uint32_t                atmosphereMultipleScattering, cloudMultipleScattering;
            Vector3                 groundAlbedo;
            uint32_t                environmentEnabled;
            SceneGiSettings         gi;
            uint32_t                bloomEnabled;
            float                   bloomThreshold, bloomSoftKnee, bloomIntensity, bloomScatter, bloomClamp, bloomAnamorphicRatio;
            Vector3                 bloomAnamorphicTint;
            uint32_t                tsaaMode;
            float                   historyWeight, varianceGamma, sharpen;
            uint32_t                tsaaDebug, statistics;
            std::array<uint32_t, 3> images{};
        };
        // Every wire field occupies whole 32-bit words; public settings may contain bool padding.
        static_assert(sizeof(Vector3) == 3 * sizeof(uint32_t) && sizeof(SceneGiSettings) == 19 * sizeof(uint32_t));
        static_assert(sizeof(SceneInput) == 51 * sizeof(uint32_t));

        std::optional<RendererError> ReadSceneSettings(const SceneInput &input, SceneViewSettings &settings)
        {
            if (input.bloomEnabled > 1)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid bloom enabled flag"};
            if (input.tsaaMode >= static_cast<uint32_t>(SceneTsaaMode::END) || input.tsaaDebug >= static_cast<uint32_t>(SceneTsaaDebug::END) ||
                input.statistics > 1)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid TSAA mode, debug view or statistics flag"};
            settings = {.hdr                          = input.hdr,
                        .exposure                     = input.exposure,
                        .environmentIntensity         = input.environmentIntensity,
                        .exposureMode                 = input.exposureMode,
                        .referenceMedium              = input.referenceMedium,
                        .lensTransmittance            = input.lensTransmittance,
                        .toneMap                      = input.toneMap,
                        .atmosphereMultipleScattering = input.atmosphereMultipleScattering,
                        .cloudMultipleScattering      = input.cloudMultipleScattering,
                        .groundAlbedo                 = input.groundAlbedo,
                        .environmentEnabled           = input.environmentEnabled,
                        .gi                           = input.gi,
                        .tsaa                         = {.mode          = static_cast<SceneTsaaMode>(input.tsaaMode),
                                                         .historyWeight = input.historyWeight,
                                                         .varianceGamma = input.varianceGamma,
                                                         .sharpen       = input.sharpen,
                                                         .debug         = static_cast<SceneTsaaDebug>(input.tsaaDebug),
                                                         .statistics    = input.statistics != 0},
                        .bloom                        = {.enabled         = input.bloomEnabled != 0,
                                                         .threshold       = input.bloomThreshold,
                                                         .softKnee        = input.bloomSoftKnee,
                                                         .intensity       = input.bloomIntensity,
                                                         .scatter         = input.bloomScatter,
                                                         .clamp           = input.bloomClamp,
                                                         .anamorphicRatio = input.bloomAnamorphicRatio,
                                                         .anamorphicTint  = input.bloomAnamorphicTint}};
            return {};
        }
        FrameOperationResult BindGlobal(FrameGraphBuildContext &context,
                                        PassResourceBindings   &bindings,
                                        SamplerPtr             &pointClampSampler,
                                        bool                    needsPointSampler)
        {
            const auto                &frame = *context.GetInputs().prepared;
            const shared::GlobalParams params{{static_cast<float>(frame.timeSeconds), frame.deltaSeconds, 0, 0}};
            if (!std::isfinite(params.frameTime.x) || !std::isfinite(params.frameTime.y)) {
                return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Frame time exceeds shader float range"};
            }
            if (const auto result = bindings.UniformData(shared::GlobalBlockBindings::gGlobal, params); std::holds_alternative<FrameError>(result))
                return result;
            if (needsPointSampler) {
                if (!pointClampSampler) {
                    Sampler::Descriptor desc;
                    desc.minFilter    = desc.magFilter = Filter::NEAREST;
                    desc.mipmapMode   = MipFilter::NEAREST;
                    desc.addressModeU = desc.addressModeV = desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
                    const auto created                                        = context.CreateSampler(desc);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    pointClampSampler = std::get<SamplerPtr>(created);
                }
                return bindings.Sampler(shared::GlobalBlockBindings::gPointClampSampler, pointClampSampler);
            }
            return FrameOperationComplete{};
        }

        bool AnyDrawUsesSlot(std::span<const ResolvedRasterDraw> draws, uint32_t set, uint32_t binding)
        {
            return std::ranges::any_of(draws, [set, binding](const ResolvedRasterDraw &draw) {
                const auto &resources = draw.draw.shader->GetReflection().resources;
                return std::ranges::any_of(resources,
                                           [set, binding](const auto &res) { return res.set == set && res.binding == binding; });
            });
        }

        FrameOperationResult BindSkinning(FrameGraphBuildContext                 &context,
                                          const ResolvedRasterDraw               &draw,
                                          PassResourceBindings                   &bindings,
                                          SceneTsaaRenderer::SkinningUploadCache &skinningCache)
        {
            const auto  slot      = shared::SkinningBatchBindings::gSkinningPalette;
            const auto &resources = draw.draw.shader->GetReflection().resources;
            const auto  declared =
                std::ranges::find_if(resources, [&](const auto &value) { return value.set == slot.set && value.binding == slot.binding; });
            if (bool(draw.skinning) != (declared != resources.end())) {
                return FrameError{FrameErrorCode::UNSUPPORTED, "Scene material skin input does not match its skeletal instance"};
            }
            if (!draw.skinning) {
                return FrameOperationComplete{};
            }
            if (const auto found = skinningCache.find(draw.skinning.get()); found != skinningCache.end()) {
                return bindings.Storage(slot, found->second);
            }
            auto uploaded = context.Upload(std::as_bytes(std::span{draw.skinning->matrices}), BufferUsageFlagBit::STORAGE);
            if (const auto *error = std::get_if<FrameError>(&uploaded)) {
                return *error;
            }
            const auto range = std::get<RasterBufferRange>(uploaded);
            skinningCache.emplace(draw.skinning.get(), range);
            return bindings.Storage(slot, range);
        }

        std::variant<FrameError, ShaderPtr> CreateSceneShader(FrameFeaturePrepareContext &context,
                                                              const ShaderResources      &shaders,
                                                              API                         backend,
                                                              const char                 *path,
                                                              const char                 *fragment = "FSMain")
        {
            if (!shaders.IsReady()) {
                return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Scene feature has no shader resource provider"};
            }
            const ShaderTechnique technique{.vertex   = {.relativePath = path, .entry = "VSMain"},
                                            .fragment = {.relativePath = path, .entry = fragment}};
            const auto            compiled = CompileShaderTechnique(shaders, backend, technique);
            if (const auto *error = std::get_if<RendererError>(&compiled)) {
                return FrameError{.code = FrameErrorCode::COMPILE_FAILED, .message = error->message};
            }
            return context.CreateShader(std::get<RenderTechniqueData>(compiled));
        }

        std::variant<FrameError, Matrix4> ShadowProjection(const PreparedViewData &view, Vector3 forward)
        {
            forward.Normalize();
            Vector3 right = (std::abs(forward.y) > .95f ? Vector3{1, 0, 0} : Vector3{0, 1, 0}).Cross(forward);
            right.Normalize();
            const auto up = forward.Cross(right);
            Vector3    low{std::numeric_limits<float>::max()};
            Vector3    high{-std::numeric_limits<float>::max()};
            bool       any = false;
            for (const auto *draws : {&view.draws, &view.shadowCasters}) {
                for (const auto &draw : *draws) {
                    if (!draw.worldBounds) {
                        return FrameError{.code = FrameErrorCode::UNSUPPORTED, .message = "Directional shadows require mesh bounds"};
                    }
                    const auto &bounds = *draw.worldBounds;
                    for (uint32_t corner = 0; corner < 8; ++corner) {
                        const Vector3 p{((corner & 1) != 0u) ? bounds.max.x : bounds.min.x, ((corner & 2) != 0u) ? bounds.max.y : bounds.min.y,
                                        ((corner & 4) != 0u) ? bounds.max.z : bounds.min.z};
                        const Vector3 projected{right.Dot(p), up.Dot(p), forward.Dot(p)};
                        for (uint32_t axis = 0; axis < 3; ++axis) {
                            low[axis]  = std::min(low[axis], projected[axis]);
                            high[axis] = std::max(high[axis], projected[axis]);
                        }
                        any = true;
                    }
                }
            }
            if (!any) {
                return RenderIdentityMatrix();
            }
            low -= Vector3{.05f};
            high += Vector3{.05f};
            const auto size = high - low;
            Matrix4    result{};
            for (uint32_t axis = 0; axis < 3; ++axis) {
                result.v[axis * 4]       = right[axis] * 2 / size.x;
                result.v[(axis * 4) + 1] = up[axis] * 2 / size.y;
                result.v[(axis * 4) + 2] = forward[axis] / size.z;
                result.v[(axis * 4) + 3] = 0;
            }
            result.v[12] = -(high.x + low.x) / size.x;
            result.v[13] = -(high.y + low.y) / size.y;
            result.v[14] = -low.z / size.z;
            result.v[15] = 1;
            if (!std::ranges::all_of(result.v, [](float v) { return std::isfinite(v); })) {
                return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Shadow projection exceeds the finite coordinate range"};
            }
            return result;
        }

        class SceneExtensionContext final : public ForwardingFrameGraphBuildContext {
        public:
            SceneExtensionContext(FrameGraphBuildContext &context,
                                  GraphImageHandle        color,
                                  GraphImageHandle        depth,
                                  GraphImageHandle        temporalResponse = {},
                                  bool                    readOnly         = false)
                : ForwardingFrameGraphBuildContext(context), color(color), depth(depth), temporalResponse(temporalResponse), readOnly(readOnly)
            {
            }
            using ForwardingFrameGraphBuildContext::Copy;
            FrameOperationResult Copy(BufferImageCopyPass pass) override
            {
                if (pass.direction == ImageCopyDirection::BUFFER_TO_IMAGE && IsSceneAttachment(pass.image))
                    return InvalidAttachmentWrite();
                return target.Copy(std::move(pass));
            }
            FrameOperationResult Raster(FrameRasterPass pass) override
            {
                if (const auto error = ValidateAttachments(pass))
                    return *error;
                return target.Raster(std::move(pass));
            }
            FrameOperationResult Compute(FrameComputePass pass) override
            {
                if (const auto error = ValidateBindingGroups(pass.shader.Get(), pass.groups))
                    return *error;
                for (const auto &image : ResolveComputeBindings(pass).images)
                    if (IsSceneAttachment(image.image) && !PreservesAttachment(image.access))
                        return InvalidAttachmentWrite();
                return target.Compute(std::move(pass));
            }
            FrameOperationResult Custom(FrameCustomPass pass) override
            {
                for (const auto &image : pass.images)
                    if (IsSceneAttachment(image.image) && !PreservesAttachment(image.access))
                        return InvalidAttachmentWrite();
                return target.Custom(std::move(pass));
            }
            FrameOperationResult ClearImage(ClearImagePass pass) override
            {
                if (IsSceneAttachment(pass.image))
                    return InvalidAttachmentWrite();
                return target.ClearImage(std::move(pass));
            }

        private:
            FrameError InvalidAttachmentWrite() const
            {
                return {FrameErrorCode::INVALID_ARGUMENT,
                        readOnly ? "Scene metering cannot write scene attachments" : "Scene extensions must load and preserve shared attachments"};
            }
            bool PreservesAttachment(FrameAccessMode access) const
            {
                return access == FrameAccessMode::READ || (!readOnly && access == FrameAccessMode::READ_WRITE);
            }
            bool IsSceneAttachment(GraphImageHandle image) const
            {
                return image == color || (depth.graph != 0 && image == depth) || (temporalResponse.graph != 0 && image == temporalResponse);
            }
            std::optional<FrameError> ValidateAttachments(const FrameRasterPass &pass) const
            {
                const auto resolvedColors = ResolveColorAttachments(pass);
                if (const auto *error = std::get_if<FrameError>(&resolvedColors))
                    return *error;
                const auto &resolved = std::get<ResolvedRasterColors>(resolvedColors);
                for (uint32_t i = 0; i < resolved.count; ++i) {
                    const auto &att = resolved.attachments[i];
                    if (att.resolve && IsSceneAttachment(att.resolve->image))
                        return InvalidAttachmentWrite();
                    if (readOnly && IsSceneAttachment(att.image))
                        return InvalidAttachmentWrite();
                    if ((att.image == color || (temporalResponse.graph != 0 && att.image == temporalResponse)) &&
                        (att.load != LoadOp::LOAD || att.store != StoreOp::STORE))
                        return InvalidAttachmentWrite();
                }
                if ((pass.depth && pass.depth->resolve && IsSceneAttachment(pass.depth->resolve->image)) ||
                    (readOnly && pass.depth && IsSceneAttachment(pass.depth->image)))
                    return InvalidAttachmentWrite();
                if (pass.depth && pass.depth->image == depth && (pass.depth->load != LoadOp::LOAD || pass.depth->store != StoreOp::STORE))
                    return InvalidAttachmentWrite();
                return {};
            }
            GraphImageHandle color, depth, temporalResponse;
            bool             readOnly = false;
        };

        class SceneRenderFeature final : public IFrameGraphFeature {
        public:
            SceneRenderFeature(Name name, ShaderResources inShaders, const SceneEnvironmentQuality &quality)
                : name(name), shaders(std::move(inShaders)), environmentRenderer(quality)
            {
                if (!shaders.sources) {
                    shaders.sources = std::make_shared<ShaderFileSystem>();
                }
            }
            Name GetName() const override
            {
                return name;
            }
            bool SupportsSceneExtensions() const override
            {
                return true;
            }
            bool HasSceneExtensions(const FrameGraphBuildContext &context, ViewportId output, bool requireDepth, bool requireSampling = false) const
            {
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name || (requireDepth && !entry.extension->RequiresDepth() && !entry.extension->RequiresSampledDepth()) ||
                        (requireSampling && !entry.extension->RequiresSampledDepth()))
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions)
                        if (MatchesViewExtension(payload, entry.extension->GetName(), output))
                            return true;
                }
                return false;
            }
            FrameOperationResult ReadSceneMedium(FrameGraphBuildContext &context, const PreparedViewData &view, std::optional<SceneHeightFog> &medium)
            {
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (!MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                            continue;
                        auto described = entry.extension->DescribeMedium(payload);
                        if (const auto *error = std::get_if<RendererError>(&described))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        const auto &value = std::get<std::optional<SceneHeightFog>>(described);
                        if (!value)
                            continue;
                        if (medium)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Multiple scene medium providers for one view"};
                        if (const auto error = ValidateSceneHeightFog(*value))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        medium = value;
                    }
                }
                if (medium) {
                    const auto inverseView = view.view.view.Inverse();
                    for (uint32_t i = 0; i < 16; ++i)
                        if (!std::isfinite(inverseView.v[i]))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene medium requires an invertible view"};
                    medium->volume.lightingCacheOrigin = {inverseView.v[12], inverseView.v[13], inverseView.v[14]};
                }
                return FrameOperationComplete{};
            }
            FrameOperationResult BuildSceneExtensions(FrameGraphBuildContext              &context,
                                                      const PreparedViewData              &view,
                                                      GraphImageHandle                     color,
                                                      GraphImageHandle                     depth,
                                                      Extent2D                             extent,
                                                      const std::optional<SceneHeightFog> &medium,
                                                      const SceneMediumLightingResources  &mediumLighting,
                                                      bool                                 referenceMedium,
                                                      GraphImageHandle                     temporalResponse = {})
            {
                auto mediumQuality = environmentRenderer.GetQuality().medium;
                if (referenceMedium)
                    mediumQuality.resolutionDivisor = 1;
                const SceneRenderStageContext stage{view, color, depth, extent, medium, mediumLighting, mediumQuality, temporalResponse};
                SceneExtensionContext         declarations(context, color, depth, temporalResponse);
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (!MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                            continue;
                        if (view.view.depthMode == RenderDepthMode::REVERSE &&
                            (entry.extension->RequiresDepth() || entry.extension->RequiresSampledDepth()) && !entry.extension->SupportsReverseDepth())
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Scene extension does not support reverse depth"};
                        const auto result = entry.extension->Build(declarations, stage, payload);
                        if (std::holds_alternative<FrameError>(result))
                            return result;
                    }
                }
                return FrameOperationComplete{};
            }
            FrameOperationResult MeasureSceneExtensions(FrameGraphBuildContext              &context,
                                                        const PreparedViewData              &view,
                                                        GraphImageHandle                     color,
                                                        GraphImageHandle                     depth,
                                                        Extent2D                             extent,
                                                        const std::optional<SceneHeightFog> &medium,
                                                        const SceneMediumLightingResources  &mediumLighting,
                                                        bool                                 referenceMedium,
                                                        bool                                 hdr,
                                                        GraphImageHandle                     temporalResponse = {})
            {
                if (!hdr)
                    return FrameOperationComplete{};
                auto mediumQuality = environmentRenderer.GetQuality().medium;
                if (referenceMedium)
                    mediumQuality.resolutionDivisor = 1;
                const SceneRenderStageContext stage{view, color, depth, extent, medium, mediumLighting, mediumQuality, temporalResponse};
                SceneExtensionContext         metering(context, color, depth, temporalResponse, true);
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (!MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                            continue;
                        const auto measured = entry.extension->MeasureSceneColor(metering, stage, payload);
                        if (std::holds_alternative<FrameError>(measured))
                            return measured;
                    }
                }
                return FrameOperationComplete{};
            }
            std::optional<RendererError> Validate(const FrameExtensionPayload &payload) const override
            {
                if (IsSceneHighlightInput(payload))
                    return ValidateSceneHighlightInput(payload);
                if (payload.outputs.size() != 1 || payload.resources.size() > 3 || payload.bytes.size() != sizeof(SceneInput)) {
                    return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene view settings require one output"};
                }
                SceneInput input;
                std::memcpy(&input, payload.bytes.data(), sizeof(input));
                SceneViewSettings settings;
                if (const auto error = ReadSceneSettings(input, settings))
                    return error;
                if (auto error = ValidateSceneExposure(settings))
                    return error;
                if (auto error = ValidateSceneGi(settings.gi))
                    return error;
                if (payload.conservativeRasterVisibility != (settings.tsaa.mode == SceneTsaaMode::TSAA))
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "TSAA requires conservative raster visibility"};
                if (payload.requireSceneGeometry != (settings.gi.enabled != 0))
                    return RendererError{RendererErrorCode::INVALID_ARGUMENT, "GI requires matching scene geometry extraction"};
                if (!std::isfinite(settings.environmentIntensity) || settings.environmentIntensity < 0 || settings.environmentIntensity > 64) {
                    return RendererError{.code    = RendererErrorCode::INVALID_ARGUMENT,
                                         .message = "Environment intensity must be finite and between 0 and 64"};
                }
                uint32_t used = 0;
                for (const auto index : input.images) {
                    if (index > payload.resources.size()) {
                        return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Environment image index is invalid"};
                    }
                    if (index != 0u) {
                        used |= 1u << (index - 1);
                    }
                }
                if (used != (1u << payload.resources.size()) - 1) {
                    return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Environment input has unused resource versions"};
                }
                return {};
            }
            FrameOperationResult Prepare(FrameFeaturePrepareContext &context) override
            {
                if (const auto error = ValidateSceneEnvironmentQuality(environmentRenderer.GetQuality()))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                const auto info = context.GetRendererInfo();
                if (preparedInfo && (preparedInfo->backend != info.backend || preparedInfo->deviceEpoch != info.deviceEpoch))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene feature must belong to one renderer device epoch"};
                PipelineLayout();
                if (!pipelineReady)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, pipelineError};
                bool                          hdr = false, highlight = false, authoredSpecular = false, temporal = false, bloom = false;
                std::vector<ViewportId>       giOutputs;
                SceneGiRenderer::Requirements giRequirements;
                for (const auto &payload : context.GetInputs().prepared->extensions) {
                    if (payload.feature != name)
                        continue;
                    if (IsSceneHighlightInput(payload)) {
                        highlight = true;
                    } else if (payload.bytes.size() == sizeof(SceneInput)) {
                        SceneInput input;
                        std::memcpy(&input, payload.bytes.data(), sizeof(input));
                        SceneViewSettings settings;
                        if (const auto error = ReadSceneSettings(input, settings))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        hdr      = hdr || settings.hdr != 0;
                        temporal = temporal || settings.tsaa.mode == SceneTsaaMode::TSAA;
                        bloom    = bloom || (settings.hdr != 0 && settings.bloom.enabled && settings.bloom.intensity > 0.f);
                        if (settings.gi.enabled) {
                            giOutputs.insert(giOutputs.end(), payload.outputs.begin(), payload.outputs.end());
                            giRequirements.probes |= settings.gi.method == SceneGiMethod::PROBES;
                            giRequirements.vct |= settings.gi.method == SceneGiMethod::VCT;
                            giRequirements.cachedVct |= settings.gi.method == SceneGiMethod::VCT_PROBES;
                        }
                        authoredSpecular = authoredSpecular || (settings.environmentEnabled && input.images[1] != 0);
                    }
                }
                if (temporal) {
                    const auto result = tsaaRenderer.Prepare(context, shaders);
                    if (const auto *error = std::get_if<FrameError>(&result))
                        return *error;
                }
                if (bloom) {
                    const auto result = bloomRenderer.Prepare(context, shaders);
                    if (const auto *error = std::get_if<FrameError>(&result))
                        return *error;
                }
                auto toneMap = toneMapShader;
                if (const auto result = giRenderer.Prepare(context, shaders, giOutputs, giRequirements);
                    std::holds_alternative<FrameError>(result))
                    return result;
                if (hdr && !toneMap) {
                    const auto created = CreateSceneShader(context, shaders, info.backend, "aurora/pipeline/ToneMap.slang");
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    toneMap = std::get<ShaderPtr>(created);
                }
                if (hdr) {
                    transparentRenderer.PrepareSceneCopy(context, shaders);
                }
                if (highlight) {
                    const auto prepared = highlights.Prepare(context, shaders);
                    if (const auto *error = std::get_if<FrameError>(&prepared))
                        return *error;
                }
                bool physicalSky = false, physicalMedium = false, physicalCloud = false;
                for (const auto &entry : context.GetInputs().sceneExtensions) {
                    if (entry.scene != name)
                        continue;
                    for (const auto &payload : context.GetInputs().prepared->extensions) {
                        if (payload.feature != entry.extension->GetName())
                            continue;
                        bool hasSkyGeometry = false;
                        for (const auto &view : context.GetInputs().prepared->views) {
                            if (view.draws.empty() || std::ranges::find(payload.outputs, view.view.output) == payload.outputs.end())
                                continue;
                            SceneViewSettings      settings;
                            SceneEnvironmentInputs images;
                            if (const auto error = ReadViewSettings(context.GetInputs(), view.view.output, settings, images))
                                return *error;
                            hasSkyGeometry |= settings.environmentEnabled != 0;
                        }
                        const auto described = entry.extension->DescribeMedium(payload);
                        if (const auto *error = std::get_if<RendererError>(&described))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                        const auto &medium   = std::get<std::optional<SceneHeightFog>>(described);
                        const bool  physical = medium && medium->volume.steps != 0;
                        physicalMedium       = physicalMedium || physical;
                        physicalSky          = physicalSky || (physical && hasSkyGeometry);
                        physicalCloud = physicalCloud || (physical && medium->volume.cloudCoverage > 0.f && medium->volume.cloudExtinction > 0.f);
                    }
                }
                const auto preparedEnvironment =
                    environmentRenderer.Prepare(context, shaders, physicalSky, authoredSpecular, physicalMedium, physicalCloud);
                if (const auto *error = std::get_if<FrameError>(&preparedEnvironment))
                    return *error;
                toneMapShader = std::move(toneMap);
                preparedInfo  = info;
                return FrameOperationComplete{};
            }
            FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
            {
                return FrameOperationComplete{};
            }
            FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
            {
                SKY_PROFILE_NAME("Scene::BuildView")
                const auto target = context.GetOutput(view.view.output);
                if (!target) {
                    return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Scene pass requires its view output"};
                }
                if (skinningCacheLease != context.GetInputs().lease || skinningCacheGraph != target->color.graph) {
                    skinningCache.clear();
                    skinningCacheLease = context.GetInputs().lease;
                    skinningCacheGraph = target->color.graph;
                }
                std::optional<SceneHeightFog> medium;
                if (auto result = ReadSceneMedium(context, view, medium); std::holds_alternative<FrameError>(result))
                    return result;
                SceneViewSettings      settings;
                SceneEnvironmentInputs environmentImages;
                if (const auto error = ReadViewSettings(context.GetInputs(), view.view.output, settings, environmentImages)) {
                    return *error;
                }
                if (!pipelineReady || !preparedInfo)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene feature was not prepared before graph construction"};
                if (medium) {
                    medium->volume.cachedLighting =
                        medium->volume.steps != 0 && settings.referenceMedium == 0 && environmentRenderer.GetQuality().cachedLighting;
                    medium->volume.atmosphereMultipleScattering = medium->volume.steps != 0 && settings.atmosphereMultipleScattering != 0;
                    medium->volume.cloudMultipleScattering      = settings.cloudMultipleScattering != 0;
                    medium->volume.groundAlbedo                 = settings.groundAlbedo;
                    medium->volume.skyRadiance                  = medium->volume.atmosphereMultipleScattering
                                                                      ? Vector3{}
                                                                      : EvaluateSceneSkyRadiance(*medium, medium->volume.lightingCacheOrigin);
                }
                const bool dynamicSky =
                    settings.environmentEnabled && medium && medium->volume.steps && !environmentImages[0] && !environmentImages[1];
                const auto pipelineValues = PipelineValues(settings, environmentImages, view, dynamicSky);
                auto       resolved       = [&] {
                    SKY_PROFILE_NAME("Scene::ResolveDraws")
                    return context.ResolveDraws(Name("opaque"), {.offset = {.x = 0, .y = 0}, .extent = target->output.extent},
                                                PreparedDrawList::VISIBLE, &pipelineValues);
                }();
                if (const auto *error = std::get_if<FrameError>(&resolved)) {
                    return *error;
                }
                auto resolvedTransparent = context.ResolveDraws(Name("transparent"), {.offset = {.x = 0, .y = 0}, .extent = target->output.extent},
                                                                PreparedDrawList::VISIBLE, &pipelineValues);
                if (const auto *error = std::get_if<FrameError>(&resolvedTransparent)) {
                    return *error;
                }
                auto      &transparentDraws = std::get<std::vector<ResolvedRasterDraw>>(resolvedTransparent);
                const auto shaderDeclaresSlot = [](const Shader &shader, auto slot) {
                    const auto &resources = shader.GetReflection().resources;
                    return std::any_of(resources.begin(), resources.end(),
                                       [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                };
                bool transparentUsesSceneColor      = false;
                bool transparentUsesSceneDepth      = false;
                bool transparentUsesDepthAttachment = false;
                bool transparentWritesDepth         = false;
                for (const auto &td : transparentDraws) {
                    transparentUsesSceneColor |= shaderDeclaresSlot(*td.draw.shader, shared::TransparentPassBindings::gSceneColor);
                    transparentUsesSceneDepth |= shaderDeclaresSlot(*td.draw.shader, shared::TransparentPassBindings::gSceneDepth);
                    transparentUsesDepthAttachment |= td.draw.depth.test || td.draw.depth.write;
                    transparentWritesDepth |= td.draw.depth.write;
                }
                const bool transparentNeedsDepth = transparentUsesDepthAttachment || transparentUsesSceneDepth;
                FrameRasterPass pass;
                pass.color        = target->color;
                pass.profileLabel = "scene.opaque";
                pass.load         = target->exportRequested ? LoadOp::LOAD : LoadOp::CLEAR;
                // Scene projections are Y-up; output mapping consumes top-left logical coordinates.
                auto sceneToLogical = RenderIdentityMatrix();
                sceneToLogical.v[5] = -1;
                shared::OpaquePassParams params{
                    .viewProjection = target->logicalToClip * sceneToLogical * view.view.projection * view.view.view,
                    .cameraPosition = {view.view.cameraPosition.x, view.view.cameraPosition.y, view.view.cameraPosition.z, 1}};
                auto      &draws          = std::get<std::vector<ResolvedRasterDraw>>(resolved);
                const auto highlightInput = ReadSceneHighlightInput(context, name, view.view.output);
                if (const auto *error = std::get_if<FrameError>(&highlightInput))
                    return *error;
                const auto                     &highlight = std::get<SceneHighlightData>(highlightInput);
                std::vector<ResolvedRasterDraw> selected;
                if (!highlight.entities.empty()) {
                    const auto key = [](const RenderEntityRef &id) {
                        return std::tuple{id.scene.index, id.scene.generation, id.entity.index, id.entity.generation};
                    };
                    std::set<decltype(key(RenderEntityRef{}))> selectedIds;
                    for (const auto &id : highlight.entities)
                        selectedIds.insert(key(id));
                    for (const auto &draw : draws)
                        if (selectedIds.contains(key(draw.entity)))
                            selected.push_back(draw);
                }
                const bool reverseDepth = view.view.depthMode == RenderDepthMode::REVERSE;
                const auto orientDepth  = [reverseDepth](std::vector<RasterDraw> &draws) {
                    if (!reverseDepth)
                        return;
                    for (auto &draw : draws) {
                        switch (draw.depth.compare) {
                        case CompareOp::LESS: draw.depth.compare = CompareOp::GREATER; break;
                        case CompareOp::LESS_OR_EQUAL: draw.depth.compare = CompareOp::GREATER_OR_EQUAL; break;
                        case CompareOp::GREATER: draw.depth.compare = CompareOp::LESS; break;
                        case CompareOp::GREATER_OR_EQUAL: draw.depth.compare = CompareOp::LESS_OR_EQUAL; break;
                        default: break;
                        }
                    }
                };
                const bool temporal      = settings.tsaa.mode == SceneTsaaMode::TSAA;
                const bool fullPrecision = settings.exposureMode == RenderExposureMode::EV100 || (medium && medium->volume.steps != 0);
                std::optional<SceneTsaaRenderer::Session> temporalSession;
                std::vector<ResolvedRasterDraw>           temporalDraws;
                PreparedViewData                          jitteredView;
                const auto                                stableProjection = params.viewProjection;
                if (temporal) {
                    auto begin = tsaaRenderer.Begin(context, view, *target, settings.tsaa,
                                                    fullPrecision ? PixelFormat::RGBA32_SFLOAT : PixelFormat::RGBA16_SFLOAT, settings.exposureMode);
                    if (const auto *error = std::get_if<FrameError>(&begin))
                        return *error;
                    temporalSession              = std::get<SceneTsaaRenderer::Session>(std::move(begin));
                    params.viewProjection        = temporalSession->rasterViewProjection;
                    temporalDraws                = draws;
                    jitteredView                 = view;
                    jitteredView.view.projection = temporalSession->projection;
                } else {
                    tsaaRenderer.Disable(context.GetInputs().prepared->packetSequence, view.id);
                }
                const bool hdr = (settings.hdr != 0u) &&
                                 (temporal || !draws.empty() || !transparentDraws.empty() || HasSceneExtensions(context, view.view.output, false));
                if (transparentUsesSceneColor && !hdr) {
                    return FrameError{.code    = FrameErrorCode::UNSUPPORTED,
                                      .message = "Refractive transparent materials require HDR scene rendering"};
                }
                const PixelFormat hdrColorFormat = fullPrecision ? PixelFormat::RGBA32_SFLOAT : PixelFormat::RGBA16_SFLOAT;
                if (hdr) {
                    if (target->exportRequested) {
                        return FrameError{.code    = FrameErrorCode::UNSUPPORTED,
                                          .message = "HDR scene output requires exclusive scene ownership before compositing"};
                    }
                    Image::Descriptor color;
                    color.format                    = hdrColorFormat;
                    color.extent                    = {.width = target->output.extent.width, .height = target->output.extent.height, .depth = 1};
                    color.usage                     = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                    const auto image                = context.CreateImage(color);
                    if (const auto *error = std::get_if<FrameError>(&image)) {
                        return *error;
                    }
                    pass.color = std::get<GraphImageHandle>(image);
                }
                const auto lightingResources = [&] {
                    SKY_PROFILE_NAME("Scene::BuildLightingResources")
                    return environmentRenderer.BuildLightingResources(context, medium);
                }();
                if (const auto *error = std::get_if<FrameError>(&lightingResources))
                    return *error;
                const auto          &mediumLighting = std::get<SceneMediumLightingResources>(lightingResources);
                PassResourceBindings lighting(shared::GetSceneLightingPassReflection());
                PassResourceBindings environment(shared::GetSceneEnvironmentPassReflection());
                PassResourceBindings gi(shared::GetSceneGiPassReflection());
                {
                    SKY_PROFILE_NAME("Scene::GiBuild")
                    if (const auto result =
                            giRenderer.Build(context, view, settings.gi, mediumLighting.transmittance, gi, !draws.empty() || !transparentDraws.empty());
                        std::holds_alternative<FrameError>(result))
                        return result;
                }
                const auto isLitDraw = [&](const ResolvedRasterDraw &draw) {
                    return shaderDeclaresSlot(*draw.draw.shader, shared::SceneLightingPassBindings::gSceneLighting);
                };
                const ResolvedRasterDraw *litDraw = nullptr;
                for (const auto &draw : draws) {
                    if (isLitDraw(draw)) {
                        litDraw = &draw;
                        break;
                    }
                }
                if (!litDraw) {
                    for (const auto &draw : transparentDraws) {
                        if (isLitDraw(draw)) {
                            litDraw = &draw;
                            break;
                        }
                    }
                }
                if (litDraw != nullptr) {
                    SKY_PROFILE_NAME("Scene::LightingAndEnv")
                    const auto result = BuildLighting(context, view, litDraw->draw.shader->GetDevice()->GetAPI(), lighting, pipelineValues);
                    if (std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    const auto bound = environmentRenderer.Build(context, view, environmentImages, settings, medium, mediumLighting, environment);
                    if (std::holds_alternative<FrameError>(bound)) {
                        return bound;
                    }
                }
                auto bound = [&] {
                    SKY_PROFILE_NAME("Scene::BindDraws")
                    return BindDraws(context, params, draws, lighting, environment, gi, skinningCache, materialSchemaCache, pointClampSampler,
                                     materialBindingCache, pass.draws);
                }();
                if (std::holds_alternative<FrameError>(bound)) {
                    return bound;
                }
                orientDepth(pass.draws);
                if (temporal || !selected.empty() || HasSceneExtensions(context, view.view.output, true) || transparentNeedsDepth ||
                    std::ranges::any_of(pass.draws, [](const auto &draw) { return draw.depth.test || draw.depth.write; })) {
                    Image::Descriptor depth;
                    depth.format = PixelFormat::D32;
                    depth.extent = {.width = target->output.extent.width, .height = target->output.extent.height, .depth = 1};
                    depth.usage  = ImageUsageFlagBit::DEPTH_STENCIL;
                    if (temporal || !selected.empty() || HasSceneExtensions(context, view.view.output, true, true) || transparentUsesSceneDepth)
                        depth.usage |= ImageUsageFlagBit::SAMPLED;
                    const auto image = context.CreateImage(depth);
                    if (const auto *error = std::get_if<FrameError>(&image)) {
                        return *error;
                    }
                    pass.depth = RasterDepthAttachment{.image = std::get<GraphImageHandle>(image), .clear = reverseDepth ? 0.f : 1.f};
                }
                auto       color      = pass.color;
                const auto sceneDepth = pass.depth ? pass.depth->image : GraphImageHandle{};
                auto       rendered   = context.Raster(std::move(pass));
                if (std::holds_alternative<FrameError>(rendered)) {
                    return rendered;
                }
                GraphImageHandle temporalResponse;
                bool             unknownResponse = false;
                if (temporalSession) {
                    SKY_PROFILE_NAME("Scene::TsaaMotion")
                    auto motion = tsaaRenderer.Motion(context, view, *temporalSession, sceneDepth, temporalDraws, &skinningCache, &materialSchemaCache);
                    if (const auto *error = std::get_if<FrameError>(&motion))
                        return *error;
                    Image::Descriptor desc;
                    desc.format = PixelFormat::RGBA8_UNORM;
                    desc.extent = {target->output.extent.width, target->output.extent.height, 1};
                    desc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                    auto mask   = context.CreateImage(desc);
                    if (const auto *error = std::get_if<FrameError>(&mask))
                        return *error;
                    temporalResponse = std::get<GraphImageHandle>(mask);
                    ClearImagePass clear;
                    clear.image        = temporalResponse;
                    clear.color        = {0.f, 0.f, 0.f, 0.f};
                    clear.profileLabel = "scene.tsaa.reactive.clear";
                    auto cleared       = context.ClearImage(std::move(clear));
                    if (const auto *error = std::get_if<FrameError>(&cleared))
                        return *error;
                    for (const auto &entry : context.GetInputs().sceneExtensions) {
                        if (entry.scene != name)
                            continue;
                        for (const auto &payload : context.GetInputs().prepared->extensions)
                            if (MatchesViewExtension(payload, entry.extension->GetName(), view.view.output))
                                unknownResponse |= entry.extension->GetTemporalResponse() != SceneTemporalResponse::STABLE &&
                                                   entry.extension->GetTemporalResponse() != SceneTemporalResponse::REACTIVE;
                    }
                }
                const auto &extensionView = temporalSession ? jitteredView : view;
                {
                    SKY_PROFILE_NAME("Scene::Extensions")
                    if (const auto extensions = BuildSceneExtensions(context, extensionView, color, sceneDepth, target->output.extent, medium,
                                                                     mediumLighting, settings.referenceMedium != 0, temporalResponse);
                        std::holds_alternative<FrameError>(extensions)) {
                        return extensions;
                    }
                }
                auto       overlayDepth      = sceneDepth;
                bool       overlayDepthBuilt = false;
                const auto ensureStableDepth = [&]() -> FrameOperationResult {
                    if (!temporalSession || overlayDepthBuilt)
                        return FrameOperationComplete{};
                    Image::Descriptor desc;
                    desc.format        = PixelFormat::D32;
                    desc.extent        = {target->output.extent.width, target->output.extent.height, 1};
                    desc.usage         = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
                    const auto created = context.CreateImage(desc);
                    if (const auto *error = std::get_if<FrameError>(&created))
                        return *error;
                    overlayDepth = std::get<GraphImageHandle>(created);
                    FrameRasterPass stable;
                    stable.depth        = RasterDepthAttachment{.image = overlayDepth, .clear = reverseDepth ? 0.f : 1.f};
                    stable.profileLabel = "scene.tsaa.overlay.depth";
                    // Prefer depth-only ("shadow") techniques to avoid full PBR fragment work and 0-color output mismatches.
                    auto shadowResolved = context.ResolveDraws(Name("shadow"), {.offset = {.x = 0, .y = 0}, .extent = target->output.extent},
                                                               PreparedDrawList::VISIBLE, &pipelineValues);
                    if (const auto *error = std::get_if<FrameError>(&shadowResolved))
                        return *error;
                    auto      &shadowCandidates = std::get<std::vector<ResolvedRasterDraw>>(shadowResolved);
                    const auto drawKey          = [](const ResolvedRasterDraw &draw) {
                        return std::tuple{draw.entity.scene.index, draw.entity.scene.generation, draw.entity.entity.index,
                                          draw.entity.entity.generation, draw.subMesh};
                    };
                    std::map<decltype(drawKey(ResolvedRasterDraw{})), ResolvedRasterDraw *> shadowByDraw;
                    for (auto &candidate : shadowCandidates)
                        shadowByDraw.emplace(drawKey(candidate), &candidate);
                    std::vector<ResolvedRasterDraw> depthOnlyDraws, fallbackDraws;
                    depthOnlyDraws.reserve(temporalDraws.size());
                    for (auto &source : temporalDraws) {
                        if (const auto found = shadowByDraw.find(drawKey(source)); found != shadowByDraw.end()) {
                            auto draw       = *found->second;
                            draw.draw.depth = source.draw.depth;
                            depthOnlyDraws.push_back(std::move(draw));
                        } else {
                            fallbackDraws.push_back(source);
                        }
                    }
                    if (!depthOnlyDraws.empty()) {
                        const auto boundDepth = BindShadowDraws(context, depthOnlyDraws, stableProjection, skinningCache, materialSchemaCache,
                                                                pointClampSampler, materialBindingCache, stable.draws);
                        if (const auto *error = std::get_if<FrameError>(&boundDepth))
                            return *error;
                    }
                    if (!fallbackDraws.empty()) {
                        params.viewProjection = stableProjection;
                        const auto boundDepth = BindDraws(context, params, fallbackDraws, lighting, environment, gi, skinningCache,
                                                          materialSchemaCache, pointClampSampler, materialBindingCache, stable.draws);
                        if (const auto *error = std::get_if<FrameError>(&boundDepth))
                            return *error;
                    }
                    orientDepth(stable.draws);
                    const auto built = context.Raster(std::move(stable));
                    if (const auto *error = std::get_if<FrameError>(&built))
                        return *error;
                    overlayDepthBuilt = true;
                    return FrameOperationComplete{};
                };
                const auto renderTransparent = [&](GraphImageHandle activeDepth) -> FrameOperationResult {
                    if (transparentDraws.empty())
                        return FrameOperationComplete{};
                    for (const auto &td : transparentDraws) {
                        if (td.draw.depth.write && !td.draw.depth.test)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transparent draw with depth write requires depth test"};
                        if (td.draw.depth.write && shaderDeclaresSlot(*td.draw.shader, shared::TransparentPassBindings::gSceneDepth))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Transparent draw cannot write depth while sampling gSceneDepth"};
                    }
                    SceneTransparentRenderer::SortDrawsBackToFront(transparentDraws, view.view.cameraPosition);

                    GraphImageHandle sceneColorSnapshot{};
                    if (transparentUsesSceneColor) {
                        const auto copied = transparentRenderer.CopySceneColor(context, color, target->output.extent, hdrColorFormat);
                        if (const auto *error = std::get_if<FrameError>(&copied))
                            return *error;
                        sceneColorSnapshot = std::get<GraphImageHandle>(copied);
                    }
                    // Transparent passes run unjittered (post-TSAA when enabled) with Y-normalized UV matrices.
                    shared::TransparentPassParams transparentParams{};
                    if (const auto built = SceneTransparentRenderer::BuildPassParams(*target, view, preparedInfo->backend, reverseDepth, transparentParams);
                        std::holds_alternative<FrameError>(built))
                        return built;
                    const shared::OpaquePassParams unjitteredOpaque{
                        .viewProjection = stableProjection,
                        .cameraPosition = params.cameraPosition,
                    };

                    // Split consecutive runs on depth-write vs read-only boundaries so depth writes are never silently stripped.
                    for (size_t begin = 0; begin < transparentDraws.size();) {
                        const bool runWritesDepth = transparentDraws[begin].draw.depth.write;
                        size_t     end            = begin + 1;
                        while (end < transparentDraws.size() && transparentDraws[end].draw.depth.write == runWritesDepth)
                            ++end;
                        const std::span<ResolvedRasterDraw> run(transparentDraws.data() + begin, end - begin);
                        bool                                runUsesDepthAttachment = false;
                        for (const auto &td : run)
                            runUsesDepthAttachment |= td.draw.depth.test || td.draw.depth.write;

                        FrameRasterPass transparentPass;
                        transparentPass.color        = color;
                        transparentPass.load         = LoadOp::LOAD;
                        transparentPass.profileLabel = "scene.transparent";
                        if (activeDepth.graph != 0 && runUsesDepthAttachment) {
                            transparentPass.depth =
                                RasterDepthAttachment{.image = activeDepth, .load = LoadOp::LOAD, .readOnly = !runWritesDepth};
                        }
                        const auto boundTransparent = BindTransparentDraws(context, transparentParams, unjitteredOpaque, run, sceneColorSnapshot,
                                                                           activeDepth, lighting, environment, gi, skinningCache, materialSchemaCache,
                                                                           transparentPass.draws);
                        if (std::holds_alternative<FrameError>(boundTransparent))
                            return boundTransparent;
                        orientDepth(transparentPass.draws);
                        if (const auto result = context.Raster(std::move(transparentPass)); std::holds_alternative<FrameError>(result))
                            return result;
                        begin = end;
                    }
                    return FrameOperationComplete{};
                };
                if (temporalSession) {
                    // Measure before TSAA resolve per ISceneExtensionFeature::MeasureSceneColor contract.
                    if (const auto measured = MeasureSceneExtensions(context, extensionView, color, sceneDepth, target->output.extent, medium,
                                                                     mediumLighting, settings.referenceMedium != 0, hdr, temporalResponse);
                        std::holds_alternative<FrameError>(measured)) {
                        return measured;
                    }
                    const bool runPostTsaaTransparent = !transparentDraws.empty() && settings.tsaa.debug == SceneTsaaDebug::COMPOSITE;
                    const auto resolvedColor          = tsaaRenderer.Resolve(context, *temporalSession, color, sceneDepth, temporalResponse,
                                                                             unknownResponse, runPostTsaaTransparent);
                    if (const auto *error = std::get_if<FrameError>(&resolvedColor))
                        return *error;
                    color = std::get<GraphImageHandle>(resolvedColor);
                    if (runPostTsaaTransparent) {
                        if (transparentNeedsDepth) {
                            if (const auto stableReady = ensureStableDepth(); std::holds_alternative<FrameError>(stableReady))
                                return stableReady;
                        }
                        if (const auto result = renderTransparent(transparentNeedsDepth ? overlayDepth : sceneDepth);
                            std::holds_alternative<FrameError>(result))
                            return result;
                    }
                } else {
                    if (const auto result = renderTransparent(sceneDepth); std::holds_alternative<FrameError>(result))
                        return result;
                    if (const auto measured = MeasureSceneExtensions(context, extensionView, color, sceneDepth, target->output.extent, medium,
                                                                     mediumLighting, settings.referenceMedium != 0, hdr, temporalResponse);
                        std::holds_alternative<FrameError>(measured)) {
                        return measured;
                    }
                }
                if (hdr) {
                    if (settings.bloom.enabled && settings.bloom.intensity > 0.f) {
                        const auto bloomed =
                            bloomRenderer.Apply(context, color, target->output.extent, hdrColorFormat, settings.bloom, SceneExposureLog2(settings));
                        if (const auto *error = std::get_if<FrameError>(&bloomed))
                            return *error;
                        color = std::get<GraphImageHandle>(bloomed);
                    }
                    rendered = ToneMap(context, *target, color, settings);
                    if (std::holds_alternative<FrameError>(rendered))
                        return rendered;
                }
                if (temporalSession && !selected.empty()) {
                    if (const auto stableReady = ensureStableDepth(); std::holds_alternative<FrameError>(stableReady))
                        return stableReady;
                }
                const auto highlighted =
                    highlights.Render(context, *target, stableProjection, overlayDepth, view.view.depthMode, highlight.style, selected);
                if (std::holds_alternative<FrameError>(highlighted))
                    return highlighted;
                return context.Export(target->color);
            }

            void OnFrameSubmitted(uint64_t sequence) override
            {
                skinningCache.clear();
                skinningCacheGraph = 0;
                giRenderer.OnFrameSubmitted(sequence);
                tsaaRenderer.OnFrameSubmitted(sequence);
            }

            void OnFrameDiscarded(uint64_t sequence) override
            {
                skinningCache.clear();
                skinningCacheGraph = 0;
                tsaaRenderer.OnFrameDiscarded(sequence);
            }
            void OnViewDestroyed(ViewId view) override
            {
                tsaaRenderer.OnViewDestroyed(view);
            }
            void OnSceneDestroyed(SceneId scene) override
            {
                tsaaRenderer.OnSceneDestroyed(scene);
            }
            void OnEnabledChanged(bool) override
            {
                skinningCache.clear();
                skinningCacheGraph = 0;
                materialSchemaCache.Clear();
                materialBindingCache.Clear();
                tsaaRenderer.Reset();
            }
            void OnRetired() override
            {
                skinningCache.clear();
                skinningCacheGraph = 0;
                materialSchemaCache.Clear();
                materialBindingCache.Clear();
                highlights.Reset();
                preparedInfo.reset();
                shadowSampler.Reset(nullptr);
                toneMapShader.Reset(nullptr);
                environmentRenderer.Reset();
                giRenderer.Reset();
                tsaaRenderer.Reset();
                bloomRenderer.Reset();
                transparentRenderer.Reset();
                pointClampSampler.Reset(nullptr);
                toneMapSampler.Reset(nullptr);
            }

        private:
            std::optional<FrameError> ReadViewSettings(const FrameBuildInputs &inputs,
                                                       ViewportId              output,
                                                       SceneViewSettings      &settings,
                                                       SceneEnvironmentInputs &environmentImages) const
            {
                bool settingsFound = false;
                for (const auto &input : inputs.prepared->extensions) {
                    if (input.feature != name) {
                        continue;
                    }
                    if (IsSceneHighlightInput(input))
                        continue;
                    if (const auto error = Validate(input)) {
                        return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = error->message};
                    }
                    if (input.outputs.front() != output) {
                        continue;
                    }
                    if (settingsFound) {
                        return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Duplicate scene view settings"};
                    }
                    SceneInput sceneInput;
                    std::memcpy(&sceneInput, input.bytes.data(), sizeof(sceneInput));
                    if (const auto error = ReadSceneSettings(sceneInput, settings))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
                    for (size_t i = 0; i < environmentImages.size(); ++i) {
                        if (sceneInput.images[i] != 0u) {
                            environmentImages[i] = input.resources[sceneInput.images[i] - 1];
                        }
                    }
                    settingsFound = true;
                }
                return {};
            }

            static FrameOperationResult BindPerDrawSets(FrameGraphBuildContext                 &context,
                                                        ResolvedRasterDraw                     &resolvedDraw,
                                                        const FrameBindingGroupUse             &set0,
                                                        const FrameBindingGroupUse             &set1,
                                                        SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                        SceneMaterialReflectionCache           &materialSchemaCache,
                                                        const char                             *errorPrefix)
            {
                auto       &draw       = resolvedDraw.draw;
                const auto &reflection = draw.shader->GetReflection();
                const auto  find       = [&](auto slot) {
                    return std::find_if(reflection.resources.begin(), reflection.resources.end(),
                                        [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                };
                const shared::SceneBatchParams batch{.world = resolvedDraw.world};
                const auto                     batchResource = find(shared::SceneBatchBindings::gSceneBatch);
                PassResourceBindings           batchBindings(shared::GetSceneBatchReflection());
                if (batchResource != reflection.resources.end()) {
                    if (const auto result = batchBindings.UniformData(shared::SceneBatchBindings::gSceneBatch, batch, batchResource->type);
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                }
                const auto materialSchema =
                    SceneMaterialSchemaRef(draw.shader, resolvedDraw.material, materialSchemaCache, context.GetInputs().lease.context.deviceEpoch);
                if (const auto *error = std::get_if<FrameError>(&materialSchema))
                    return *error;
                PassResourceBindings material(*std::get<const ShaderReflection *>(materialSchema));
                if (const auto result = BindSceneMaterial(context, resolvedDraw.material, material); std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                PassResourceBindings surface(shared::GetSceneSurfaceBatchReflection());
                const auto           surfaceResource = find(shared::SceneSurfaceBatchBindings::gSceneSurface);
                if (surfaceResource != reflection.resources.end()) {
                    const shared::SceneSurfaceParams surfaceParams{{static_cast<float>(resolvedDraw.receiveShadow), 0, 0, 0}};
                    if (const auto result = surface.UniformData(shared::SceneSurfaceBatchBindings::gSceneSurface, surfaceParams, surfaceResource->type);
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                }
                PassResourceBindings skinning(shared::GetSkinningBatchReflection());
                if (const auto result = BindSkinning(context, resolvedDraw, skinning, skinningCache); std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                draw.groups[0] = set0;
                draw.groups[1] = set1;
                constexpr uint32_t          kPerDrawSetMask = (1u << 2) | (1u << 3);
                const PassResourceBindings *perDrawGroups[]{&batchBindings, &material, &surface, &skinning};
                if (const auto  result = PassResourceBindings::ApplySets(context, draw.shader, kPerDrawSetMask, perDrawGroups, draw.groups);
                    const auto *error  = std::get_if<FrameError>(&result)) {
                    return FrameError{.code = error->code, .message = std::string(errorPrefix) + error->message};
                }
                return FrameOperationComplete{};
            }

            static FrameOperationResult BindDraws(FrameGraphBuildContext                 &context,
                                                  const shared::OpaquePassParams         &params,
                                                  std::span<ResolvedRasterDraw>           draws,
                                                  const PassResourceBindings             &lighting,
                                                  const PassResourceBindings             &environment,
                                                  const PassResourceBindings             &gi,
                                                  SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                  SceneMaterialReflectionCache           &materialSchemaCache,
                                                  SamplerPtr                             &pointClampSampler,
                                                  SceneMaterialBindingCache              &materialBindingCache,
                                                  std::vector<RasterDraw>                &boundDraws)
            {
                struct PassBindings {
                    PassResourceBindings bindings{shared::GetOpaquePassReflection()};
                    bool                 ready = false;
                };
                struct HoistedPassSets {
                    const Shader                            *shader = nullptr;
                    FrameBindingGroupUse                     set0, set1;
                    bool                                     batchSetValidated = false;
                    bool                                     batchSetFastPath  = false;
                    bool                                     hasBatch          = false;
                    bool                                     hasSurface        = false;
                    ShaderResourceType                       batchType         = ShaderResourceType::UNIFORM_BUFFER;
                    ShaderResourceType                       surfaceType       = ShaderResourceType::UNIFORM_BUFFER;
                    std::shared_ptr<const UniformUploadPlan> batchPlan;
                    std::shared_ptr<const UniformUploadPlan> surfacePlan;
                    std::array<std::optional<RasterUniformBinding>, 2> surfaceBindings;
                };
                struct HoistedMaterialSet {
                    uint64_t                        hash   = 0;
                    const Shader                   *shader = nullptr;
                    const RenderMaterialParameters *params = nullptr;
                    FrameBindingGroupUse            group;
                };
                std::array<PassBindings, 2>     passes;
                std::vector<HoistedPassSets>    hoistedSets;
                std::vector<HoistedMaterialSet> hoistedMaterials;
                std::vector<std::byte>          encodedScratch;
                PassResourceBindings            global(shared::GetGlobalBlockReflection());
                const bool                      needsPointSampler = AnyDrawUsesSlot(
                    draws, shared::GlobalBlockBindings::gPointClampSampler.set, shared::GlobalBlockBindings::gPointClampSampler.binding);
                if (const auto result = BindGlobal(context, global, pointClampSampler, needsPointSampler);
                    std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                boundDraws.reserve(boundDraws.size() + draws.size());
                constexpr uint32_t kInvariantSetMask = (1u << 0) | (1u << 1);
                constexpr uint32_t kBatchSet         = shared::SceneBatchBindings::gSceneBatch.set;
                constexpr uint32_t kBatchSetMask     = (1u << kBatchSet);
                const uint64_t     batchFp           = ShaderCpuSchemaFingerprint(shared::SceneBatchParams::Schema());
                const uint64_t     surfaceFp         = ShaderCpuSchemaFingerprint(shared::SceneSurfaceParams::Schema());
                for (auto &resolvedDraw : draws) {
                    const auto &reflection = resolvedDraw.draw.shader->GetReflection();
                    const auto  find       = [&](auto slot) {
                        return std::find_if(reflection.resources.begin(), reflection.resources.end(),
                                            [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                    };
                    auto hoistedIt = std::ranges::find(hoistedSets, resolvedDraw.draw.shader.Get(), &HoistedPassSets::shader);
                    if (hoistedIt == hoistedSets.end()) {
                        SKY_PROFILE_NAME("BindDraws::HoistPass")
                        const auto passResource = find(shared::OpaquePassBindings::gOpaquePass);
                        const auto passIndex    = static_cast<size_t>(passResource != reflection.resources.end() &&
                                                                   passResource->type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC);
                        auto      &passBindings = passes[passIndex].bindings;
                        auto      &ready        = passes[passIndex].ready;
                        if (passResource != reflection.resources.end() && !ready) {
                            const auto result = passBindings.UniformData(shared::OpaquePassBindings::gOpaquePass, params, passResource->type);
                            if (std::holds_alternative<FrameError>(result)) {
                                return result;
                            }
                            ready = true;
                        }
                        const PassResourceBindings *invariantGroups[]{&global, &passBindings, &lighting, &environment, &gi};
                        FrameBindingGroups          groups{};
                        if (const auto  result = PassResourceBindings::ApplySets(context, resolvedDraw.draw.shader, kInvariantSetMask, invariantGroups, groups);
                            const auto *error  = std::get_if<FrameError>(&result)) {
                            return FrameError{.code = error->code, .message = "Shader does not match the scene pass declarations: " + error->message};
                        }
                        hoistedSets.push_back({resolvedDraw.draw.shader.Get(), std::move(groups[0]), std::move(groups[1])});
                        hoistedIt = hoistedSets.end() - 1;
                    }
                    auto &draw = resolvedDraw.draw;
                    draw.groups[0] = hoistedIt->set0;
                    draw.groups[1] = hoistedIt->set1;

                    // Hoist material set per unique (shader, RenderMaterialParameters) within the pass.
                    constexpr uint32_t kMaterialSet = shared::MaterialBlockBindings::gMaterial.set;
                    const uint64_t     matHash      = HashMaterialBindingKey(*draw.shader, resolvedDraw.material);
                    auto               matIt        = std::ranges::find_if(hoistedMaterials, [&](const HoistedMaterialSet &entry) {
                        return entry.hash == matHash && entry.shader == draw.shader.Get() && SameMaterialParams(*entry.params, resolvedDraw.material);
                    });
                    if (matIt == hoistedMaterials.end()) {
                        SKY_PROFILE_NAME("BindDraws::HoistMaterial")
                        auto resolvedMat = ResolveMaterialSet(context, draw.shader, resolvedDraw.material, materialSchemaCache, materialBindingCache, true);
                        if (const auto *error = std::get_if<FrameError>(&resolvedMat))
                            return *error;
                        hoistedMaterials.push_back(
                            {matHash, draw.shader.Get(), &resolvedDraw.material, std::move(std::get<FrameBindingGroupUse>(resolvedMat))});
                        matIt = hoistedMaterials.end() - 1;
                    }
                    draw.groups[kMaterialSet] = matIt->group;

                    // Per-draw batch set: validate full schema on first draw per shader, then fast-path non-skinned draws with cached uniform plans.
                    const shared::SceneBatchParams batch{.world = resolvedDraw.world};
                    if (hoistedIt->batchSetFastPath && !resolvedDraw.skinning) {
                        SKY_PROFILE_NAME("BindDraws::BatchFast")
                        RasterBindingDraft batchDraft;
                        if (hoistedIt->hasBatch) {
                            const auto encoded  = EncodeUniformWithPlan(*hoistedIt->batchPlan, std::as_bytes(std::span{&batch, 1}), encodedScratch);
                            auto       uploaded = context.WriteUniform(shared::SceneBatchBindings::gSceneBatch.set,
                                                                 shared::SceneBatchBindings::gSceneBatch.binding, encoded, hoistedIt->batchType);
                            if (const auto *error = std::get_if<FrameError>(&uploaded))
                                return *error;
                            batchDraft.uniforms.push_back(std::get<RasterUniformBinding>(uploaded));
                        }
                        if (hoistedIt->hasSurface) {
                            const size_t idx = resolvedDraw.receiveShadow ? 1u : 0u;
                            if (!hoistedIt->surfaceBindings[idx]) {
                                const shared::SceneSurfaceParams surfaceParams{{static_cast<float>(resolvedDraw.receiveShadow), 0, 0, 0}};
                                const auto encoded =
                                    EncodeUniformWithPlan(*hoistedIt->surfacePlan, std::as_bytes(std::span{&surfaceParams, 1}), encodedScratch);
                                auto uploaded = context.WriteUniform(shared::SceneSurfaceBatchBindings::gSceneSurface.set,
                                                                     shared::SceneSurfaceBatchBindings::gSceneSurface.binding, encoded,
                                                                     hoistedIt->surfaceType);
                                if (const auto *error = std::get_if<FrameError>(&uploaded))
                                    return *error;
                                hoistedIt->surfaceBindings[idx] = std::get<RasterUniformBinding>(uploaded);
                            }
                            batchDraft.uniforms.push_back(*hoistedIt->surfaceBindings[idx]);
                        }
                        if (!batchDraft.uniforms.empty()) {
                            auto interned = context.InternBindingGroup(draw.shader, kBatchSet, std::move(batchDraft));
                            if (const auto *error = std::get_if<FrameError>(&interned))
                                return *error;
                            draw.groups[kBatchSet] = std::move(std::get<FrameBindingGroupUse>(interned));
                        }
                    } else {
                        SKY_PROFILE_NAME("BindDraws::BatchSlow")
                        const auto           batchResource = find(shared::SceneBatchBindings::gSceneBatch);
                        PassResourceBindings batchBindings(shared::GetSceneBatchReflection());
                        if (batchResource != reflection.resources.end()) {
                            if (const auto result = batchBindings.UniformData(shared::SceneBatchBindings::gSceneBatch, batch, batchResource->type);
                                std::holds_alternative<FrameError>(result)) {
                                return result;
                            }
                        }
                        PassResourceBindings surface(shared::GetSceneSurfaceBatchReflection());
                        const auto           surfaceResource = find(shared::SceneSurfaceBatchBindings::gSceneSurface);
                        if (surfaceResource != reflection.resources.end()) {
                            const shared::SceneSurfaceParams surfaceParams{{static_cast<float>(resolvedDraw.receiveShadow), 0, 0, 0}};
                            const auto                       result =
                                surface.UniformData(shared::SceneSurfaceBatchBindings::gSceneSurface, surfaceParams, surfaceResource->type);
                            if (std::holds_alternative<FrameError>(result)) {
                                return result;
                            }
                        }
                        PassResourceBindings skinning(shared::GetSkinningBatchReflection());
                        if (const auto result = BindSkinning(context, resolvedDraw, skinning, skinningCache); std::holds_alternative<FrameError>(result)) {
                            return result;
                        }
                        const PassResourceBindings *perDrawGroups[]{&batchBindings, &surface, &skinning};
                        if (const auto  result = PassResourceBindings::ApplySets(context, draw.shader, kBatchSetMask, perDrawGroups, draw.groups);
                            const auto *error  = std::get_if<FrameError>(&result)) {
                            return FrameError{.code = error->code, .message = "Shader does not match the scene pass declarations: " + error->message};
                        }
                        if (!hoistedIt->batchSetValidated) {
                            hoistedIt->batchSetValidated = true;
                            bool eligible                = true;
                            for (const auto &res : reflection.resources) {
                                if (res.set != kBatchSet)
                                    continue;
                                if (res.binding == shared::SceneBatchBindings::gSceneBatch.binding) {
                                    hoistedIt->hasBatch  = true;
                                    hoistedIt->batchType = res.type;
                                    std::string err;
                                    hoistedIt->batchPlan =
                                        draw.shader->GetUniformPlan(res.set, res.binding, shared::SceneBatchParams::Schema(), batchFp, err);
                                    eligible = eligible && static_cast<bool>(hoistedIt->batchPlan);
                                } else if (res.binding == shared::SceneSurfaceBatchBindings::gSceneSurface.binding) {
                                    hoistedIt->hasSurface  = true;
                                    hoistedIt->surfaceType = res.type;
                                    std::string err;
                                    hoistedIt->surfacePlan =
                                        draw.shader->GetUniformPlan(res.set, res.binding, shared::SceneSurfaceParams::Schema(), surfaceFp, err);
                                    eligible = eligible && static_cast<bool>(hoistedIt->surfacePlan);
                                } else {
                                    eligible = false;
                                }
                            }
                            hoistedIt->batchSetFastPath = eligible;
                        }
                    }
                    boundDraws.push_back(std::move(draw));
                }
                return FrameOperationComplete{};
            }

            FrameOperationResult BindTransparentDraws(FrameGraphBuildContext                 &context,
                                                      const shared::TransparentPassParams    &transparentParams,
                                                      const shared::OpaquePassParams         &opaqueParams,
                                                      std::span<ResolvedRasterDraw>           draws,
                                                      GraphImageHandle                        sceneColor,
                                                      GraphImageHandle                        sceneDepth,
                                                      const PassResourceBindings             &lighting,
                                                      const PassResourceBindings             &environment,
                                                      const PassResourceBindings             &gi,
                                                      SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                      SceneMaterialReflectionCache           &materialSchemaCache,
                                                      std::vector<RasterDraw>                &boundDraws)
            {
                SamplerPtr colorSampler;
                if (AnyDrawUsesSlot(draws, shared::TransparentPassBindings::gSceneColorSampler.set,
                                    shared::TransparentPassBindings::gSceneColorSampler.binding)) {
                    const auto colorSamplerResult = transparentRenderer.EnsureColorSampler(context);
                    if (const auto *error = std::get_if<FrameError>(&colorSamplerResult))
                        return *error;
                    colorSampler = std::get<SamplerPtr>(colorSamplerResult);
                }

                struct HoistedPassSets {
                    const Shader        *shader = nullptr;
                    FrameBindingGroupUse set0, set1;
                };
                std::vector<HoistedPassSets> hoistedSets;
                PassResourceBindings         global(shared::GetGlobalBlockReflection());
                const bool                   needsPointSampler = AnyDrawUsesSlot(
                    draws, shared::GlobalBlockBindings::gPointClampSampler.set, shared::GlobalBlockBindings::gPointClampSampler.binding);
                if (const auto result = BindGlobal(context, global, pointClampSampler, needsPointSampler);
                    std::holds_alternative<FrameError>(result))
                    return result;

                boundDraws.reserve(draws.size());
                constexpr uint32_t kInvariantSetMask = (1u << 0) | (1u << 1);

                for (auto &resolvedDraw : draws) {
                    const auto &reflection = resolvedDraw.draw.shader->GetReflection();
                    const auto  find       = [&](auto slot) {
                        return std::find_if(reflection.resources.begin(), reflection.resources.end(),
                                            [&](const auto &resource) { return resource.set == slot.set && resource.binding == slot.binding; });
                    };
                    auto hoistedIt = std::ranges::find(hoistedSets, resolvedDraw.draw.shader.Get(), &HoistedPassSets::shader);
                    if (hoistedIt == hoistedSets.end()) {
                        PassResourceBindings passBindings(shared::GetTransparentPassReflection());
                        PassResourceBindings opaqueFallback(shared::GetOpaquePassReflection());
                        const auto           slot0 = find(shared::TransparentPassBindings::gTransparentPass);
                        const bool           usesOpaqueSlot0 =
                            slot0 != reflection.resources.end() && slot0->name == shared::GetOpaquePassReflection().resources.front().name;
                        if (slot0 != reflection.resources.end()) {
                            if (usesOpaqueSlot0) {
                                if (const auto result = opaqueFallback.UniformData(shared::OpaquePassBindings::gOpaquePass, opaqueParams, slot0->type);
                                    std::holds_alternative<FrameError>(result))
                                    return result;
                            } else {
                                if (const auto result =
                                        passBindings.UniformData(shared::TransparentPassBindings::gTransparentPass, transparentParams, slot0->type);
                                    std::holds_alternative<FrameError>(result))
                                    return result;
                            }
                        }
                        if (sceneColor.graph != 0 && find(shared::TransparentPassBindings::gSceneColor) != reflection.resources.end()) {
                            if (const auto result = passBindings.Image(shared::TransparentPassBindings::gSceneColor, sceneColor);
                                std::holds_alternative<FrameError>(result))
                                return result;
                        }
                        if (sceneDepth.graph != 0 && find(shared::TransparentPassBindings::gSceneDepth) != reflection.resources.end()) {
                            if (const auto result = passBindings.Image(shared::TransparentPassBindings::gSceneDepth, sceneDepth);
                                std::holds_alternative<FrameError>(result))
                                return result;
                        }
                        if (find(shared::TransparentPassBindings::gSceneColorSampler) != reflection.resources.end()) {
                            if (const auto result = passBindings.Sampler(shared::TransparentPassBindings::gSceneColorSampler, colorSampler);
                                std::holds_alternative<FrameError>(result))
                                return result;
                        }
                        const PassResourceBindings *passGroup = usesOpaqueSlot0 ? &opaqueFallback : &passBindings;
                        const PassResourceBindings *invariantGroups[]{&global, passGroup, &lighting, &environment, &gi};
                        FrameBindingGroups          groups{};
                        if (const auto  result = PassResourceBindings::ApplySets(context, resolvedDraw.draw.shader, kInvariantSetMask, invariantGroups, groups);
                            const auto *error  = std::get_if<FrameError>(&result)) {
                            return FrameError{.code = error->code, .message = "Transparent shader does not match pass declarations: " + error->message};
                        }
                        hoistedSets.push_back({resolvedDraw.draw.shader.Get(), std::move(groups[0]), std::move(groups[1])});
                        hoistedIt = hoistedSets.end() - 1;
                    }
                    if (const auto result = BindPerDrawSets(context, resolvedDraw, hoistedIt->set0, hoistedIt->set1, skinningCache,
                                                            materialSchemaCache, "Transparent shader does not match draw declarations: ");
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    boundDraws.push_back(std::move(resolvedDraw.draw));
                }
                return FrameOperationComplete{};
            }

            FrameOperationResult
            ToneMap(FrameGraphBuildContext &context, const FrameRenderTarget &target, GraphImageHandle color, const SceneViewSettings &settings)
            {
                if (!toneMapShader)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "ToneMap program was not prepared before graph construction"};
                if (!toneMapSampler) {
                    Sampler::Descriptor desc;
                    desc.minFilter    = desc.magFilter = Filter::NEAREST;
                    desc.mipmapMode   = MipFilter::NEAREST;
                    desc.addressModeU = desc.addressModeV = desc.addressModeW = WrapMode::CLAMP_TO_EDGE;
                    const auto created                                        = context.CreateSampler(desc);
                    if (const auto *error = std::get_if<FrameError>(&created)) {
                        return *error;
                    }
                    toneMapSampler = std::get<SamplerPtr>(created);
                }
                const auto                  format = target.output.format;
                const bool                  srgb   = format == PixelFormat::RGBA8_SRGB || format == PixelFormat::BGRA8_SRGB;
                const shared::ToneMapParams params{static_cast<uint32_t>(settings.toneMap),
                                                   {1.f / static_cast<float>(target.output.extent.width),
                                                    1.f / static_cast<float>(target.output.extent.height), SceneExposureLog2(settings),
                                                    srgb ? 0.f : 1.f}};
                PassResourceBindings        bindings(shared::GetToneMapPassReflection());
                auto                        result = bindings.UniformData(shared::ToneMapPassBindings::gToneMap, params);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                result = bindings.Image(shared::ToneMapPassBindings::gHdrColor, color);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                result = bindings.Sampler(shared::ToneMapPassBindings::gHdrSampler, toneMapSampler);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                RasterDraw draw;
                draw.shader              = toneMapShader;
                draw.command.vertexCount = 3;
                draw.scissor.extent      = target.output.extent;
                const PassResourceBindings *groups[]{&bindings};
                result = PassResourceBindings::Apply(context, draw, groups);
                if (std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                FrameRasterPass pass;
                pass.color        = target.color;
                pass.profileLabel = "scene.tonemap";
                pass.draws.push_back(std::move(draw));
                return context.Fullscreen(std::move(pass));
            }
            static FrameOperationResult BindShadowDraws(FrameGraphBuildContext                 &context,
                                                        std::span<ResolvedRasterDraw>           casters,
                                                        const Matrix4                          &projection,
                                                        SceneTsaaRenderer::SkinningUploadCache &skinningCache,
                                                        SceneMaterialReflectionCache           &materialSchemaCache,
                                                        SamplerPtr                             &pointClampSampler,
                                                        SceneMaterialBindingCache              &materialBindingCache,
                                                        std::vector<RasterDraw>                &draws)
            {
                struct HoistedPassSets {
                    const Shader                            *shader = nullptr;
                    FrameBindingGroupUse                     set0, set1;
                    bool                                     batchSetValidated = false;
                    bool                                     batchSetFastPath  = false;
                    bool                                     hasBatch          = false;
                    ShaderResourceType                       batchType         = ShaderResourceType::UNIFORM_BUFFER;
                    std::shared_ptr<const UniformUploadPlan> batchPlan;
                };
                struct HoistedMaterialSet {
                    uint64_t                        hash   = 0;
                    const Shader                   *shader = nullptr;
                    const RenderMaterialParameters *params = nullptr;
                    FrameBindingGroupUse            group;
                };
                std::vector<HoistedPassSets>    hoistedSets;
                std::vector<HoistedMaterialSet> hoistedMaterials;
                std::vector<std::byte>          encodedScratch;
                PassResourceBindings            pass(shared::GetShadowPassReflection());
                PassResourceBindings            global(shared::GetGlobalBlockReflection());
                const bool                      needsPointSampler = AnyDrawUsesSlot(
                    casters, shared::GlobalBlockBindings::gPointClampSampler.set, shared::GlobalBlockBindings::gPointClampSampler.binding);
                if (const auto result = BindGlobal(context, global, pointClampSampler, needsPointSampler);
                    std::holds_alternative<FrameError>(result)) {
                    return result;
                }
                const auto written = pass.UniformData(shared::ShadowPassBindings::gShadowPass, shared::ShadowPassParams{projection});
                if (std::holds_alternative<FrameError>(written)) {
                    return written;
                }
                constexpr uint32_t          kInvariantSetMask = (1u << 0) | (1u << 1);
                constexpr uint32_t          kBatchSet         = shared::SceneBatchBindings::gSceneBatch.set;
                constexpr uint32_t          kBatchSetMask     = (1u << kBatchSet);
                const uint64_t              batchFp           = ShaderCpuSchemaFingerprint(shared::SceneBatchParams::Schema());
                const PassResourceBindings *invariantGroups[]{&global, &pass};
                draws.reserve(draws.size() + casters.size());
                for (auto &caster : casters) {
                    auto &draw      = caster.draw;
                    auto  hoistedIt = std::ranges::find(hoistedSets, draw.shader.Get(), &HoistedPassSets::shader);
                    if (hoistedIt == hoistedSets.end()) {
                        FrameBindingGroups groups{};
                        if (const auto applied = PassResourceBindings::ApplySets(context, draw.shader, kInvariantSetMask, invariantGroups, groups);
                            std::holds_alternative<FrameError>(applied)) {
                            return applied;
                        }
                        hoistedSets.push_back({draw.shader.Get(), std::move(groups[0]), std::move(groups[1])});
                        hoistedIt = hoistedSets.end() - 1;
                    }
                    draw.groups[0] = hoistedIt->set0;
                    draw.groups[1] = hoistedIt->set1;

                    constexpr uint32_t kMaterialSet = shared::MaterialBlockBindings::gMaterial.set;
                    const uint64_t     matHash      = HashMaterialBindingKey(*draw.shader, caster.material);
                    auto               matIt        = std::ranges::find_if(hoistedMaterials, [&](const HoistedMaterialSet &entry) {
                        return entry.hash == matHash && entry.shader == draw.shader.Get() && SameMaterialParams(*entry.params, caster.material);
                    });
                    if (matIt == hoistedMaterials.end()) {
                        auto resolvedMat = ResolveMaterialSet(context, draw.shader, caster.material, materialSchemaCache, materialBindingCache, false);
                        if (const auto *error = std::get_if<FrameError>(&resolvedMat))
                            return *error;
                        hoistedMaterials.push_back(
                            {matHash, draw.shader.Get(), &caster.material, std::move(std::get<FrameBindingGroupUse>(resolvedMat))});
                        matIt = hoistedMaterials.end() - 1;
                    }
                    draw.groups[kMaterialSet] = matIt->group;

                    const shared::SceneBatchParams batchData{.world = caster.world};
                    if (hoistedIt->batchSetFastPath && !caster.skinning) {
                        if (hoistedIt->hasBatch) {
                            const auto encoded  = EncodeUniformWithPlan(*hoistedIt->batchPlan, std::as_bytes(std::span{&batchData, 1}), encodedScratch);
                            auto       uploaded = context.WriteUniform(shared::SceneBatchBindings::gSceneBatch.set,
                                                                 shared::SceneBatchBindings::gSceneBatch.binding, encoded, hoistedIt->batchType);
                            if (const auto *error = std::get_if<FrameError>(&uploaded))
                                return *error;
                            RasterBindingDraft batchDraft;
                            batchDraft.uniforms.push_back(std::get<RasterUniformBinding>(uploaded));
                            auto interned = context.InternBindingGroup(draw.shader, kBatchSet, std::move(batchDraft));
                            if (const auto *error = std::get_if<FrameError>(&interned))
                                return *error;
                            draw.groups[kBatchSet] = std::move(std::get<FrameBindingGroupUse>(interned));
                        }
                    } else {
                        const auto &reflection    = draw.shader->GetReflection();
                        const auto  batchResource = std::ranges::find_if(reflection.resources, [](const auto &res) {
                            return res.set == shared::SceneBatchBindings::gSceneBatch.set &&
                                   res.binding == shared::SceneBatchBindings::gSceneBatch.binding;
                        });
                        PassResourceBindings batch(shared::GetSceneBatchReflection());
                        if (batchResource != reflection.resources.end()) {
                            const auto result = batch.UniformData(shared::SceneBatchBindings::gSceneBatch, batchData, batchResource->type);
                            if (std::holds_alternative<FrameError>(result)) {
                                return result;
                            }
                        }
                        PassResourceBindings skinning(shared::GetSkinningBatchReflection());
                        if (const auto skinResult = BindSkinning(context, caster, skinning, skinningCache);
                            std::holds_alternative<FrameError>(skinResult)) {
                            return skinResult;
                        }
                        const PassResourceBindings *perDrawGroups[]{&batch, &skinning};
                        const auto                  applied = PassResourceBindings::ApplySets(context, draw.shader, kBatchSetMask, perDrawGroups, draw.groups);
                        if (std::holds_alternative<FrameError>(applied)) {
                            return applied;
                        }
                        if (!hoistedIt->batchSetValidated) {
                            hoistedIt->batchSetValidated = true;
                            bool eligible                = true;
                            for (const auto &res : draw.shader->GetReflection().resources) {
                                if (res.set != kBatchSet)
                                    continue;
                                if (res.binding == shared::SceneBatchBindings::gSceneBatch.binding) {
                                    hoistedIt->hasBatch  = true;
                                    hoistedIt->batchType = res.type;
                                    std::string err;
                                    hoistedIt->batchPlan =
                                        draw.shader->GetUniformPlan(res.set, res.binding, shared::SceneBatchParams::Schema(), batchFp, err);
                                    eligible = eligible && static_cast<bool>(hoistedIt->batchPlan);
                                } else {
                                    eligible = false;
                                }
                            }
                            hoistedIt->batchSetFastPath = eligible;
                        }
                    }
                    draws.push_back(std::move(draw));
                }
                return FrameOperationComplete{};
            }
            const GlobalVariantLayout &PipelineLayout()
            {
                if (!pipelineReady) {
                    pipelineReady = (shaders.mode == ShaderResourceMode::PRODUCTS && shaders.products)
                                        ? pipelineLayout.LoadPublished(*shaders.products, &pipelineError)
                                        : pipelineLayout.Load(*shaders.sources, "aurora/config/pipeline_variants.slang", &pipelineError);
                }
                return pipelineLayout;
            }
            ShaderVariant PipelineValues(const SceneViewSettings      &settings,
                                         const SceneEnvironmentInputs &environment,
                                         const PreparedViewData       &view,
                                         bool                          dynamicSky)
            {
                bool shadows = false;
                if (!view.shadowCasters.empty()) {
                    shadows = std::ranges::any_of(view.lights, [](const PreparedPointLight &source) {
                        return source.light.kind == RenderLightKind::DIRECTIONAL && source.light.castShadow;
                    });
                }
                const bool ibl = settings.environmentEnabled &&
                                 (dynamicSky || (std::ranges::any_of(environment, [](const auto &image) { return image.has_value(); }) &&
                                                 settings.environmentIntensity > 0));
                ShaderVariant values;
                for (const auto &entry : PipelineLayout().schema.entries) {
                    uint32_t value = entry.defaultValue;
                    if (entry.key == Name("SHADOWS")) {
                        value = shadows ? 1u : 0u;
                    } else if (entry.key == Name("IBL")) {
                        value = ibl ? 1u : 0u;
                    }
                    if (value != entry.defaultValue) {
                        values.entries.push_back({entry.key, value});
                    }
                }
                return values;
            }
            FrameOperationResult BuildLighting(FrameGraphBuildContext &context,
                                               const PreparedViewData &view,
                                               API                     backend,
                                               PassResourceBindings   &bindings,
                                               const ShaderVariant    &pipelineValues)
            {
                shared::SceneLightingParams params{};
                if (view.lights.size() > std::size(params.positions)) {
                    return FrameError{.code = FrameErrorCode::UNSUPPORTED, .message = "Scene lighting supports at most eight active lights per view"};
                }
                params.lightCount.x         = static_cast<float>(view.lights.size());
                params.shadowViewProjection = RenderIdentityMatrix();
                params.shadowControl        = {0, .00005f, backend == API::VULKAN ? 1.f : -1.f, 0};
                for (size_t i = 0; i < view.lights.size(); ++i) {
                    const auto &source = view.lights[i];
                    const auto &light  = source.light;
                    if (light.unit >= RenderLightUnit::END || (light.unit == RenderLightUnit::PHOTOMETRIC && light.intensity > 1.e9f))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid light unit or photometric intensity"};
                    auto direction = light.direction;
                    if (light.kind != RenderLightKind::POINT) {
                        const double length = std::sqrt((double(direction.x) * direction.x) + (double(direction.y) * direction.y) +
                                                        (double(direction.z) * direction.z));
                        if (!std::isfinite(length) || length < 1e-6) {
                            return FrameError{.code    = FrameErrorCode::INVALID_ARGUMENT,
                                              .message = "Directional and spot lights require a nonzero finite direction"};
                        }
                        direction = {static_cast<float>(direction.x / length), static_cast<float>(direction.y / length),
                                     static_cast<float>(direction.z / length)};
                    }
                    if (!std::isfinite(light.color.x * light.intensity) || !std::isfinite(light.color.y * light.intensity) ||
                        !std::isfinite(light.color.z * light.intensity)) {
                        return FrameError{.code = FrameErrorCode::INVALID_ARGUMENT, .message = "Light radiance exceeds the finite range"};
                    }
                    params.positions[i]     = {source.position.x, source.position.y, source.position.z, light.range};
                    params.directions[i]    = {direction.x, direction.y, direction.z, static_cast<float>(light.kind)};
                    const bool   physical   = light.unit == RenderLightUnit::PHOTOMETRIC;
                    const double luminance  = double(light.color.x) * .2126 + double(light.color.y) * .7152 + double(light.color.z) * .0722;
                    const double colorScale = physical && luminance > 0 ? 1. / luminance : 1.;
                    params.colors[i]        = {static_cast<float>(light.color.x * colorScale), static_cast<float>(light.color.y * colorScale),
                                               static_cast<float>(light.color.z * colorScale), light.intensity};
                    params.cones[i]         = {std::cos(light.innerConeAngle), std::cos(light.outerConeAngle), physical ? 1.f : 0.f,
                                       physical ? 1.f / PHYSICAL_LUMINANCE_SCALE : 1.f};
                    if ((params.shadowControl.x == 0.0f) && light.kind == RenderLightKind::DIRECTIONAL && light.castShadow &&
                        !view.shadowCasters.empty()) {
                        const auto projected = ShadowProjection(view, direction);
                        if (const auto *error = std::get_if<FrameError>(&projected)) {
                            return *error;
                        }
                        params.shadowControl.x      = static_cast<float>(i + 1);
                        params.shadowViewProjection = std::get<Matrix4>(projected);
                    }
                }
                const uint32_t    resolution = (params.shadowControl.x != 0.0f) ? 2048 : 1;
                Image::Descriptor desc;
                desc.format      = PixelFormat::D32;
                desc.extent      = {.width = resolution, .height = resolution, .depth = 1};
                desc.usage       = ImageUsageFlagBit::DEPTH_STENCIL | ImageUsageFlagBit::SAMPLED;
                const auto image = context.CreateImage(desc);
                if (const auto *error = std::get_if<FrameError>(&image)) {
                    return *error;
                }
                if (params.shadowControl.x != 0.0f) {
                    FrameRasterPass shadow;
                    shadow.depth  = RasterDepthAttachment{.image = std::get<GraphImageHandle>(image)};
                    auto resolved =
                        context.ResolveDraws(Name("shadow"), {.offset = {.x = 0, .y = 0}, .extent = {.width = resolution, .height = resolution}},
                                             PreparedDrawList::SHADOW_CASTERS, &pipelineValues);
                    if (const auto *error = std::get_if<FrameError>(&resolved)) {
                        return *error;
                    }
                    if (const auto result = BindShadowDraws(context, std::get<std::vector<ResolvedRasterDraw>>(resolved), params.shadowViewProjection,
                                                            skinningCache, materialSchemaCache, pointClampSampler, materialBindingCache, shadow.draws);
                        std::holds_alternative<FrameError>(result)) {
                        return result;
                    }
                    const auto raster = context.Raster(std::move(shadow));
                    if (std::holds_alternative<FrameError>(raster)) {
                        return raster;
                    }
                } else {
                    ClearImagePass clear;
                    clear.image        = std::get<GraphImageHandle>(image);
                    clear.depth        = 1.f;
                    clear.profileLabel = "scene.shadow.clear";
                    const auto cleared = context.ClearImage(std::move(clear));
                    if (std::holds_alternative<FrameError>(cleared)) {
                        return cleared;
                    }
                }
                if (!shadowSampler) {
                    Sampler::Descriptor sampler;
                    sampler.minFilter = sampler.magFilter = Filter::NEAREST;
                    sampler.mipmapMode                    = MipFilter::NEAREST;
                    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = WrapMode::CLAMP_TO_EDGE;
                    const auto created                                                 = context.CreateSampler(sampler);
                    if (const auto *error = std::get_if<FrameError>(&created)) {
                        return *error;
                    }
                    shadowSampler = std::get<SamplerPtr>(created);
                }
                const auto written = bindings.UniformData(shared::SceneLightingPassBindings::gSceneLighting, params);
                if (std::holds_alternative<FrameError>(written)) {
                    return written;
                }
                const auto bound = bindings.Image(shared::SceneLightingPassBindings::gShadowImage, std::get<GraphImageHandle>(image));
                if (std::holds_alternative<FrameError>(bound)) {
                    return bound;
                }
                return bindings.Sampler(shared::SceneLightingPassBindings::gShadowSampler, shadowSampler);
            }
            Name                      name;
            ShaderResources           shaders;
            SamplerPtr                shadowSampler;
            SamplerPtr                        pointClampSampler;
            ShaderPtr                         toneMapShader;
            std::optional<RendererInfo>       preparedInfo;
            SamplerPtr                        toneMapSampler;
            SceneEnvironmentRenderer          environmentRenderer;
            SceneHighlightRenderer            highlights;
            SceneGiRenderer                   giRenderer;
            SceneTsaaRenderer                 tsaaRenderer;
            SceneBloomRenderer                bloomRenderer;
            SceneTransparentRenderer          transparentRenderer;
            DeviceFrameLease                       skinningCacheLease{};
            uint64_t                               skinningCacheGraph = 0;
            SceneTsaaRenderer::SkinningUploadCache skinningCache;
            SceneMaterialReflectionCache           materialSchemaCache;
            SceneMaterialBindingCache              materialBindingCache;
            GlobalVariantLayout                    pipelineLayout;
            bool                              pipelineReady = false;
            std::string                       pipelineError;
        };
    } // namespace

    std::optional<RendererError> ValidateSceneExposure(const SceneViewSettings &settings)
    {
        if (const auto error = ValidateSceneTsaa(settings.tsaa))
            return error;
        if (settings.tsaa.mode != SceneTsaaMode::NONE && !settings.hdr)
            return RendererError{RendererErrorCode::UNSUPPORTED, "TSAA requires HDR scene rendering"};
        if (const auto error = ValidateSceneBloom(settings.bloom))
            return error;
        if (settings.bloom.enabled && !settings.hdr)
            return RendererError{RendererErrorCode::UNSUPPORTED, "Bloom requires HDR scene rendering"};
        if (settings.environmentEnabled > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene environment lighting flag must be zero or one"};
        if (settings.referenceMedium > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene reference medium flag must be zero or one"};
        if (settings.atmosphereMultipleScattering > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene atmosphere multiple scattering flag must be zero or one"};
        if (settings.cloudMultipleScattering > 1)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene cloud multiple scattering flag must be zero or one"};
        for (uint32_t channel = 0; channel < 3; ++channel)
            if (!std::isfinite(settings.groundAlbedo[channel]) || settings.groundAlbedo[channel] < 0.f || settings.groundAlbedo[channel] > 1.f)
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene ground albedo must be finite and between zero and one"};
        const float maximum = settings.exposureMode == RenderExposureMode::EV100 ? 32.f : 16.f;
        if (settings.hdr > 1 || settings.exposureMode >= RenderExposureMode::END || !std::isfinite(settings.exposure) || settings.exposure < -16.f ||
            settings.exposure > maximum || (settings.exposureMode == RenderExposureMode::EV100 && !settings.hdr) ||
            !std::isfinite(settings.lensTransmittance) || settings.lensTransmittance < 0.01f || settings.lensTransmittance > 1.f ||
            settings.toneMap >= RenderToneMapMode::END || (settings.toneMap != RenderToneMapMode::REINHARD && !settings.hdr))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid scene exposure mode, range or HDR state"};
        return {};
    }
    float SceneExposureLog2(const SceneViewSettings &settings)
    {
        return settings.exposureMode == RenderExposureMode::EV100
                   ? std::log2(PHYSICAL_LUMINANCE_SCALE * settings.lensTransmittance / 0.78f) - settings.exposure
                   : settings.exposure;
    }
    std::vector<ShaderVariant> ScenePipelineRequests(const ShaderVariantSchema &schema)
    {
        const std::array           requested{std::array{0u, 0u}, std::array{1u, 0u}, std::array{0u, 1u}, std::array{1u, 1u}};
        std::vector<ShaderVariant> result;
        for (const auto &request : requested) {
            ShaderVariant values;
            for (size_t i = 0; i < 2; ++i) {
                const auto *entry = schema.FindEntry(Name(i == 0 ? "SHADOWS" : "IBL"));
                if (entry && request[i] != entry->defaultValue)
                    values.entries.push_back({entry->key, request[i], entry->type});
            }
            if (std::ranges::none_of(result, [&](const auto &existing) { return existing.entries == values.entries; }))
                result.push_back(std::move(values));
        }
        return result;
    }
    std::shared_ptr<IFrameGraphFeature>
    CreateSceneRenderFeature(Name name, ShaderResources shaders, const SceneEnvironmentQuality &quality)
    {
        return std::make_shared<SceneRenderFeature>(name, std::move(shaders), quality);
    }
    std::shared_ptr<IFrameGraphFeature>
    CreateSceneRenderFeature(Name name, std::shared_ptr<ShaderFileSystem> sources, FileSystemPtr products, const SceneEnvironmentQuality &quality)
    {
        ShaderResources resources;
        resources.mode     = products ? ShaderResourceMode::PRODUCTS : ShaderResourceMode::DEVELOPMENT;
        resources.sources  = std::move(sources);
        resources.products = std::move(products);
        return CreateSceneRenderFeature(name, std::move(resources), quality);
    }
    std::optional<RendererError>
    RegisterScenePass(FramePacket &packet, RenderFeatureId id, ShaderResources shaders, const SceneEnvironmentQuality &quality)
    {
        if (!id.IsValid())
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Scene pass registration requires a feature ID"};
        if (const auto error = ValidateSceneEnvironmentQuality(quality))
            return error;
        const Name name("aurora.scene");
        packet.featureCommands.push_back(RegisterRenderFeature{id, name, CreateSceneRenderFeature(name, std::move(shaders), quality)});
        return {};
    }
    std::optional<RendererError>
    RegisterScenePass(FramePacket &packet, RenderFeatureId id, std::shared_ptr<ShaderFileSystem> sources, FileSystemPtr products)
    {
        return RegisterScenePass(packet, id, std::move(sources), std::move(products), {});
    }
    std::optional<RendererError> RegisterScenePass(FramePacket                      &packet,
                                                   RenderFeatureId                   id,
                                                   std::shared_ptr<ShaderFileSystem> sources,
                                                   FileSystemPtr                     products,
                                                   const SceneEnvironmentQuality    &quality)
    {
        ShaderResources resources;
        resources.mode     = products ? ShaderResourceMode::PRODUCTS : ShaderResourceMode::DEVELOPMENT;
        resources.sources  = std::move(sources);
        resources.products = std::move(products);
        return RegisterScenePass(packet, id, std::move(resources), quality);
    }
    FrameExtensionPayload
    SceneViewInput(Name feature, ViewportId output, const SceneViewSettings &settings, const SceneEnvironmentInputs &environment)
    {
        FrameExtensionPayload payload;
        payload.feature                      = feature;
        payload.outputs                      = {output};
        payload.requireSceneGeometry         = settings.gi.enabled;
        payload.conservativeRasterVisibility = settings.tsaa.mode == SceneTsaaMode::TSAA;
        SceneInput input{.hdr                          = settings.hdr,
                         .exposure                     = settings.exposure,
                         .environmentIntensity         = settings.environmentIntensity,
                         .exposureMode                 = settings.exposureMode,
                         .referenceMedium              = settings.referenceMedium,
                         .lensTransmittance            = settings.lensTransmittance,
                         .toneMap                      = settings.toneMap,
                         .atmosphereMultipleScattering = settings.atmosphereMultipleScattering,
                         .cloudMultipleScattering      = settings.cloudMultipleScattering,
                         .groundAlbedo                 = settings.groundAlbedo,
                         .environmentEnabled           = settings.environmentEnabled,
                         .gi                           = settings.gi,
                         .bloomEnabled                 = settings.bloom.enabled ? 1u : 0u,
                         .bloomThreshold               = settings.bloom.threshold,
                         .bloomSoftKnee                = settings.bloom.softKnee,
                         .bloomIntensity               = settings.bloom.intensity,
                         .bloomScatter                 = settings.bloom.scatter,
                         .bloomClamp                   = settings.bloom.clamp,
                         .bloomAnamorphicRatio         = settings.bloom.anamorphicRatio,
                         .bloomAnamorphicTint          = settings.bloom.anamorphicTint,
                         .tsaaMode                     = static_cast<uint32_t>(settings.tsaa.mode),
                         .historyWeight                = settings.tsaa.historyWeight,
                         .varianceGamma                = settings.tsaa.varianceGamma,
                         .sharpen                      = settings.tsaa.sharpen,
                         .tsaaDebug                    = static_cast<uint32_t>(settings.tsaa.debug),
                         .statistics                   = settings.tsaa.statistics ? 1u : 0u};
        for (size_t i = 0; i < environment.size(); ++i) {
            if (environment[i]) {
                payload.resources.push_back(*environment[i]);
                input.images[i] = static_cast<uint32_t>(payload.resources.size());
            }
        }
        payload.bytes.resize(sizeof(input));
        std::memcpy(payload.bytes.data(), &input, sizeof(input));
        return payload;
    }
} // namespace sky::aurora
