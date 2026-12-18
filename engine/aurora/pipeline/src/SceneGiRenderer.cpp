//
// Created on 2026/11/28.
//

#include "SceneGiRenderer.h"

#include <algorithm>
#include <aurora/pipeline/SceneMaterialContract.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/ISceneGeometryResolver.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <aurora/rhi/Device.h>
#include <aurora/shader/ShaderTechnique.h>
#include <chrono>
#include <cmath>
#include <core/logger/Logger.h>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace sky::aurora {
    namespace {
        using Slots                = shared::SceneGiPassBindings;
        constexpr size_t MAX_VIEWS = 8;

        FrameOperationResult BindVctRadiance(PassResourceBindings &bindings, const SceneVctRenderer::RadianceImages &images)
        {
            constexpr std::array slots{Slots::gVct0, Slots::gVct1, Slots::gVct2, Slots::gVct3, Slots::gVct4, Slots::gVct5, Slots::gVct6};
            for (size_t i = 0; i < images.size(); ++i) {
                if (const auto result = bindings.Image(slots[i], images[i]); std::holds_alternative<FrameError>(result))
                    return result;
            }
            return FrameOperationComplete{};
        }

        FrameOperationResult FillLights(const PreparedViewData &view, shared::SceneGiParams &params)
        {
            // Select up to 8 most influential lights (directional first, then highest intensity) so >8 city lights never fail GI.
            std::vector<size_t> order(view.sceneLights.size());
            for (size_t i = 0; i < order.size(); ++i)
                order[i] = i;
            if (order.size() > std::size(params.positions)) {
                std::partial_sort(order.begin(), order.begin() + std::size(params.positions), order.end(), [&](size_t a, size_t b) {
                    const auto &la = view.sceneLights[a].light;
                    const auto &lb = view.sceneLights[b].light;
                    const bool  da = la.kind == RenderLightKind::DIRECTIONAL;
                    const bool  db = lb.kind == RenderLightKind::DIRECTIONAL;
                    if (da != db)
                        return da;
                    return la.intensity > lb.intensity;
                });
                order.resize(std::size(params.positions));
            }
            params.lightCount.x = float(order.size());
            for (size_t i = 0; i < order.size(); ++i) {
                const auto      &source = view.sceneLights[order[i]];
                const auto      &light  = source.light;
                if (!IsValidRenderLight(light))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "GI light is invalid"};
                auto direction = light.direction;
                if (light.kind != RenderLightKind::POINT) {
                    const float length = direction.Length();
                    if (!std::isfinite(length) || length < 1e-6f)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "GI directional and spot lights require a direction"};
                    direction /= length;
                }
                const bool   physical  = light.unit == RenderLightUnit::PHOTOMETRIC;
                const double luminance = double(light.color.x) * .2126 + double(light.color.y) * .7152 + double(light.color.z) * .0722;
                const double scale     = physical && luminance > 0 ? 1 / luminance : 1;
                params.positions[i]    = {source.position.x, source.position.y, source.position.z, light.range};
                params.directions[i]   = {direction.x, direction.y, direction.z, float(light.kind)};
                params.colors[i]       = {float(light.color.x * scale), float(light.color.y * scale), float(light.color.z * scale), light.intensity};
                params.cones[i]        = {std::cos(light.innerConeAngle), std::cos(light.outerConeAngle), physical ? 1.f : 0.f,
                                   physical ? 1.f / PHYSICAL_LUMINANCE_SCALE : 1.f};
            }
            return FrameOperationComplete{};
        }
    } // namespace

    bool SceneGiRenderer::Programs::IsReady(SceneGiMethod method) const
    {
        const bool probesReady = bool(integrate);
        const bool vctReady    = vct.voxelize && vct.relight && vct.filter;
        switch (method) {
        case SceneGiMethod::PROBES: return probesReady && trace;
        case SceneGiMethod::VCT: return vctReady;
        case SceneGiMethod::VCT_PROBES: return probesReady && vctReady && cacheVisibility && cacheTrace;
        default: return false;
        }
    }

    bool SceneGiRenderer::History::RequiresReset(SceneId newScene, const SceneGiSettings &newSettings) const
    {
        return scene != newScene || settings.origin != newSettings.origin || settings.spacing != newSettings.spacing ||
               settings.countX != newSettings.countX || settings.countY != newSettings.countY || settings.countZ != newSettings.countZ ||
               settings.maxDistance != newSettings.maxDistance || settings.method != newSettings.method ||
               (newSettings.method == SceneGiMethod::VCT_PROBES &&
                (settings.vctResolution != newSettings.vctResolution || settings.raysPerProbe != newSettings.raysPerProbe ||
                 settings.normalBias != newSettings.normalBias));
    }

    FrameOperationResult SceneGiRenderer::Prepare(FrameFeaturePrepareContext &context,
                                                  const ShaderResources      &shaders,
                                                  std::span<const ViewportId> outputs,
                                                  const Requirements         &requirements)
    {
        if (outputs.empty())
            return FrameOperationComplete{};
        const auto backend = context.GetRendererInfo().backend;
        if (backend != API::VULKAN && backend != API::DX12)
            return FrameError{FrameErrorCode::UNSUPPORTED, "Dynamic GI currently supports PC Vulkan and DX12"};
        if (const auto result = PreparePrograms(context, shaders, requirements); std::holds_alternative<FrameError>(result))
            return result;
        return PrepareGeometry(context, outputs);
    }

    FrameOperationResult SceneGiRenderer::PreparePrograms(FrameFeaturePrepareContext &context,
                                                          const ShaderResources      &shaders,
                                                          const Requirements         &requirements)
    {
        struct Request {
            const char *entry;
            ShaderPtr  &shader;
        };
        const auto prepare = [&](const char *source, std::initializer_list<Request> requests) -> FrameOperationResult {
            for (const auto &request : requests) {
                if (request.shader)
                    continue;
                const ShaderTechnique technique{.vertex   = {.relativePath = source, .entry = "VSMain"},
                                                .fragment = {.relativePath = source, .entry = request.entry}};
                const auto            compiled = CompileShaderTechnique(shaders, context.GetRendererInfo().backend, technique);
                if (const auto *error = std::get_if<RendererError>(&compiled))
                    return FrameError{FrameErrorCode::COMPILE_FAILED, error->message};
                auto created = context.CreateShader(std::get<RenderTechniqueData>(compiled));
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                request.shader = std::get<ShaderPtr>(std::move(created));
            }
            return FrameOperationComplete{};
        };
        if (requirements.probes) {
            if (const auto result = prepare("aurora/pipeline/SceneGi.slang", {{"FSTrace", programs.trace}});
                std::holds_alternative<FrameError>(result))
                return result;
        }
        if (requirements.probes || requirements.cachedVct) {
            if (const auto result = prepare("aurora/pipeline/SceneGi.slang", {{"FSIntegrate", programs.integrate}});
                std::holds_alternative<FrameError>(result))
                return result;
        }
        if (requirements.cachedVct) {
            if (const auto result =
                    prepare("aurora/pipeline/SceneGi.slang", {{"FSVctVisibility", programs.cacheVisibility}, {"FSVctTrace", programs.cacheTrace}});
                std::holds_alternative<FrameError>(result))
                return result;
        }
        if (requirements.vct || requirements.cachedVct) {
            if (const auto result =
                    prepare("aurora/pipeline/SceneVct.slang",
                            {{"FSVoxelize", programs.vct.voxelize}, {"FSRelight", programs.vct.relight}, {"FSFilter", programs.vct.filter}});
                std::holds_alternative<FrameError>(result))
                return result;
        }
        return FrameOperationComplete{};
    }

    FrameOperationResult SceneGiRenderer::PrepareGeometry(FrameFeaturePrepareContext &context, std::span<const ViewportId> outputs)
    {
        const auto sequence = context.GetInputs().prepared->packetSequence;
        BeginFrame(sequence);
        for (const auto &view : context.GetInputs().prepared->views) {
            if (std::ranges::find(outputs, view.view.output) == outputs.end())
                continue;
            const auto key = std::pair{view.id.index, view.id.generation};
            if (!pendingHistories.contains(key) && pendingHistories.size() >= MAX_VIEWS) {
                const auto oldest = std::ranges::min_element(pendingHistories, {}, [](const auto &entry) { return entry.second.lastUse; });
                if (oldest->second.lastUse == sequence)
                    return FrameError{FrameErrorCode::OUT_OF_MEMORY, "GI supports at most eight views per frame"};
                pendingHistories.erase(oldest);
            }
            auto &history        = pendingHistories[key];
            history.lastUse      = sequence;
            const auto &resolver = context.GetInputs().sceneGeometry;
            if (!resolver)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "GI requires a frozen scene geometry resolver"};
            const auto           started = std::chrono::steady_clock::now();
            SceneGiGeometryStats stats;
            auto                 built =
                geometryCache.Update(view.sceneGeometry, *resolver,
                                     history.geometry && history.geometry->scene == view.view.scene ? history.geometry->data : nullptr, stats);
            if (const auto *error = std::get_if<RendererError>(&built))
                return FrameError{error->code == RendererErrorCode::OUT_OF_MEMORY      ? FrameErrorCode::OUT_OF_MEMORY
                                  : error->code == RendererErrorCode::INVALID_ARGUMENT ? FrameErrorCode::INVALID_ARGUMENT
                                                                                       : FrameErrorCode::UNSUPPORTED,
                                  error->message};
            auto data = std::get<std::shared_ptr<const SceneGiGeometry>>(std::move(built));
            if (history.geometry && history.geometry->data == data)
                continue;
            auto geometry  = std::make_shared<PreparedGeometry>();
            geometry->data = std::move(data);
            std::erase_if(meshStaging, [](const auto &entry) { return entry.second->mesh.expired(); });
            const auto retain = [&](const std::vector<Vector4> &data, BufferPtr &out) -> FrameOperationResult {
                const Vector4 zero{};
                const auto    values  = data.empty() ? std::span<const Vector4>{&zero, 1} : std::span<const Vector4>{data};
                const auto    bytes   = std::as_bytes(values);
                const auto    created = context.CreatePersistentBuffer(
                    {.size = bytes.size(), .usage = BufferUsageFlagBit::TRANSFER_SRC, .memory = MemoryType::CPU_TO_GPU});
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                auto  buffer = std::get<BufferPtr>(created);
                auto *mapped = buffer->Map();
                if (!mapped)
                    return FrameError{FrameErrorCode::OUT_OF_MEMORY, "GI geometry staging mapping failed"};
                std::memcpy(mapped, bytes.data(), bytes.size());
                buffer->UnMap();
                out = std::move(buffer);
                return FrameOperationComplete{};
            };
            if (const auto result = retain(geometry->data->nodes, geometry->nodes); std::holds_alternative<FrameError>(result))
                return result;
            if (const auto result = retain(geometry->data->instances, geometry->instances); std::holds_alternative<FrameError>(result))
                return result;
            if (geometry->data->triangleCount == 0) {
                if (const auto result = retain({}, geometry->emptyTriangles); std::holds_alternative<FrameError>(result))
                    return result;
            }
            size_t stagingBytes =
                (std::max(size_t(1), geometry->data->nodes.size()) + std::max(size_t(1), geometry->data->instances.size())) * sizeof(Vector4);
            size_t updatedBytes = stagingBytes;
            for (const auto &mesh : geometry->data->meshes) {
                std::shared_ptr<const MeshStaging> buffers;
                if (const auto found = meshStaging.find(mesh.get()); found != meshStaging.end())
                    buffers = found->second;
                if (!buffers) {
                    auto created           = std::make_shared<MeshStaging>();
                    created->mesh          = mesh;
                    created->nodeBytes     = mesh->nodes.size() * sizeof(Vector4);
                    created->triangleBytes = mesh->triangles.size() * sizeof(Vector4);
                    if (const auto result = retain(mesh->nodes, created->nodes); std::holds_alternative<FrameError>(result))
                        return result;
                    if (const auto result = retain(mesh->triangles, created->triangles); std::holds_alternative<FrameError>(result))
                        return result;
                    buffers = std::move(created);
                    updatedBytes += (mesh->nodes.size() + mesh->triangles.size()) * sizeof(Vector4);
                    meshStaging[mesh.get()] = buffers;
                }
                stagingBytes += (mesh->nodes.size() + mesh->triangles.size()) * sizeof(Vector4);
                geometry->meshes.push_back(std::move(buffers));
            }
            if (const auto result = retain(geometry->data->transforms, geometry->transforms); std::holds_alternative<FrameError>(result))
                return result;
            stagingBytes += geometry->transforms->GetDescriptor().size;
            updatedBytes += geometry->transforms->GetDescriptor().size;
            const auto previous = history.geometry && history.geometry->scene == view.view.scene ? history.geometry : nullptr;
            if (const auto result = PrepareGpuGeometry(context, *geometry, previous.get()); std::holds_alternative<FrameError>(result))
                return result;
            geometry->scene = view.view.scene;
            if (const char *diagnostics = std::getenv("SKY_GI_DIAGNOSTICS"); diagnostics && std::strcmp(diagnostics, "1") == 0) {
                const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
                LOG_I("SceneGi",
                      "GI_GEOMETRY contributors=%zu triangles=%u nodes=%u staging_bytes=%zu build_upload_cpu_ms=%.3f built_meshes=%u "
                      "built_triangles=%u changed_instances=%u resolved_instances=%u updated_bytes=%zu mesh_cpu_ms=%.3f instance_cpu_ms=%.3f",
                      geometry->data->contributors.size(), geometry->data->triangleCount, geometry->data->nodeCount, stagingBytes, elapsed,
                      stats.builtMeshes, stats.builtTriangles, stats.changedInstances, stats.resolvedInstances, updatedBytes, stats.meshMilliseconds,
                      stats.instanceMilliseconds);
            }
            history.geometry = std::move(geometry);
        }
        return FrameOperationComplete{};
    }

    FrameOperationResult
    SceneGiRenderer::PrepareGpuGeometry(FrameFeaturePrepareContext &context, PreparedGeometry &geometry, const PreparedGeometry *previous)
    {
        if (previous && previous->data->meshes == geometry.data->meshes && previous->data->nodes.size() == geometry.data->nodes.size() &&
            previous->data->instances.size() == geometry.data->instances.size()) {
            geometry.gpu = previous->gpu;
        } else {
            auto       gpu      = std::make_shared<GpuGeometry>();
            const auto allocate = [&](uint64_t bytes, BufferPtr &buffer) -> FrameOperationResult {
                const auto created = context.CreatePersistentBuffer(
                    {.size   = std::max(uint64_t(sizeof(Vector4)), bytes),
                     .usage  = BufferUsageFlagBit::STORAGE | BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::TRANSFER_DST,
                     .memory = MemoryType::GPU_ONLY});
                if (const auto *error = std::get_if<FrameError>(&created))
                    return *error;
                buffer = std::get<BufferPtr>(created);
                return FrameOperationComplete{};
            };
            if (const auto result = allocate(uint64_t(geometry.data->nodeCount) * 3 * sizeof(Vector4), gpu->nodes);
                std::holds_alternative<FrameError>(result))
                return result;
            if (const auto result = allocate(uint64_t(geometry.data->triangleCount) * 3 * sizeof(Vector4), gpu->triangles);
                std::holds_alternative<FrameError>(result))
                return result;
            if (const auto result = allocate(geometry.instances->GetDescriptor().size, gpu->instances); std::holds_alternative<FrameError>(result))
                return result;
            if (const auto result = allocate(geometry.transforms->GetDescriptor().size, gpu->transforms); std::holds_alternative<FrameError>(result))
                return result;
            // Retain only the last accepted source, never a chain of rejected allocations.
            if (previous)
                gpu->previous = previous->gpu->committed ? previous->gpu : previous->gpu->previous;
            geometry.gpu = std::move(gpu);
        }
        return FrameOperationComplete{};
    }

    FrameOperationResult SceneGiRenderer::UploadGeometry(FrameGraphBuildContext &context,
                                                         const PreparedGeometry &geometry,
                                                         PassResourceBindings   &resources,
                                                         bool                    transforms)
    {
        auto      &gpu         = *geometry.gpu;
        const bool initialized = bool(gpu.committed);
        const bool changed     = gpu.committed != geometry.data;
        uint64_t   uploaded = 0, reused = 0, copies = 0;
        const auto import = [&](const BufferPtr &buffer, bool ready) {
            return context.ImportBuffer(buffer, ready ? CopyBufferState::SHADER_READ : CopyBufferState::COMMON, CopyBufferState::SHADER_READ, ready);
        };
        const auto copy = [&](const BufferPtr &source, GraphBufferHandle target, uint64_t sourceOffset, uint64_t destinationOffset, uint64_t bytes,
                              bool device) -> FrameOperationResult {
            const auto imported =
                device ? import(source, true) : context.ImportBuffer(source, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true);
            if (const auto *error = std::get_if<FrameError>(&imported))
                return *error;
            const auto result = context.Copy({std::get<GraphBufferHandle>(imported), target, sourceOffset, destinationOffset, bytes, false,
                                              device ? "scene.gi.repack" : "scene.gi.upload"});
            if (std::holds_alternative<FrameError>(result))
                return result;
            (device ? reused : uploaded) += bytes;
            ++copies;
            return FrameOperationComplete{};
        };
        const auto patch = [&](const BufferPtr &source, GraphBufferHandle target, const std::vector<Vector4> &current,
                               const std::vector<Vector4> *before) -> FrameOperationResult {
            if (!before || before->size() != current.size())
                return copy(source, target, 0, 0, source->GetDescriptor().size, false);
            for (size_t i = 0; i < current.size();) {
                if (std::memcmp(&current[i], &(*before)[i], sizeof(Vector4)) == 0) {
                    ++i;
                    continue;
                }
                const auto first = i++;
                while (i < current.size() && std::memcmp(&current[i], &(*before)[i], sizeof(Vector4)))
                    ++i;
                const auto result = copy(source, target, first * sizeof(Vector4), first * sizeof(Vector4), (i - first) * sizeof(Vector4), false);
                if (std::holds_alternative<FrameError>(result))
                    return result;
            }
            return FrameOperationComplete{};
        };
        std::array<GraphBufferHandle, 4> handles;
        const BufferPtr                  buffers[]{gpu.nodes, gpu.triangles, gpu.instances, gpu.transforms};
        for (size_t i = 0; i < handles.size(); ++i) {
            const auto imported = import(buffers[i], initialized);
            if (const auto *error = std::get_if<FrameError>(&imported))
                return *error;
            handles[i] = std::get<GraphBufferHandle>(imported);
        }
        if (changed) {
            if (const auto result = patch(geometry.nodes, handles[0], geometry.data->nodes, initialized ? &gpu.committed->nodes : nullptr);
                std::holds_alternative<FrameError>(result))
                return result;
            if (const auto result =
                    patch(geometry.instances, handles[2], geometry.data->instances, initialized ? &gpu.committed->instances : nullptr);
                std::holds_alternative<FrameError>(result))
                return result;
            if (const auto result =
                    patch(geometry.transforms, handles[3], geometry.data->transforms, initialized ? &gpu.committed->transforms : nullptr);
                std::holds_alternative<FrameError>(result))
                return result;
            if (!initialized) {
                std::map<const SceneGiMesh *, std::pair<uint64_t, uint64_t>> oldOffsets;
                if (gpu.previous && gpu.previous->committed) {
                    uint64_t n = gpu.previous->committed->nodes.size() * sizeof(Vector4), t = 0;
                    for (const auto &mesh : gpu.previous->committed->meshes) {
                        oldOffsets.emplace(mesh.get(), std::pair{n, t});
                        n += mesh->nodes.size() * sizeof(Vector4);
                        t += mesh->triangles.size() * sizeof(Vector4);
                    }
                }
                uint64_t n = geometry.data->nodes.size() * sizeof(Vector4), t = 0;
                for (size_t i = 0; i < geometry.meshes.size(); ++i) {
                    const auto &mesh     = geometry.meshes[i];
                    const auto  old      = oldOffsets.find(geometry.data->meshes[i].get());
                    const bool  resident = old != oldOffsets.end();
                    if (mesh->nodeBytes) {
                        const auto result = copy(resident ? gpu.previous->nodes : mesh->nodes, handles[0], resident ? old->second.first : 0, n,
                                                 mesh->nodeBytes, resident);
                        if (std::holds_alternative<FrameError>(result))
                            return result;
                    }
                    if (mesh->triangleBytes) {
                        const auto result = copy(resident ? gpu.previous->triangles : mesh->triangles, handles[1], resident ? old->second.second : 0,
                                                 t, mesh->triangleBytes, resident);
                        if (std::holds_alternative<FrameError>(result))
                            return result;
                    }
                    n += mesh->nodeBytes;
                    t += mesh->triangleBytes;
                }
                if (!t) {
                    const auto result = copy(geometry.emptyTriangles, handles[1], 0, 0, sizeof(Vector4), false);
                    if (std::holds_alternative<FrameError>(result))
                        return result;
                }
            }
        }
        for (size_t i = 0; i < handles.size(); ++i) {
            const auto result = context.Export(GraphBufferExport{handles[i], 0, buffers[i]->GetDescriptor().size});
            if (std::holds_alternative<FrameError>(result))
                return result;
        }
        if (const auto result = resources.Storage(Slots::gGiNodes, {handles[0], 0, buffers[0]->GetDescriptor().size});
            std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = resources.Storage(Slots::gGiTriangles, {handles[1], 0, buffers[1]->GetDescriptor().size});
            std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = resources.Storage(Slots::gGiInstances, {handles[2], 0, buffers[2]->GetDescriptor().size});
            std::holds_alternative<FrameError>(result))
            return result;
        if (transforms) {
            const auto result = resources.Storage(Slots::gVctTransforms, {handles[3], 0, buffers[3]->GetDescriptor().size});
            if (std::holds_alternative<FrameError>(result))
                return result;
        }
        // Same-queue ordering protects earlier readers; only accepted submissions publish content/state.
        gpu.pending         = geometry.data;
        gpu.pendingSequence = context.GetInputs().prepared->packetSequence;
        if (const char *diagnostics = std::getenv("SKY_GI_DIAGNOSTICS"); diagnostics && std::strcmp(diagnostics, "1") == 0)
            LOG_I("SceneGi", "GI_GPU_UPLOAD sequence=%llu upload_bytes=%llu reuse_bytes=%llu copies=%llu changed=%u", gpu.pendingSequence, uploaded,
                  reused, copies, changed ? 1u : 0u);
        return FrameOperationComplete{};
    }

    FrameOperationResult SceneGiRenderer::BuildProbes(FrameGraphBuildContext &context,
                                                      History                &history,
                                                      shared::SceneGiParams  &params,
                                                      PassResourceBindings   &resources,
                                                      GraphImageHandle        fallback,
                                                      bool                    cacheChanged,
                                                      ProbeImages            &images)
    {
        auto             &probes    = history.probes;
        const auto       &settings  = history.settings;
        const auto        sequence  = context.GetInputs().prepared->packetSequence;
        const bool        cachedVct = settings.method == SceneGiMethod::VCT_PROBES;
        const Extent2D    extent{settings.countX * 8, settings.countY * settings.countZ * 8};
        Image::Descriptor descriptor;
        descriptor.format = PixelFormat::RGBA32_SFLOAT;
        descriptor.extent = {extent.width, extent.height, 1};
        descriptor.usage  = ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::RENDER_TARGET;
        if (!probes.allocated) {
            std::array<FramePersistentImage, 2> newIrradiance, newDistance;
            for (size_t i = 0; i < 2; ++i) {
                auto first = context.CreatePersistentImage(descriptor);
                if (const auto *error = std::get_if<FrameError>(&first))
                    return *error;
                auto second = context.CreatePersistentImage(descriptor);
                if (const auto *error = std::get_if<FrameError>(&second))
                    return *error;
                newIrradiance[i] = std::get<FramePersistentImage>(std::move(first));
                newDistance[i]   = std::get<FramePersistentImage>(std::move(second));
            }
            probes.irradiance = std::move(newIrradiance);
            probes.distance   = std::move(newDistance);
            probes.allocated  = true;
        }
        std::array<FrameImportedImage, 2> irr, dist;
        for (size_t i = 0; i < 2; ++i) {
            auto first = context.ImportPersistentImage(probes.irradiance[i]);
            if (const auto *error = std::get_if<FrameError>(&first))
                return *error;
            auto second = context.ImportPersistentImage(probes.distance[i]);
            if (const auto *error = std::get_if<FrameError>(&second))
                return *error;
            irr[i]  = std::get<FrameImportedImage>(first);
            dist[i] = std::get<FrameImportedImage>(second);
        }
        const uint32_t destination = probes.committed.next, previous = destination ^ 1;
        const bool     initialized = irr[previous].initialized && dist[previous].initialized;
        const uint32_t count       = settings.countX * settings.countY * settings.countZ;
        const uint32_t updates     = std::min(count, settings.probesPerFrame);
        // A changed occluder can affect distant probes; discard old samples over one budgeted global sweep.
        const uint32_t refresh = cachedVct ? (cacheChanged || !initialized ? count : probes.committed.refreshRemaining) : 0;
        params.update          = {initialized ? float(probes.committed.cursor) : 0, float(updates), initialized ? 1.f : 0.f, refresh ? 1.f : 0.f};
        params.trace = {float(settings.raysPerProbe), float(sequence % 1024) * 2.39996323f, float(history.geometry->data->nodes.size() / 3), 0};
        if (const auto result = resources.UniformData(Slots::gSceneGi, params); std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = resources.Image(Slots::gGiIrradiance, initialized ? irr[previous].image : fallback);
            std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = resources.Image(Slots::gGiDistance, initialized ? dist[previous].image : fallback);
            std::holds_alternative<FrameError>(result))
            return result;
        const Extent2D rayExtent{settings.raysPerProbe, updates};
        descriptor.extent = {rayExtent.width, rayExtent.height, 1};
        const auto rays   = context.CreateImage(descriptor);
        if (const auto *error = std::get_if<FrameError>(&rays))
            return *error;
        const auto raster = [&](const ShaderPtr &program, GraphImageHandle target, Extent2D size, const char *label,
                                const PassResourceBindings &passResources) -> FrameOperationResult {
            RasterDraw draw;
            draw.shader              = program;
            draw.command.vertexCount = 3;
            draw.scissor.extent      = size;
            const PassResourceBindings *groups[]{&passResources};
            if (const auto result = PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<FrameError>(result))
                return result;
            FrameRasterPass pass;
            pass.color        = target;
            pass.profileLabel = label;
            pass.draws.push_back(std::move(draw));
            return context.Fullscreen(std::move(pass));
        };
        auto rayImage = std::get<GraphImageHandle>(rays);
        if (const auto result = raster(cachedVct ? programs.cacheVisibility : programs.trace, rayImage, rayExtent, "scene.gi.trace", resources);
            std::holds_alternative<FrameError>(result))
            return result;
        if (cachedVct) {
            auto traceResources = resources;
            if (const auto result = traceResources.Image(Slots::gGiRays, rayImage); std::holds_alternative<FrameError>(result))
                return result;
            const auto traced = context.CreateImage(descriptor);
            if (const auto *error = std::get_if<FrameError>(&traced))
                return *error;
            rayImage = std::get<GraphImageHandle>(traced);
            if (const auto result = raster(programs.cacheTrace, rayImage, rayExtent, "scene.gi.cache", traceResources);
                std::holds_alternative<FrameError>(result))
                return result;
        }
        if (const auto result = resources.Image(Slots::gGiRays, rayImage); std::holds_alternative<FrameError>(result))
            return result;
        images.irradiance = irr[destination].image;
        images.distance   = dist[destination].image;
        {
            RasterDraw draw;
            draw.shader              = programs.integrate;
            draw.command.vertexCount = 3;
            draw.scissor.extent      = extent;
            const PassResourceBindings *groups[]{&resources};
            if (const auto result = PassResourceBindings::Apply(context, draw, groups); std::holds_alternative<FrameError>(result))
                return result;
            FrameRasterPass pass;
            pass.colors       = {RasterColorAttachment{.image = images.irradiance}, RasterColorAttachment{.image = images.distance}};
            pass.profileLabel = "scene.gi.integrate";
            pass.draws.push_back(std::move(draw));
            if (const auto result = context.Fullscreen(std::move(pass)); std::holds_alternative<FrameError>(result))
                return result;
        }
        if (const auto result = context.Export(images.irradiance); std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = context.Export(images.distance); std::holds_alternative<FrameError>(result))
            return result;
        probes.pendingSequence          = sequence;
        probes.pending.next             = probes.committed.next ^ 1;
        probes.pending.cursor           = (uint32_t(params.update.x) + updates) % count;
        probes.pending.refreshRemaining = refresh > updates ? refresh - updates : 0;
        return FrameOperationComplete{};
    }

    FrameOperationResult SceneGiRenderer::Build(FrameGraphBuildContext &context,
                                                const PreparedViewData &view,
                                                const SceneGiSettings  &settings,
                                                GraphImageHandle        fallback,
                                                PassResourceBindings   &bindings,
                                                bool                    hasDraws)
    {
        BeginFrame(context.GetInputs().prepared->packetSequence);
        if (const auto error = ValidateSceneGi(settings))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, error->message};
        if (!settings.enabled) {
            pendingHistories.erase({view.id.index, view.id.generation});
            if (!hasDraws)
                return FrameOperationComplete{};
        }
        if (!sampler) {
            Sampler::Descriptor descriptor;
            descriptor.addressModeU = descriptor.addressModeV = descriptor.addressModeW = WrapMode::CLAMP_TO_EDGE;
            auto created                                                                = context.CreateSampler(descriptor);
            if (const auto *error = std::get_if<FrameError>(&created))
                return *error;
            sampler = std::get<SamplerPtr>(std::move(created));
        }
        SceneGiSettings effectiveSettings = settings;
        if (effectiveSettings.enabled && effectiveSettings.followCamera != 0u) {
            const auto invView = view.view.view.Inverse();
            const Vector3 camPos{invView.v[12], invView.v[13], invView.v[14]};
            if (std::isfinite(camPos.x) && std::isfinite(camPos.y) && std::isfinite(camPos.z)) {
                effectiveSettings.origin = ComputeClipmapGiOrigin(camPos, effectiveSettings);
            }
        }
        shared::SceneGiParams params{};
        params.originSpacing  = {effectiveSettings.origin.x, effectiveSettings.origin.y, effectiveSettings.origin.z, effectiveSettings.spacing};
        params.countsDistance = {float(effectiveSettings.countX), float(effectiveSettings.countY), float(effectiveSettings.countZ),
                                 effectiveSettings.maxDistance};
        params.controls       = {effectiveSettings.enabled ? effectiveSettings.strength : 0, effectiveSettings.normalBias,
                                 effectiveSettings.historyWeight, effectiveSettings.enabled ? float(effectiveSettings.debug) : 0};
        ProbeImages                      probeImages{fallback, fallback};
        SceneVctRenderer::RadianceImages vctImages;
        vctImages.fill(fallback);
        if (effectiveSettings.enabled) {
            const bool cachedVct  = effectiveSettings.method == SceneGiMethod::VCT_PROBES;
            const bool usesVct    = effectiveSettings.method != SceneGiMethod::PROBES;
            const bool usesProbes = effectiveSettings.method != SceneGiMethod::VCT;
            if (!programs.IsReady(effectiveSettings.method))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "GI shaders were not prepared"};
            const auto key      = std::pair{view.id.index, view.id.generation};
            const auto sequence = context.GetInputs().prepared->packetSequence;
            const auto found    = pendingHistories.find(key);
            if (found == pendingHistories.end() || !found->second.geometry)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "GI scene geometry was not prepared"};
            auto &history = found->second;
            if (history.RequiresReset(view.view.scene, effectiveSettings)) {
                auto geometry    = std::move(history.geometry);
                history          = {};
                history.geometry = std::move(geometry);
            }
            history.scene    = view.view.scene;
            history.settings = effectiveSettings;
            history.lastUse  = sequence;
            params.trace.z   = float(history.geometry->data->nodes.size() / 3);
            if (const auto result = FillLights(view, params); std::holds_alternative<FrameError>(result))
                return result;
            PassResourceBindings resources(shared::GetSceneGiPassReflection());
            if (const auto result = resources.Sampler(Slots::gGiSampler, sampler); std::holds_alternative<FrameError>(result))
                return result;
            if (usesProbes || history.vct.NeedsUpdate(settings, history.geometry->data, params)) {
                if (const auto result = UploadGeometry(context, *history.geometry, resources, usesVct); std::holds_alternative<FrameError>(result))
                    return result;
            }
            bool cacheChanged = false;
            if (usesVct) {
                params.vct         = {cachedVct ? 0.f : 1.f, float(settings.vctResolution), 0, 0};
                params.vctTracing  = {float(settings.vctConeCount), std::log2(float(settings.vctResolution)), 0, 0};
                params.vctExtent   = {float(settings.countX - 1) * settings.spacing, float(settings.countY - 1) * settings.spacing,
                                      float(settings.countZ - 1) * settings.spacing, 0};
                params.vctExtent.w = std::max({params.vctExtent.x, params.vctExtent.y, params.vctExtent.z}) / float(settings.vctResolution);
                cacheChanged       = history.vct.HasContentChanges(settings, history.geometry->data, params);
                if (const auto result = history.vct.Build(context, settings, history.geometry->data, params, resources, programs.vct, vctImages);
                    std::holds_alternative<FrameError>(result))
                    return result;
                if (cachedVct) {
                    if (const auto result = BindVctRadiance(resources, vctImages); std::holds_alternative<FrameError>(result))
                        return result;
                    vctImages.fill(fallback);
                }
            }
            if (usesProbes) {
                if (const auto result = BuildProbes(context, history, params, resources, fallback, cacheChanged, probeImages);
                    std::holds_alternative<FrameError>(result))
                    return result;
            }
        }
        if (const auto result = BindVctRadiance(bindings, vctImages); std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = bindings.UniformData(Slots::gSceneGi, params); std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = bindings.Image(Slots::gGiIrradiance, probeImages.irradiance); std::holds_alternative<FrameError>(result))
            return result;
        if (const auto result = bindings.Image(Slots::gGiDistance, probeImages.distance); std::holds_alternative<FrameError>(result))
            return result;
        return bindings.Sampler(Slots::gGiSampler, sampler);
    }
    void SceneGiRenderer::ProbeHistory::OnFrameSubmitted(uint64_t sequence)
    {
        if (pendingSequence == sequence) {
            committed       = pending;
            pendingSequence = 0;
        }
    }

    void SceneGiRenderer::GpuGeometry::OnFrameSubmitted(uint64_t sequence)
    {
        if (pendingSequence == sequence) {
            committed = std::move(pending);
            previous.reset();
            pendingSequence = 0;
        }
    }

    void SceneGiRenderer::BeginFrame(uint64_t sequence)
    {
        if (pendingSequence != sequence) {
            pendingHistories = histories;
            pendingSequence  = sequence;
        }
    }

    void SceneGiRenderer::OnFrameSubmitted(uint64_t sequence)
    {
        if (pendingSequence != sequence)
            return;
        for (auto &[key, history] : pendingHistories) {
            history.probes.OnFrameSubmitted(sequence);
            if (history.geometry)
                history.geometry->gpu->OnFrameSubmitted(sequence);
            history.vct.OnFrameSubmitted(sequence);
        }
        histories       = std::move(pendingHistories);
        pendingSequence = 0;
    }
    void SceneGiRenderer::Reset()
    {
        histories.clear();
        pendingHistories.clear();
        pendingSequence = 0;
        meshStaging.clear();
        geometryCache.Clear();
        programs = {};
        sampler.Reset(nullptr);
    }
} // namespace sky::aurora
