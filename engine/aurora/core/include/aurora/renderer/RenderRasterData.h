//
// Created on 2026/10/17.
//

#pragma once

#include <aurora/resource/MaterialSchema.h>

#include <algorithm>
#include <aurora/rdg/FrozenFrameGraph.h>
#include <aurora/rhi/Shader.h>
#include <aurora/rhi/ShaderParameters.h>
#include <aurora/rhi/ShaderReflection.h>
#include <aurora/shader/ShaderVariant.h>
#include <cctype>
#include <cmath>
#include <core/name/Name.h>
#include <core/util/Uuid.h>
#include <cstdint>
#include <map>
#include <set>
#include <tuple>

namespace sky::aurora {
    enum class ResidencyLevel : uint8_t { UNLOADED = 0, FALLBACK = 1, FULL = 2, END };

    struct RenderResourceKey {
        Uuid           product;
        uint64_t       revision                                    = 0;
        uint64_t       usageVariant                                = 0;
        uint64_t       deviceEpoch                                 = 0;
        ResidencyLevel residency                                   = ResidencyLevel::FULL;
        bool           operator==(const RenderResourceKey &) const = default;
    };

    struct RenderMeshStream {
        uint64_t        offset = 0, size = 0;
        uint32_t        stride = 0;
        VertexInputRate rate   = VertexInputRate::PER_VERTEX;
    };
    struct RenderMeshLod {
        uint64_t                    offset = 0, size = 0;
        IndexType                   type = IndexType::U32;
        CmdDrawIndexed              command;
        std::vector<CmdDrawIndexed> sections;
    };
    struct RenderMeshData {
        std::vector<RenderMeshStream>      streams;
        std::vector<RasterVertexAttribute> attributes;
        std::vector<RenderMeshLod>         lods;
    };
    inline VertexSemanticMask RenderVertexMask(std::span<const RenderMeshStream> streams, std::span<const RasterVertexAttribute> attributes)
    {
        VertexSemanticMask mask;
        for (const auto &attribute : attributes) {
            auto name = attribute.semantic;
            std::ranges::transform(name, name.begin(), [](unsigned char value) { return static_cast<char>(std::toupper(value)); });
            VertexSemantic semantic;
            if (name == "TEXCOORD" && attribute.semanticIndex < 4)
                mask.Set(static_cast<VertexSemantic>(static_cast<uint8_t>(VertexSemantic::UV1) + attribute.semanticIndex));
            else if (ParseVertexSemantic(name, semantic) && semantic != VertexSemantic::INSTANCE)
                mask.Set(semantic);
        }
        for (const auto &stream : streams)
            if (stream.rate == VertexInputRate::PER_INSTANCE)
                mask.Set(VertexSemantic::INSTANCE);
        return mask;
    }
    struct RenderTechniqueData {
        API                               backend = API::DEFAULT;
        ShaderStageArtifactPtr            vertex, fragment, compute;
        ShaderReflection                  reflection;
        std::vector<ShaderBindingPolicy>  bindingPolicies;
        std::vector<ShaderParameterAlias> parameterAliases;
        ShaderSpecialization              specialization;
        // Identity of the composed P|V|S variant; zero for legacy direct compiles.
        uint64_t                        variantHash = 0;
        std::vector<ShaderVariantValue> selection;
        ShaderVariantSchema             variantSchema;
        BlendState                      blend;
        RasterDepthState                depth;
    };
    struct RenderMaterialValue {
        Name            name;
        ShaderDataValue value;
    };
    struct RenderMaterialImage {
        Name              name;
        RenderResourceKey resource;
    };
    struct RenderMaterialSampler {
        Name                name;
        Sampler::Descriptor descriptor;
    };
    struct RenderMaterialParameters {
        // Material-owned descriptor set; never inferred from per-draw state.
        uint32_t                           set = 0;
        std::vector<RenderMaterialValue>   values;
        std::vector<RenderMaterialImage>   images;
        std::vector<RenderMaterialSampler> samplers;
    };
    // One concrete P|V combination of a material technique. `pipeline` holds the
    // non-default pipeline-owned values so a frozen Pass/View can match exactly.
    struct RenderTechniqueVariantData {
        RenderTechniqueData program;
        ShaderVariant       pipeline;
        bool                skinned    = false;
        uint16_t            vertexMask = 0;
    };
    struct RenderMaterialTechnique {
        Name                                    tag;
        RenderTechniqueData                     program; // default pipeline; kept for direct consumers
        std::vector<RenderTechniqueVariantData> variants;
        RenderMaterialParameters                parameters;
    };
    inline uint64_t RenderMaterialInterfaceFingerprint(const RenderTechniqueData &program, uint32_t set)
    {
        ShaderReflection material;
        for (const auto &resource : program.reflection.declarations)
            if (resource.set == set)
                material.declarations.push_back(resource);
        for (const auto &block : program.reflection.declaredBlocks)
            if (block.set == set)
                material.declaredBlocks.push_back(block);
        return ShaderInterfaceFingerprint(material);
    }

