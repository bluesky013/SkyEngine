//
// Created on 2026/11/26.
//

#include <aurora/pipeline/SceneMaterialContract.h>

#include "MaterialBlock.h"
#include "SceneBatch.h"
#include "SkinningBatch.h"
#include <algorithm>
#include <aurora/renderer/RenderRasterData.h>
#include <aurora/rhi/ShaderReflection.h>
#include <cmath>
#include <cstring>

namespace sky::aurora {

    std::variant<RendererError, Vector3> ResolveSceneGiDiffuse(const RenderMaterialData &material)
    {
        const auto unsupported = [] {
            return RendererError{RendererErrorCode::UNSUPPORTED, "GI contributors require the uniform opaque Lit surface contract"};
        };
        const RenderMaterialTechnique *opaque = nullptr;
        for (const auto &technique : material.techniques)
            if (technique.tag == Name("opaque")) {
                if (opaque)
                    return unsupported();
                opaque = &technique;
            }
        if (!opaque || !opaque->parameters.images.empty() || opaque->parameters.set != GetSceneMaterialResourceSet())
            return unsupported();
        const auto supported = [](const RenderTechniqueData &program) {
            const auto stage = [](const ShaderStageArtifactPtr &artifact, const char *entry) {
                return artifact && artifact->identity.sourcePath == "aurora/materials/Lit.slang" && artifact->identity.sourceEntry == entry;
            };
            return stage(program.vertex, "VSMain") && stage(program.fragment, "FSMain") && !program.compute && !program.blend.blendEn &&
                   program.depth.test && program.depth.write && MatchesSceneSkinningPalette(program.reflection, false);
        };
        if (!supported(opaque->program))
            return unsupported();
        for (const auto &variant : opaque->variants)
            if (variant.skinned || !supported(variant.program))
                return unsupported();
        ShaderParameterTable table;
        std::string          error;
        if (!BuildShaderParameterTable(opaque->program.reflection, 1, opaque->program.parameterAliases, table, error))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, std::move(error)};
        Vector4 tint{}, surface{};
        bool    foundTint = false, foundSurface = false;
        for (const auto &value : opaque->parameters.values) {
            ShaderParameterHandle       handle;
            const auto                  status = table.Resolve(value.name, GetSceneMaterialResourceSet(), handle);
            const ShaderParameterEntry *entry  = nullptr;
            if ((status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE) ||
                table.Resolve(handle, entry) == ShaderParameterLookup::STALE || !entry ||
                entry->binding != shared::MaterialBlockBindings::gMaterial.binding || (entry->field != "tint" && entry->field != "surface"))
                return unsupported();
            if (value.value.type != ShaderDataType::FLOAT4 || value.value.bytes.size() != sizeof(Vector4))
                return unsupported();
            if (entry->field == "tint") {
                if (foundTint)
                    return unsupported();
                std::memcpy(&tint, value.value.bytes.data(), sizeof(tint));
                foundTint = true;
            } else {
                if (foundSurface)
                    return unsupported();
                std::memcpy(&surface, value.value.bytes.data(), sizeof(surface));
                foundSurface = true;
            }
        }
        if (!foundTint || !foundSurface)
            return unsupported();
        for (float value : tint.v)
            if (!std::isfinite(value))
                return RendererError{RendererErrorCode::INVALID_ARGUMENT, "GI albedo must be finite"};
        if (!std::isfinite(surface.y))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "GI metalness must be finite"};
        const float diffuse = 1 - std::clamp(surface.y, 0.f, 1.f);
        return Vector3{std::clamp(tint.x, 0.f, 1.f) * diffuse, std::clamp(tint.y, 0.f, 1.f) * diffuse, std::clamp(tint.z, 0.f, 1.f) * diffuse};
    }

    void PromoteSceneDynamicUniformBindings(std::string_view tag, RenderTechniqueData &program)
    {
        if (tag != "opaque" && tag != "shadow" && tag != "motion")
            return;
        constexpr auto kMaterial = shared::MaterialBlockBindings::gMaterial;
        constexpr auto kBatch    = shared::SceneBatchBindings::gSceneBatch;
        for (auto &res : program.reflection.resources) {
            const bool isMaterial = res.set == kMaterial.set && res.binding == kMaterial.binding;
            const bool isBatch    = res.set == kBatch.set && res.binding == kBatch.binding;
            if (res.type == ShaderResourceType::UNIFORM_BUFFER && res.count == 1 && !res.descriptorArray && (isMaterial || isBatch)) {
                const auto existing = std::ranges::find_if(
                    program.bindingPolicies, [&](const auto &p) { return p.set == res.set && p.binding == res.binding; });
                if (existing != program.bindingPolicies.end() && existing->type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC)
                    continue;
                res.type = ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
                if (existing == program.bindingPolicies.end())
                    program.bindingPolicies.push_back({res.set, res.binding, ShaderResourceType::UNIFORM_BUFFER_DYNAMIC});
            }
        }
    }

    uint32_t GetSceneMaterialResourceSet()
    {
        return shared::MaterialBlockBindings::gMaterial.set;
    }

    bool MatchesSceneSkinningPalette(const ShaderReflection &reflection, bool skeletal)
    {
        const auto &palette = shared::GetSkinningBatchReflection().resources.front();
        const auto  slot    = std::ranges::find_if(
            reflection.resources, [&](const auto &resource) { return resource.set == palette.set && resource.binding == palette.binding; });
        if (!skeletal) {
            return slot == reflection.resources.end();
        }
        return slot != reflection.resources.end() && slot->type == palette.type && slot->bufferKind == palette.bufferKind &&
               slot->elementStride == palette.elementStride && slot->access == ShaderResourceAccess::READ_ONLY && slot->count == 1 &&
               !slot->descriptorArray;
    }

} // namespace sky::aurora
