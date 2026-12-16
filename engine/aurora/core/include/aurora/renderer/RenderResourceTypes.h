#pragma once

#include <algorithm>
#include <aurora/renderer/RenderRasterData.h>
#include <aurora/renderer/RendererTypes.h>
#include <bit>
#include <cmath>
#include <core/name/Name.h>
#include <core/shapes/AABB.h>
#include <core/util/Uuid.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

namespace sky::aurora {

    struct RenderResourceBinding {
        RenderResourceKey resource;
        uint64_t          bindingRevision = 0;
    };

    struct RenderImageLayout {
        uint32_t    width = 0, height = 0, mipLevels = 1, arrayLayers = 1;
        PixelFormat format = PixelFormat::RGBA8_UNORM;
    };
    // Complete 2D payloads are tightly packed, layer-major then mip-major, with block-aligned rows and no extra padding.
    inline std::optional<uint64_t> RenderImageByteSize(const RenderImageLayout &image)
    {
        if (!image.width || !image.height || !image.arrayLayers || !image.mipLevels ||
            image.mipLevels > std::bit_width(std::max(image.width, image.height))) {
            return {};
        }
        const auto &formatInfo = GetImageFormatInfo(image.format);
        if (!formatInfo.blockSize || formatInfo.hasDepth || formatInfo.hasStencil) {
            return {};
        }
        uint64_t bytes = 0;
        for (uint32_t mip = 0; mip < image.mipLevels; ++mip) {
            const uint64_t slice = GetImageSlicePitch(image.format, std::max(1u, image.width >> mip), std::max(1u, image.height >> mip));
            if (!slice || slice > UINT64_MAX - bytes) {
                return {};
            }
            bytes += slice;
        }
        if (bytes > UINT64_MAX / image.arrayLayers) {
            return {};
        }
        return bytes * image.arrayLayers;
    }
    struct RenderSubMeshDensity {
        float uvArea           = 0.0F;
        float localSurfaceArea = 0.0F;
        bool  valid            = false;
    };
    struct RenderResourceMetadata {
        std::optional<AABB>               bounds;
        std::vector<float>                lodDistances;
        std::vector<RenderSubMeshDensity> subMeshDensities;
        std::optional<RenderImageLayout>  image;
    };

    inline bool IsValidRenderResourceMetadata(const RenderResourceMetadata &metadata)
    {
        if (metadata.lodDistances.size() > 7 || (metadata.image && !RenderImageByteSize(*metadata.image)))
            return false;
        float previous = 0;
        for (float distance : metadata.lodDistances) {
            if (!std::isfinite(distance) || distance <= previous)
                return false;
            previous = distance;
        }
        for (const auto &density : metadata.subMeshDensities) {
            if (!std::isfinite(density.uvArea) || !std::isfinite(density.localSurfaceArea) || density.uvArea < 0.0F ||
                density.localSurfaceArea < 0.0F)
                return false;
            if (density.valid && (density.uvArea <= 0.0F || density.localSurfaceArea <= 0.0F))
                return false;
        }
        if (!metadata.bounds)
            return true;
        const auto &box = *metadata.bounds;
        return std::isfinite(box.min.x) && std::isfinite(box.min.y) && std::isfinite(box.min.z) && std::isfinite(box.max.x) &&
               std::isfinite(box.max.y) && std::isfinite(box.max.z) && box.min.x <= box.max.x && box.min.y <= box.max.y && box.min.z <= box.max.z;
    }

    enum class ResourceBindingSlot : uint8_t { MESH, MATERIAL };
    struct ResourceSubscriber {
        RenderEntityRef     entity;
        ResourceBindingSlot slot                                         = ResourceBindingSlot::MESH;
        uint64_t            bindingRevision                              = 0;
        uint64_t            requestSequence                              = 0;
        bool                operator==(const ResourceSubscriber &) const = default;
    };
    struct ResourceVersionData {
        RenderResourceKey      resource;
        Name                   format;
        RenderResourceMetadata metadata;
    };
    struct ResolvedResourceBinding {
        ResourceSubscriber                         subscriber;
        RenderResourceKey                          desired;
        std::shared_ptr<const ResourceVersionData> selected;
    };

    // Pointer-free owned bytes use the provider's format schema; retain until CPU readers/copies finish.
    struct RenderResourcePayload {
        RenderResourceKey                 resource;
        Name                              format;
        std::vector<uint8_t>              bytes;
        RenderResourceMetadata            metadata;
        std::optional<RenderMeshData>     mesh;
        std::optional<RenderMaterialData> material;
    };

