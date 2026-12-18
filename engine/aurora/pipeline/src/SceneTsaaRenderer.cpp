//
// Created on 2026/12/06.
//

#include "SceneTsaaRenderer.h"
#include "GlobalBlock.h"
#include "InstanceBatch.h"
#include "MotionBatch.h"
#include "MotionPass.h"
#include "PreviousSkin.h"
#include "SceneBatch.h"
#include "SceneMaterialBindings.h"
#include "SkinningBatch.h"
#include <algorithm>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <cmath>
#include <set>
#include <tuple>

namespace sky::aurora {
    namespace {
        bool SameMatrix(const Matrix4 &a, const Matrix4 &b)
        {
            return std::equal(std::begin(a.v), std::end(a.v), std::begin(b.v));
        }
        std::optional<FrameError> Failure(std::initializer_list<FrameOperationResult> values)
        {
            for (const auto &value : values)
                if (const auto *error = std::get_if<FrameError>(&value))
                    return *error;
            return {};
        }
        Image::Descriptor ImageDesc(Extent2D extent, PixelFormat format)
        {
            Image::Descriptor desc;
            desc.format = format;
            desc.extent = {extent.width, extent.height, 1};
            desc.usage  = ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
            return desc;
        }
    } // namespace
    FrameOperationResult SceneTsaaRenderer::Prepare(FrameFeaturePrepareContext &context, const ShaderResources &shaders)
    {
        const auto next     = context.GetRendererInfo();
        const auto identity = context.GetInputs().lease.context;
        if (activeContext && (*activeContext != identity || info.deviceEpoch != next.deviceEpoch || info.backend != next.backend))
            Reset();
        activeContext                                         = identity;
        info                                                  = next;
        const std::pair<ShaderPtr *, const char *> programs[] = {
            {&resolve, "FSResolve"}, {&sharpen, "FSSharpen"}, {&debug, "FSDebug"}, {&statistics, "FSStatistics"}};
        for (const auto &[destination, entry] : programs) {
            if (*destination)
                continue;
            const ShaderTechnique technique{{"aurora/pipeline/Tsaa.slang", "VSMain"}, {"aurora/pipeline/Tsaa.slang", entry}};
            auto                  compiled = CompileShaderTechnique(shaders, info.backend, technique);
            if (const auto *error = std::get_if<RendererError>(&compiled))
                return FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
            auto created = context.CreateShader(std::get<RenderTechniqueData>(compiled));
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            *destination = std::get<ShaderPtr>(created);
        }
        return FrameOperationComplete{};
    }