    inline bool IsValidMaterialSampler(const Sampler::Descriptor &value)
    {
        return value.minFilter <= Filter::LINEAR && value.magFilter <= Filter::LINEAR && value.mipmapMode <= MipFilter::LINEAR &&
               value.addressModeU <= WrapMode::MIRROR_CLAMP_TO_EDGE && value.addressModeV <= WrapMode::MIRROR_CLAMP_TO_EDGE &&
               value.addressModeW <= WrapMode::MIRROR_CLAMP_TO_EDGE && std::isfinite(value.minLod) && std::isfinite(value.maxLod) &&
               std::isfinite(value.maxAnisotropy) && value.minLod >= 0 && value.maxLod >= value.minLod && value.maxAnisotropy >= 1;
    }

    inline bool ValidateRenderMaterialParameters(const RenderTechniqueData      &program,
                                                 const RenderMaterialParameters &parameters,
                                                 uint64_t                        deviceEpoch,
                                                 std::string                    &error)
    {
        MaterialSchema generated;
        if (!BuildMaterialSchema(program.reflection, program.variantSchema, generated, error))
            return false;
        ShaderParameterTable table;
        if (!BuildShaderParameterTable(program.reflection, 1, program.parameterAliases, table, error))
            return false;
        std::set<std::tuple<uint32_t, uint32_t, std::string>>          targets;
        std::map<std::pair<uint32_t, uint32_t>, std::set<std::string>> fields;
        const auto resolve = [&](Name name, ShaderParameterKind kind, const ShaderParameterEntry *&entry) {
            ShaderParameterHandle handle;
            const auto            status = table.Resolve(name, parameters.set, handle);
            if ((status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE) ||
                table.Resolve(handle, entry) == ShaderParameterLookup::STALE || !entry || entry->kind != kind ||
                !targets.emplace(entry->set, entry->binding, entry->field).second) {
                error = "Material parameter is unknown, ambiguous, duplicated, or has the wrong semantic kind";
                return false;
            }
            return true;
        };
        for (const auto &value : parameters.values) {
            const ShaderParameterEntry *entry = nullptr;
            if (!resolve(value.name, ShaderParameterKind::FIELD, entry) || !ValidateShaderData(value.value, error))
                return false;
            if (entry->dataType != value.value.type || entry->arrayCount != value.value.count) {
                error = "Material data has an incompatible semantic type or array count";
                return false;
            }
            fields[{entry->set, entry->binding}].insert(entry->field);
        }
        for (const auto &image : parameters.images) {
            const ShaderParameterEntry *entry = nullptr;
            if (!resolve(image.name, ShaderParameterKind::RESOURCE, entry))
                return false;
            const auto declaration =
                std::find_if(program.reflection.declarations.begin(), program.reflection.declarations.end(),
                             [&](const auto &resource) { return resource.set == entry->set && resource.binding == entry->binding; });
            if (entry->resourceType != ShaderResourceType::SAMPLED_IMAGE || declaration == program.reflection.declarations.end() ||
                declaration->count != 1 || declaration->descriptorArray || declaration->texture.dimension != ShaderTextureDimension::D2 ||
                declaration->texture.arrayed || declaration->texture.multisampled || declaration->texture.scalarType != ShaderScalarType::FLOAT ||
                declaration->texture.components != 4 || !image.resource.product || !image.resource.revision || !image.resource.usageVariant ||
                image.resource.deviceEpoch != deviceEpoch) {
                error = "Material image requires an exact ordinary float4 2D texture version on this device epoch";
                return false;
            }
        }
        for (const auto &sampler : parameters.samplers) {
            const ShaderParameterEntry *entry = nullptr;
            if (!resolve(sampler.name, ShaderParameterKind::RESOURCE, entry))
                return false;
            const auto declaration =
                std::find_if(program.reflection.declarations.begin(), program.reflection.declarations.end(),
                             [&](const auto &resource) { return resource.set == entry->set && resource.binding == entry->binding; });
            if (entry->resourceType != ShaderResourceType::SAMPLER || declaration == program.reflection.declarations.end() ||
                declaration->count != 1 || declaration->descriptorArray || declaration->sampler != ShaderSamplerType::REGULAR ||
                !IsValidMaterialSampler(sampler.descriptor)) {
                error = "Material sampler has an incompatible type or descriptor";
                return false;
            }
        }
        for (const auto &block : program.reflection.blocks) {
            const auto provided = fields.find({block.set, block.binding});
            if (provided != fields.end())
                for (const auto &member : block.members)
                    if (!provided->second.contains(member.name)) {
                        error = "Material data is missing a field of its owned uniform block";
                        return false;
                    }
        }
        return true;
    }

    struct RenderMaterialData {
        MaterialSchema                       schema;
        std::vector<RenderMaterialTechnique> techniques;
    };
} // namespace sky::aurora