    inline uint64_t RenderResourceCpuBytes(const RenderResourcePayload                     &payload,
                                           std::unordered_set<const ShaderStageArtifact *> *sharedArtifacts = nullptr)
    {
        std::unordered_set<const ShaderStageArtifact *> localArtifacts;
        auto                                           &artifacts = sharedArtifacts ? *sharedArtifacts : localArtifacts;
        uint64_t   size = payload.bytes.size();
        const auto add  = [&](uint64_t count) { size = count > UINT64_MAX - size ? UINT64_MAX : size + count; };
        add(payload.metadata.lodDistances.size() * sizeof(float));
        add(payload.metadata.subMeshDensities.size() * sizeof(RenderSubMeshDensity));
        if (payload.mesh) {
            add(payload.mesh->streams.size() * sizeof(RenderMeshStream));
            add(payload.mesh->lods.size() * sizeof(RenderMeshLod));
            for (const auto &lod : payload.mesh->lods)
                add(lod.sections.size() * sizeof(CmdDrawIndexed));
            add(payload.mesh->attributes.size() * sizeof(RasterVertexAttribute));
            for (const auto &attribute : payload.mesh->attributes)
                add(attribute.semantic.size());
        }
        const auto reflectionBytes = [&](const ShaderReflection &reflection) {
            add(reflection.vertexInputs.size() * sizeof(ShaderVertexInput));
            for (const auto &input : reflection.vertexInputs)
                add(input.semantic.size());
            add(reflection.nativeBindings.size() * sizeof(ShaderNativeBinding));
            add(reflection.pushConstants.size() * sizeof(PushConstantRange));
            for (const auto *resources : {&reflection.resources, &reflection.declarations}) {
                add(resources->size() * sizeof(ShaderResource));
                for (const auto &resource : *resources) {
                    add(resource.name.size());
                    add(resource.declarationOwner.size());
                }
            }
            for (const auto *blocks : {&reflection.blocks, &reflection.declaredBlocks}) {
                add(blocks->size() * sizeof(ShaderBlockLayout));
                for (const auto &block : *blocks) {
                    add(block.name.size());
                    add(block.structName.size());
                    add(block.members.size() * sizeof(ShaderBlockMember));
                    for (const auto &member : block.members)
                        add(member.name.size());
                }
            }
        };
        const auto programBytes = [&](const RenderTechniqueData &program) {
            add(program.parameterAliases.size() * sizeof(ShaderParameterAlias));
            for (const auto &alias : program.parameterAliases) {
                add(alias.alias.size());
                add(alias.target.size());
            }
            add(program.bindingPolicies.size() * sizeof(ShaderBindingPolicy));
            add(program.specialization.entries.size() * sizeof(ShaderSpecializationEntry));
            for (const auto &value : program.specialization.entries)
                add(value.key.size());
            add(program.variantSchema.entries.size() * sizeof(ShaderVariantSchema::Entry));
            add(program.variantSchema.sources.size() * sizeof(ShaderVariantSchema::Source));
            add(program.selection.size() * sizeof(ShaderVariantValue));
            for (const auto &value : program.selection)
                add(value.name.size());
            reflectionBytes(program.reflection);
            for (const auto &artifact : {program.vertex, program.fragment, program.compute}) {
                if (!artifact || !artifacts.insert(artifact.get()).second)
                    continue;
                add(sizeof(ShaderStageArtifact));
                add(artifact->data.size());
                add(artifact->variantBindings.size() * sizeof(ShaderVariantBinding));
                for (const auto &binding : artifact->variantBindings)
                    add(binding.key.size() + binding.symbol.size());
                add(artifact->identity.sourcePath.size());
                add(artifact->identity.sourceEntry.size());
                add(artifact->identity.nativeEntry.size());
                add(artifact->identity.variants.size() * sizeof(ShaderVariantValue));
                for (const auto &value : artifact->identity.variants)
                    add(value.name.size());
                add(artifact->identity.environment.profile.size());
                add(artifact->identity.environment.options.size() * sizeof(std::string));
                for (const auto &option : artifact->identity.environment.options)
                    add(option.size());
                add(artifact->identity.producer.compiler.size());
                add(artifact->identity.producer.version.size());
                reflectionBytes(artifact->reflection);
            }
        };
        if (payload.material) {
            add(payload.material->schema.keys.size() * sizeof(MaterialKey));
            for (const auto &key : payload.material->schema.keys)
                add(key.name.size() + key.owner.size());
        }
        if (payload.material)
            for (const auto &technique : payload.material->techniques) {
                add(sizeof(technique));
                add(technique.parameters.values.size() * sizeof(RenderMaterialValue));
                for (const auto &value : technique.parameters.values)
                    add(value.value.bytes.size());
                add(technique.parameters.images.size() * sizeof(RenderMaterialImage));
                add(technique.parameters.samplers.size() * sizeof(RenderMaterialSampler));
                programBytes(technique.program);
                add(technique.variants.size() * sizeof(RenderTechniqueVariantData));
                for (const auto &variant : technique.variants) {
                    add(variant.pipeline.entries.size() * sizeof(ShaderVariantEntry));
                    programBytes(variant.program);
                }
            }
        return size;
    }

    enum class RenderResourceState : uint8_t { CPU_READY, UPLOAD_QUEUED, UPLOAD_SUBMITTED, RESIDENT, FAILED, CANCELLED, REQUESTED };

    struct ResourceStateChanged {
        RenderResourceKey   resource;
        RenderResourceState state            = RenderResourceState::CPU_READY;
        uint64_t            submissionSerial = 0;
        RendererError       error; // meaningful for FAILED
    };

} // namespace sky::aurora
