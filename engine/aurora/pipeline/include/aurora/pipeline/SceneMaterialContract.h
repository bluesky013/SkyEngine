//
// Created on 2026/11/26.
//

#pragma once

#include <aurora/renderer/RendererTypes.h>
#include <core/math/Vector3.h>
#include <cstdint>
#include <string_view>
#include <variant>

namespace sky::aurora {

    struct ShaderReflection;
    struct RenderMaterialData;
    struct RenderTechniqueData;

    uint32_t GetSceneMaterialResourceSet();
    bool     MatchesSceneSkinningPalette(const ShaderReflection &reflection, bool skeletal);
    void     PromoteSceneDynamicUniformBindings(std::string_view tag, RenderTechniqueData &program);
    std::variant<RendererError, Vector3> ResolveSceneGiDiffuse(const RenderMaterialData &material);

} // namespace sky::aurora