    std::variant<FrameError, std::shared_ptr<SceneTsaaRenderer::Storage>>
    SceneTsaaRenderer::Allocate(FrameGraphBuildContext &context, ViewKey owner, Extent2D extent, PixelFormat format)
    {
        const uint64_t pixels = uint64_t(extent.width) * extent.height;
        const uint64_t stride = format == PixelFormat::RGBA32_SFLOAT ? 20 : 12;
        if (!pixels || pixels > MAX_HISTORY_BYTES / stride)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "TSAA view exceeds its history budget"};
        for (const auto &slot : pool)
            if (slot.use_count() == 1 && !slot->Borrowed() && slot->extent.width == extent.width && slot->extent.height == extent.height &&
                slot->format == format && slot->context == context.GetInputs().lease.context && slot->owner == owner)
                return slot;
        ReclaimUnusedStorage();
        const uint64_t bytes    = pixels * stride;
        const auto     owned    = std::ranges::count_if(pool, [owner](const auto &slot) { return slot->owner == owner; });
        const uint64_t capacity = uint64_t(info.inflightFrames) + 1;
        if (poolBytes > MAX_HISTORY_BYTES - bytes || uint64_t(owned) >= capacity || pool.size() >= MAX_VIEWS * capacity)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "TSAA history is still borrowed or its aggregate budget is exhausted"};
        auto color = context.CreatePersistentImage(ImageDesc(extent, format));
        if (const auto *error = std::get_if<FrameError>(&color))
            return *error;
        historyBytesHighWater = std::max(historyBytesHighWater, poolBytes + pixels * (stride - 4));
        auto depth            = context.CreatePersistentImage(ImageDesc(extent, PixelFormat::R32_SFLOAT));
        if (const auto *error = std::get_if<FrameError>(&depth))
            return *error;
        auto slot     = std::make_shared<Storage>();
        slot->color   = std::move(std::get<FramePersistentImage>(color));
        slot->depth   = std::move(std::get<FramePersistentImage>(depth));
        slot->owner   = owner;
        slot->context = context.GetInputs().lease.context;
        slot->extent  = extent;
        slot->format  = format;
        slot->bytes   = bytes;
        pool.push_back(slot);
        poolBytes += bytes;
        historyBytesHighWater = std::max(historyBytesHighWater, poolBytes);
        historySlotsHighWater = std::max(historySlotsHighWater, uint64_t(pool.size()));
        return slot;
    }

    void SceneTsaaRenderer::ReclaimUnusedStorage()
    {
        for (auto it = pool.begin(); it != pool.end();) {
            if (it->use_count() == 1 && !(*it)->Borrowed()) {
                poolBytes -= (*it)->bytes;
                it = pool.erase(it);
            } else
                ++it;
        }
    }

    void SceneTsaaRenderer::ReclaimDeadStorage()
    {
        for (auto it = pool.begin(); it != pool.end();) {
            const auto &slot = *it;
            if (slot.use_count() == 1 && !slot->Borrowed()) {
                const auto found = accepted.find(slot->owner);
                const bool hasPending = std::ranges::any_of(
                    pending, [&](const auto &entry) { return entry.first.second == slot->owner && entry.second != nullptr; });
                const bool matchesAccepted =
                    found != accepted.end() && found->second->storage->extent.width == slot->extent.width &&
                    found->second->storage->extent.height == slot->extent.height && found->second->storage->format == slot->format;
                const bool staleContext = activeContext && slot->context != *activeContext;
                if (staleContext || (!hasPending && !matchesAccepted)) {
                    poolBytes -= slot->bytes;
                    it = pool.erase(it);
                    continue;
                }
            }
            ++it;
        }
    }

    std::variant<FrameError, SceneTsaaRenderer::Session> SceneTsaaRenderer::Begin(FrameGraphBuildContext  &context,
                                                                                  const PreparedViewData  &view,
                                                                                  const FrameRenderTarget &target,
                                                                                  const SceneTsaaSettings &settings,
                                                                                  PixelFormat              format,
                                                                                  RenderExposureMode       units)
    {
        if (!resolve || !debug || !sharpen || !statistics)
            return FrameError{FrameErrorCode::INVALID_STATE, "TSAA programs have not been prepared"};
        ReclaimDeadStorage();
        if (auto error = ValidateSceneTsaa(settings))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
        if (target.exportRequested || !target.output.extent.width || !target.output.extent.height)
            return FrameError{FrameErrorCode::UNSUPPORTED, "TSAA requires an exclusive nonempty scene output"};
        std::set<ViewKey> views;
        uint64_t          snapshotBytes = 0;
        for (const auto &[id, version] : accepted) {
            views.insert(id);
            snapshotBytes += version->snapshotBytes;
        }
        for (const auto &[id, version] : pending) {
            views.insert(id.second);
            if (version)
                snapshotBytes += version->snapshotBytes;
        }
        views.insert({view.id.index, view.id.generation});
        if (view.draws.size() > MAX_OBJECTS || views.size() > MAX_VIEWS)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "TSAA view or object history capacity exceeded"};
        const uint64_t sequence = context.GetInputs().prepared->packetSequence;
        const ViewKey  key{view.id.index, view.id.generation};
        if (pending.contains({sequence, key}))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Duplicate TSAA view in one packet"};
        Session session;
        auto    flip = RenderIdentityMatrix();
        flip.v[5]    = -1;
        auto mapping = target.logicalToClip * flip;
        // Normalize native clip Y to the texture's top-left UV convention.
        if (info.backend == API::VULKAN)
            mapping = flip * mapping;
        // Codes are displayed as RGB bits by the reset diagnostic; zero means compatible.
        uint32_t reset = 1;
        if (auto found = accepted.find(key); found != accepted.end()) {
            const auto &previous  = *found->second;
            const bool  reenabled = std::ranges::any_of(pending, [&](const auto &entry) {
                return entry.first.second == key && entry.first.first > previous.sequence && entry.first.first < sequence && !entry.second;
            });
            if (reenabled)
                reset = 1;
            else if (previous.view.temporalReset != view.view.temporalReset)
                reset = 2;
            else if (previous.view.scene != view.view.scene || previous.view.output != view.view.output ||
                     previous.surfaceRevision != target.output.surfaceRevision)
                reset = 3;
            else if (previous.storage->extent.width != target.output.extent.width || previous.storage->extent.height != target.output.extent.height)
                reset = 4;
            else if (previous.view.depthMode != view.view.depthMode || !SameMatrix(previous.view.projection, view.view.projection))
                reset = 5;
            else if (!SameMatrix(previous.mapping, mapping))
                reset = 6;
            else if (previous.storage->format != format || previous.units != units)
                reset = 7;
            else {
                reset            = 0;
                session.previous = found->second;
            }
        }
        auto version                 = std::make_shared<Version>();
        version->phase               = session.previous ? (session.previous->phase + 1) % 8 : 0;
        version->view                = view.view;
        version->id                  = view.id;
        version->mapping             = mapping;
        version->viewProjection      = mapping * view.view.projection * view.view.view;
        version->units               = units;
        version->sequence            = sequence;
        version->surfaceRevision     = target.output.surfaceRevision;
        version->settings            = settings;
        const auto jitter            = SceneTsaaJitter(version->phase);
        auto       offset            = RenderIdentityMatrix();
        offset.v[12]                 = 2.f * jitter.x / float(target.output.extent.width);
        offset.v[13]                 = -2.f * jitter.y / float(target.output.extent.height);
        session.projection           = mapping.Inverse() * offset * mapping * view.view.projection;
        session.rasterViewProjection = target.logicalToClip * flip * session.projection * view.view.view;
        const auto jittered          = offset * version->viewProjection;
        if (!std::isfinite(jittered.Determinant()) || std::abs(jittered.Determinant()) < 1e-12f)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "TSAA requires an invertible finite camera"};
        session.params.inverseViewProjection  = jittered.Inverse();
        session.params.view                   = view.view.view;
        session.params.previousViewProjection = session.previous ? session.previous->viewProjection : version->viewProjection;
        session.params.previousView           = session.previous ? session.previous->view.view : view.view.view;
        session.params.extentJitter           = {float(target.output.extent.width), float(target.output.extent.height), jitter.x, jitter.y};
        session.params.filter                 = {settings.historyWeight, settings.varianceGamma, .01f, .01f};
        session.params.temporal               = {view.view.depthMode == RenderDepthMode::REVERSE ? 1.f : 0.f, float(reset), float(version->phase), 0};
        session.params.options                = {session.previous ? 1.f : 0.f, 0.f, float(settings.debug), settings.sharpen};
        session.params.exposure               = {1, 1, 0, 0};
        bool stableOrthographic               = view.view.projection.v[3] == 0 && view.view.projection.v[7] == 0 && view.view.projection.v[11] == 0;
        if (session.previous)
            for (const size_t index : {0u, 1u, 2u, 4u, 5u, 6u, 8u, 9u, 10u})
                stableOrthographic &= session.previous->view.view.v[index] == view.view.view.v[index];
        session.params.temporal.w     = stableOrthographic ? 1.f : 0.f;
        const auto inverseView        = view.view.view.Inverse();
        const bool validInverse       = std::ranges::all_of(inverseView.v, [](float value) { return std::isfinite(value); });
        session.params.cameraPosition = validInverse ? Vector4{inverseView.v[12], inverseView.v[13], inverseView.v[14], 1}
                                                     : Vector4{view.view.cameraPosition.x, view.view.cameraPosition.y, view.view.cameraPosition.z, 1};
        for (const auto &packet : view.draws) {
            Object   object{packet};
            uint64_t objectBytes = sizeof(Object) + sizeof(ObjectKey) + 4 * sizeof(void *);
            if (packet.skinning != UINT32_MAX) {
                if (!view.skinning || packet.skinning >= view.skinning->size())
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "TSAA pose snapshot is missing"};
                object.skin = view.skinning->at(packet.skinning);
                if (!object.skin || object.skin->matrices.size() > 512)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "TSAA pose exceeds its validated palette capacity"};
                objectBytes += sizeof(RenderSkinningData) + object.skin->matrices.size() * sizeof(Matrix4);
            }
            if (packet.instances != UINT32_MAX) {
                if (!view.instances || packet.instances >= view.instances->size())
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "TSAA instance snapshot is missing"};
                object.instances = view.instances->at(packet.instances);
                if (!object.instances || object.instances->transforms.empty())
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "TSAA instance snapshot is empty"};
            }
            if (objectBytes > MAX_SNAPSHOT_BYTES || snapshotBytes > MAX_SNAPSHOT_BYTES - objectBytes)
                return FrameError{FrameErrorCode::OUT_OF_MEMORY, "TSAA aggregate object and pose snapshot budget exhausted"};
            if (!version->objects.emplace(ObjectKey{packet.entity.entity.index, packet.entity.entity.generation}, std::move(object)).second)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Duplicate TSAA object identity"};
            snapshotBytes += objectBytes;
            version->snapshotBytes += objectBytes;
            snapshotBytesHighWater = std::max(snapshotBytesHighWater, snapshotBytes);
        }
        auto allocation = Allocate(context, key, target.output.extent, format);
        if (const auto *error = std::get_if<FrameError>(&allocation))
            return *error;
        version->storage = std::get<std::shared_ptr<Storage>>(allocation);
        session.current  = version;
        pending.emplace(std::pair{sequence, key}, std::move(version));
        return session;
    }

    FrameOperationResult SceneTsaaRenderer::Motion(FrameGraphBuildContext             &context,
                                                   const PreparedViewData             &view,
                                                   Session                            &session,
                                                   GraphImageHandle                    depth,
                                                   std::span<const ResolvedRasterDraw> opaque,
                                                   SkinningUploadCache                *skinningCache,
                                                   SceneMaterialReflectionCache       *materialSchemaCache,
                                                   InstanceUploadCache                *instanceCache)
    {
        SkinningUploadCache          localSkinningCache;
        SkinningUploadCache         &skinningUploads = skinningCache ? *skinningCache : localSkinningCache;
        InstanceUploadCache          localInstanceCache;
        InstanceUploadCache         &instanceUploads = instanceCache ? *instanceCache : localInstanceCache;
        SceneMaterialReflectionCache localSchemaCache;
        SceneMaterialReflectionCache &schemaCache = materialSchemaCache ? *materialSchemaCache : localSchemaCache;
        const auto                   uploadSkin   = [&](const RenderSkinningData *data) -> std::variant<FrameError, RasterBufferRange> {
            if (const auto found = skinningUploads.find(data); found != skinningUploads.end())
                return found->second;
            auto uploaded = context.Upload(std::as_bytes(std::span{data->matrices}), BufferUsageFlagBit::STORAGE);
            if (const auto *error = std::get_if<FrameError>(&uploaded))
                return *error;
            const auto range = std::get<RasterBufferRange>(uploaded);
            skinningUploads.emplace(data, range);
            return range;
        };
        const auto uploadInstances = [&](const RenderInstanceData *data) -> std::variant<FrameError, RasterBufferRange> {
            if (const auto found = instanceUploads.find(data); found != instanceUploads.end())
                return found->second;
            auto uploaded = context.Upload(std::as_bytes(std::span{data->transforms}), BufferUsageFlagBit::STORAGE);
            if (const auto *error = std::get_if<FrameError>(&uploaded))
                return *error;
            const auto range = std::get<RasterBufferRange>(uploaded);
            instanceUploads.emplace(data, range);
            return range;
        };
        auto image = context.CreateImage(ImageDesc(session.current->storage->extent, PixelFormat::RGBA32_SFLOAT));
        if (const auto *error = std::get_if<FrameError>(&image))
            return *error;
        session.motion = std::get<GraphImageHandle>(image);
        auto resolved  = context.ResolveDraws(Name("motion"), {{0, 0}, session.current->storage->extent});
        if (const auto *error = std::get_if<FrameError>(&resolved))
            return *error;
        auto      &draws    = std::get<std::vector<ResolvedRasterDraw>>(resolved);
        const auto identity = [](RenderEntityRef entity) {
            return std::tuple{entity.scene.index, entity.scene.generation, entity.entity.index, entity.entity.generation};
        };
        std::map<decltype(identity(RenderEntityRef{})), ResolvedRasterDraw *> motionDraws;
        for (auto &draw : draws)
            if (!motionDraws.emplace(identity(draw.entity), &draw).second)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Duplicate TSAA motion draw identity"};
        FrameRasterPass pass;
        pass.color        = session.motion;
        pass.clear        = {0.f, 0.f, 0.f, 0.f};
        pass.profileLabel = "scene.tsaa.motion";
        pass.depth        = RasterDepthAttachment{.image = depth, .load = LoadOp::LOAD, .readOnly = true};

        PassResourceBindings        params(shared::GetMotionPassReflection()), global(shared::GetGlobalBlockReflection());
        const shared::MotionParams  values{session.rasterViewProjection, session.current->viewProjection, session.params.previousViewProjection,
                                           session.params.previousView};
        const auto                 &frame = *context.GetInputs().prepared;
        if (auto error = Failure({params.UniformData(shared::MotionPassBindings::gMotionPass, values),
                                  global.UniformData(shared::GlobalBlockBindings::gGlobal,
                                                     shared::GlobalParams{{float(frame.timeSeconds), frame.deltaSeconds, 0, 0}})}))
            return *error;
        const bool motionUsesPointSampler = std::ranges::any_of(draws, [](const ResolvedRasterDraw &d) {
            const auto &resources = d.draw.shader->GetReflection().resources;
            return std::ranges::any_of(resources, [](const auto &res) {
                return res.set == shared::GlobalBlockBindings::gPointClampSampler.set &&
                       res.binding == shared::GlobalBlockBindings::gPointClampSampler.binding;
            });
        });
        if (motionUsesPointSampler) {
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
            if (const auto bound = global.Sampler(shared::GlobalBlockBindings::gPointClampSampler, pointClampSampler);
                std::holds_alternative<FrameError>(bound))
                return bound;
        }
        struct HoistedPassSets {
            const Shader        *shader = nullptr;
            FrameBindingGroupUse set0, set1;
        };
        std::vector<HoistedPassSets> hoistedSets;
        constexpr uint32_t           kInvariantSetMask = (1u << 0) | (1u << 1);
        constexpr uint32_t           kPerDrawSetMask   = (1u << 2) | (1u << 3);
        const PassResourceBindings  *invariantGroups[]{&params, &global};
        pass.draws.reserve(opaque.size());

        for (const auto &source : opaque) {
            const auto found = motionDraws.find(identity(source.entity));
            if (found == motionDraws.end() || !source.draw.depth.test || !source.draw.depth.write || source.draw.blend.blendEn) {
                session.unknownMotion = true;
                continue;
            }
            auto &motion = *found->second;
            auto &draw   = motion.draw;
            // Motion metadata must replace every channel, regardless of the material technique's blend state.
            draw.blend = {};
            draw.depth = {.test = true, .write = false, .compare = CompareOp::EQUAL};
            const ObjectKey key{source.entity.entity.index, source.entity.entity.generation};
            const auto      now = session.current->objects.find(key);
            if (now == session.current->objects.end())
                return FrameError{FrameErrorCode::INVALID_STATE, "TSAA draw has no current snapshot"};
            const Object *old = nullptr;
            if (session.previous) {
                const auto previous = session.previous->objects.find(key);
                if (previous != session.previous->objects.end())
                    old = &previous->second;
            }
            const auto &object = now->second;
            bool        valid  = old && old->draw.mesh.resource == object.draw.mesh.resource &&
                         old->draw.material.resource == object.draw.material.resource && old->draw.lod == object.draw.lod &&
                         old->draw.subMesh == object.draw.subMesh && old->draw.temporalReset == object.draw.temporalReset &&
                         bool(old->skin) == bool(object.skin) && bool(old->instances) == bool(object.instances);
            if (valid && object.skin)
                valid = old->skin->binding == object.skin->binding && old->skin->worldEpoch == object.skin->worldEpoch &&
                        old->skin->instanceGeneration == object.skin->instanceGeneration &&
                        old->skin->matrices.size() == object.skin->matrices.size();
            if (valid && object.instances)
                valid = old->instances->revision == object.instances->revision &&
                        old->instances->transforms.size() == object.instances->transforms.size();
            auto hoistedIt = std::ranges::find(hoistedSets, draw.shader.Get(), &HoistedPassSets::shader);
            if (hoistedIt == hoistedSets.end()) {
                FrameBindingGroups groups{};
                if (auto error = Failure({PassResourceBindings::ApplySets(context, draw.shader, kInvariantSetMask, invariantGroups, groups)}))
                    return *error;
                hoistedSets.push_back({draw.shader.Get(), std::move(groups[0]), std::move(groups[1])});
                hoistedIt = hoistedSets.end() - 1;
            }
            auto schema = SceneMaterialSchemaRef(*draw.shader, motion.material, schemaCache);
            if (const auto *error = std::get_if<FrameError>(&schema))
                return *error;
            PassResourceBindings batch(shared::GetSceneBatchReflection()), previous(shared::GetMotionBatchReflection()),
                skin(shared::GetSkinningBatchReflection()), oldSkin(shared::GetPreviousSkinReflection()),
                inst(shared::GetInstanceBatchReflection()), material(*std::get<const ShaderReflection *>(schema));
            if (auto error = Failure({batch.UniformData(shared::SceneBatchBindings::gSceneBatch, shared::SceneBatchParams{source.world}),
                                      previous.UniformData(shared::MotionBatchBindings::gMotionBatch,
                                                           shared::MotionBatchParams{valid ? old->draw.world : source.world, {valid ? 1.f : 0.f, 0, 0, 0}})}))
                return *error;
            if (auto error = Failure({BindSceneMaterial(context, motion.material, material)}))
                return *error;
            if (object.skin) {
                auto current = uploadSkin(object.skin.get());
                if (const auto *error = std::get_if<FrameError>(&current))
                    return *error;
                auto previousPalette = uploadSkin(valid ? old->skin.get() : object.skin.get());
                if (const auto *error = std::get_if<FrameError>(&previousPalette))
                    return *error;
                if (auto error =
                        Failure({skin.Storage(shared::SkinningBatchBindings::gSkinningPalette, std::get<RasterBufferRange>(current)),
                                 oldSkin.Storage(shared::PreviousSkinBindings::gPreviousPalette, std::get<RasterBufferRange>(previousPalette))}))
                    return *error;
            }
            if (object.instances) {
                auto current = uploadInstances(object.instances.get());
                if (const auto *error = std::get_if<FrameError>(&current))
                    return *error;
                if (auto error = Failure({inst.Storage(shared::InstanceBatchBindings::gInstanceTransforms, std::get<RasterBufferRange>(current))}))
                    return *error;
            }
            draw.groups[0] = hoistedIt->set0;
            draw.groups[1] = hoistedIt->set1;
            const PassResourceBindings *perDrawGroups[]{&batch, &previous, &skin, &oldSkin, &inst, &material};
            if (auto error = Failure({PassResourceBindings::ApplySets(context, draw.shader, kPerDrawSetMask, perDrawGroups, draw.groups)}))
                return *error;
            pass.draws.push_back(std::move(draw));
        }
        return context.Raster(std::move(pass));
    }

    std::variant<FrameError, GraphImageHandle> SceneTsaaRenderer::Resolve(FrameGraphBuildContext &context,
                                                                          Session                &session,
                                                                          GraphImageHandle        color,
                                                                          GraphImageHandle        depth,
                                                                          GraphImageHandle        reactive,
                                                                          bool                    unknownResponse,
                                                                          bool                    detachDisplayOutput)
    {
        const auto import = [&](const FramePersistentImage &image, bool requireInitialized) -> std::variant<FrameError, GraphImageHandle> {
            auto result = context.ImportPersistentImage(image);
            if (const auto *error = std::get_if<FrameError>(&result))
                return *error;
            const auto &value = std::get<FrameImportedImage>(result);
            if (requireInitialized && !value.initialized)
                return FrameError{FrameErrorCode::INVALID_STATE, "Accepted TSAA history has undefined contents"};
            return value.image;
        };
        auto output = import(session.current->storage->color, false);
        if (const auto *error = std::get_if<FrameError>(&output))
            return *error;
        auto depthOutput = import(session.current->storage->depth, false);
        if (const auto *error = std::get_if<FrameError>(&depthOutput))
            return *error;
        GraphImageHandle history = color, historyDepth = depth;
        if (session.previous) {
            auto h = import(session.previous->storage->color, true);
            if (const auto *error = std::get_if<FrameError>(&h))
                return *error;
            history = std::get<GraphImageHandle>(h);
            auto z  = import(session.previous->storage->depth, true);
            if (const auto *error = std::get_if<FrameError>(&z))
                return *error;
            historyDepth = std::get<GraphImageHandle>(z);
        }
        session.params.options.y = unknownResponse || session.unknownMotion ? 1.f : 0.f;
        const auto fullscreenMrt = [&](ShaderPtr shader, std::initializer_list<RasterColorAttachment> targets, GraphImageHandle current,
                                       const char *label) -> FrameOperationResult {
            using B = shared::TsaaPassBindings;
            PassResourceBindings bindings(shared::GetTsaaPassReflection());
            if (auto error = Failure({bindings.UniformData(B::gTsaa, session.params), bindings.Image(B::gCurrent, current),
                                      bindings.Image(B::gDepth, depth), bindings.Image(B::gMotion, session.motion), bindings.Image(B::gHistory, history),
                                      bindings.Image(B::gHistoryDepth, historyDepth), bindings.Image(B::gReactive, reactive)}))
                return *error;
            RasterDraw draw;
            draw.shader              = std::move(shader);
            draw.command.vertexCount = 3;
            draw.scissor.extent      = {uint32_t(session.params.extentJitter.x), uint32_t(session.params.extentJitter.y)};
            const PassResourceBindings *groups[]{&bindings};
            if (auto error = Failure({PassResourceBindings::Apply(context, draw, groups)}))
                return *error;
            FrameRasterPass pass;
            if (targets.size() == 1) {
                const auto &single = *targets.begin();
                pass.color         = single.image;
                pass.load          = single.load;
                pass.store         = single.store;
                pass.clear         = single.clear;
            } else {
                pass.colors.assign(targets.begin(), targets.end());
            }
            pass.profileLabel = label;
            pass.draws.push_back(std::move(draw));
            return context.Fullscreen(std::move(pass));
        };
        const auto fullscreen = [&](ShaderPtr shader, GraphImageHandle target, GraphImageHandle current, const char *label) {
            return fullscreenMrt(std::move(shader), {RasterColorAttachment{.image = target}}, current, label);
        };
        auto result = fullscreenMrt(resolve,
                                    {RasterColorAttachment{.image = std::get<GraphImageHandle>(output)},
                                     RasterColorAttachment{.image = std::get<GraphImageHandle>(depthOutput), .clear = {-1.f, 0.f, 0.f, 0.f}}},
                                    color, "scene.tsaa.resolve");
        if (const auto *error = std::get_if<FrameError>(&result))
            return *error;
        if (auto error = Failure({context.Export(std::get<GraphImageHandle>(output)), context.Export(std::get<GraphImageHandle>(depthOutput))}))
            return *error;
        if (session.current->settings.statistics) {
            auto descriptor = ImageDesc(session.current->storage->extent, PixelFormat::RGBA8_UNORM);
            descriptor.usage |= ImageUsageFlagBit::TRANSFER_SRC;
            const auto image = context.CreateImage(descriptor);
            if (const auto *error = std::get_if<FrameError>(&image))
                return *error;
            const auto handle = std::get<GraphImageHandle>(image);
            result            = fullscreen(statistics, handle, color, "scene.tsaa.statistics");
            if (const auto *error = std::get_if<FrameError>(&result))
                return *error;
            uint64_t snapshotBytes = 0;
            for (const auto &[id, version] : accepted)
                snapshotBytes += version->snapshotBytes;
            for (const auto &[id, version] : pending)
                if (version)
                    snapshotBytes += version->snapshotBytes;
            FrameImageStatisticsRequest request;
            request.image   = handle;
            request.feature = Name("scene.tsaa");
            request.view    = session.current->id;
            request.extent  = session.current->storage->extent;
            request.values  = {{Name("historyBytes"), poolBytes},
                               {Name("historySlots"), pool.size()},
                               {Name("snapshotBytes"), snapshotBytes},
                               {Name("phase"), session.current->phase},
                               {Name("resetReason"), static_cast<uint64_t>(session.params.temporal.y)},
                               {Name("historyBudgetBytes"), MAX_HISTORY_BYTES},
                               {Name("snapshotBudgetBytes"), MAX_SNAPSHOT_BYTES},
                               {Name("historyBytesHighWater"), historyBytesHighWater},
                               {Name("historySlotsHighWater"), historySlotsHighWater},
                               {Name("snapshotBytesHighWater"), snapshotBytesHighWater}};
            result          = context.CollectImageStatistics(std::move(request));
            if (const auto *error = std::get_if<FrameError>(&result))
                return *error;
        }
        GraphImageHandle displayed = std::get<GraphImageHandle>(output);
        // Detach from the exported history buffer when downstream passes (e.g., post-TSAA transparent) write into color.
        if (session.current->settings.debug != SceneTsaaDebug::COMPOSITE || session.current->settings.sharpen > 0 || detachDisplayOutput) {
            auto image = context.CreateImage(ImageDesc(session.current->storage->extent, session.current->storage->format));
            if (const auto *error = std::get_if<FrameError>(&image))
                return *error;
            const bool diagnostic = session.current->settings.debug != SceneTsaaDebug::COMPOSITE;
            result = fullscreen(diagnostic ? debug : sharpen, std::get<GraphImageHandle>(image), diagnostic ? color : displayed,
                                diagnostic ? "scene.tsaa.debug" : "scene.tsaa.sharpen");
            if (const auto *error = std::get_if<FrameError>(&result))
                return *error;
            displayed = std::get<GraphImageHandle>(image);
        }
        return displayed;
    }
    void SceneTsaaRenderer::Disable(uint64_t sequence, ViewId id)
    {
        const ViewKey key{id.index, id.generation};
        if (accepted.contains(key) || std::ranges::any_of(pending, [key](const auto &value) { return value.first.second == key; }))
            pending.try_emplace({sequence, key}, nullptr);
        ReclaimDeadStorage();
    }
    void SceneTsaaRenderer::OnFrameSubmitted(uint64_t sequence)
    {
        for (auto it = pending.begin(); it != pending.end();) {
            if (it->first.first != sequence) {
                ++it;
                continue;
            }
            const auto key = it->first.second;
            if (!published.contains(key) || sequence > published.at(key)) {
                published[key] = sequence;
                if (it->second)
                    accepted[key] = it->second;
                else
                    accepted.erase(key);
            }
            it = pending.erase(it);
        }
        ReclaimDeadStorage();
    }
    void SceneTsaaRenderer::OnFrameDiscarded(uint64_t sequence)
    {
        std::erase_if(pending, [sequence](const auto &value) { return value.first.first == sequence; });
        ReclaimDeadStorage();
    }
    void SceneTsaaRenderer::OnViewDestroyed(ViewId id)
    {
        const ViewKey key{id.index, id.generation};
        accepted.erase(key);
        published.erase(key);
        std::erase_if(pending, [key](const auto &value) { return value.first.second == key; });
        ReclaimDeadStorage();
    }
    void SceneTsaaRenderer::Reset()
    {
        accepted.clear();
        pending.clear();
        published.clear();
        // Disabled histories can still be borrowed by submitted graphs; keep their budget until retirement.
        ReclaimUnusedStorage();
        resolve           = {};
        sharpen           = {};
        debug             = {};
        statistics        = {};
        pointClampSampler = {};
        info              = {};
        activeContext.reset();
    }
    void SceneTsaaRenderer::OnSceneDestroyed(SceneId scene)
    {
        // A surviving View may already have a candidate or accepted version for its replacement Scene.
        std::erase_if(accepted, [scene](const auto &entry) { return entry.second->view.scene == scene; });
        std::erase_if(pending, [scene](const auto &entry) { return entry.second && entry.second->view.scene == scene; });
        ReclaimDeadStorage();
    }
} // namespace sky::aurora
