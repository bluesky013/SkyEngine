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

    enum class RenderImageFormat : uint8_t {
        RGBA8_UNORM,
        RGBA16_FLOAT,
        RGBA8_SRGB,
        BC5_UNORM,
        BC7_UNORM,
        BC7_SRGB,
        ASTC_4x4_UNORM,
        ASTC_4x4_SRGB,
        ASTC_6x6_UNORM,
        ASTC_6x6_SRGB,
        ASTC_8x8_UNORM,
        ASTC_8x8_SRGB,
        END
    };
    inline PixelFormat RenderImageToPixelFormat(RenderImageFormat format)
    {
        switch (format) {
        case RenderImageFormat::RGBA8_UNORM: return PixelFormat::RGBA8_UNORM;
        case RenderImageFormat::RGBA16_FLOAT: return PixelFormat::RGBA16_SFLOAT;
        case RenderImageFormat::RGBA8_SRGB: return PixelFormat::RGBA8_SRGB;
        case RenderImageFormat::BC5_UNORM: return PixelFormat::BC5_UNORM_BLOCK;
        case RenderImageFormat::BC7_UNORM: return PixelFormat::BC7_UNORM_BLOCK;
        case RenderImageFormat::BC7_SRGB: return PixelFormat::BC7_SRGB_BLOCK;
        case RenderImageFormat::ASTC_4x4_UNORM: return PixelFormat::ASTC_4x4_UNORM_BLOCK;
        case RenderImageFormat::ASTC_4x4_SRGB: return PixelFormat::ASTC_4x4_SRGB_BLOCK;
        case RenderImageFormat::ASTC_6x6_UNORM: return PixelFormat::ASTC_6x6_UNORM_BLOCK;
        case RenderImageFormat::ASTC_6x6_SRGB: return PixelFormat::ASTC_6x6_SRGB_BLOCK;
        case RenderImageFormat::ASTC_8x8_UNORM: return PixelFormat::ASTC_8x8_UNORM_BLOCK;
        case RenderImageFormat::ASTC_8x8_SRGB: return PixelFormat::ASTC_8x8_SRGB_BLOCK;
        default: return PixelFormat::UNDEFINED;
        }
    }
    inline std::optional<RenderImageFormat> PixelFormatToRenderImage(PixelFormat format)
    {
        switch (format) {
        case PixelFormat::RGBA8_UNORM: return RenderImageFormat::RGBA8_UNORM;
        case PixelFormat::RGBA16_SFLOAT: return RenderImageFormat::RGBA16_FLOAT;
        case PixelFormat::RGBA8_SRGB: return RenderImageFormat::RGBA8_SRGB;
        case PixelFormat::BC5_UNORM_BLOCK: return RenderImageFormat::BC5_UNORM;
        case PixelFormat::BC7_UNORM_BLOCK: return RenderImageFormat::BC7_UNORM;
        case PixelFormat::BC7_SRGB_BLOCK: return RenderImageFormat::BC7_SRGB;
        case PixelFormat::ASTC_4x4_UNORM_BLOCK: return RenderImageFormat::ASTC_4x4_UNORM;
        case PixelFormat::ASTC_4x4_SRGB_BLOCK: return RenderImageFormat::ASTC_4x4_SRGB;
        case PixelFormat::ASTC_6x6_UNORM_BLOCK: return RenderImageFormat::ASTC_6x6_UNORM;
        case PixelFormat::ASTC_6x6_SRGB_BLOCK: return RenderImageFormat::ASTC_6x6_SRGB;
        case PixelFormat::ASTC_8x8_UNORM_BLOCK: return RenderImageFormat::ASTC_8x8_UNORM;
        case PixelFormat::ASTC_8x8_SRGB_BLOCK: return RenderImageFormat::ASTC_8x8_SRGB;
        default: return {};
        }
    }
    inline uint32_t RenderImageTexelBytes(RenderImageFormat format)
    {
        const auto pf = RenderImageToPixelFormat(format);
        return pf == PixelFormat::UNDEFINED ? 0u : GetImageFormatInfo(pf).blockSize;
    }
    struct RenderImageLayout {
        uint32_t          width = 0, height = 0, mipLevels = 1, arrayLayers = 1;
        RenderImageFormat format = RenderImageFormat::RGBA8_UNORM;
    };
    inline std::optional<uint64_t> RenderImageMipByteSize(const RenderImageLayout &image, uint32_t mip)
    {
        const auto pf = RenderImageToPixelFormat(image.format);
        if (pf == PixelFormat::UNDEFINED || !image.width || !image.height || mip >= image.mipLevels)
            return {};
        const auto    &info = GetImageFormatInfo(pf);
        const uint32_t w    = std::max(1u, image.width >> mip);
        const uint32_t h    = std::max(1u, image.height >> mip);
        const uint64_t bx   = (uint64_t(w) + std::max(1u, info.blockWidth) - 1) / std::max(1u, info.blockWidth);
        const uint64_t by   = (uint64_t(h) + std::max(1u, info.blockHeight) - 1) / std::max(1u, info.blockHeight);
        if (bx > UINT64_MAX / std::max<uint64_t>(1, by))
            return {};
        const uint64_t blocks = bx * by;
        if (blocks > UINT64_MAX / std::max<uint64_t>(1, info.blockSize))
            return {};
        return blocks * info.blockSize;
    }
    // Complete 2D payloads are tightly packed, layer-major then mip-major, with no row padding.
    inline std::optional<uint64_t> RenderImageByteSize(const RenderImageLayout &image)
    {
        const auto pf = RenderImageToPixelFormat(image.format);
        if (!image.width || !image.height || !image.arrayLayers || !image.mipLevels ||
            image.mipLevels > std::bit_width(std::max(image.width, image.height)) || pf == PixelFormat::UNDEFINED)
            return {};
        uint64_t bytes = 0;
        for (uint32_t mip = 0; mip < image.mipLevels; ++mip) {
            const auto mipBytes = RenderImageMipByteSize(image, mip);
            if (!mipBytes || *mipBytes > UINT64_MAX - bytes)
                return {};
            bytes += *mipBytes;
        }
        if (bytes > UINT64_MAX / image.arrayLayers)
            return {};
        return bytes * image.arrayLayers;
    }
    struct RenderResourceMetadata {
        std::optional<AABB>              bounds;
        std::vector<float>               lodDistances;
        std::optional<RenderImageLayout> image;
        std::vector<uint32_t>            lodSectionCounts;
    };

    inline bool IsValidRenderResourceMetadata(const RenderResourceMetadata &metadata)
    {
        if (metadata.lodDistances.size() > 7 || metadata.lodSectionCounts.size() > 8 ||
            (metadata.image && !RenderImageByteSize(*metadata.image)))
            return false;
        float previous = 0;
        for (float distance : metadata.lodDistances) {
            if (!std::isfinite(distance) || distance <= previous)
                return false;
            previous = distance;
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
        add(payload.metadata.lodSectionCounts.size() * sizeof(uint32_t));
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
