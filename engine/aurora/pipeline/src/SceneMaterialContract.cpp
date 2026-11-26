//
// Created on 2026/11/26.
//

#include <aurora/pipeline/SceneMaterialContract.h>

#include "MaterialBlock.h"
#include "SkinningBatch.h"
#include <algorithm>
#include <aurora/rhi/ShaderReflection.h>

namespace sky::aurora {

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
